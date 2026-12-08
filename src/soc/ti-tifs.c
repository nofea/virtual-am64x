/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TIFS behaviour model: TI-SCI transport, dispatch, system, device and clock messages.
 *
 * Message layouts: see ti-tifs-msg.h. Processor control is in ti-tifs-proc.c,
 * firewalls and keys in ti-tifs-security.c.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "system/runstate.h"
#include "ti-tifs-msg.h"

#define FLAG_REQ_ACK_ON_RECEIVED (1u << 0)
#define FLAG_REQ_ACK_ON_PROCESSED (1u << 1)
#define FLAG_RESP_ACK (1u << 1)

#define MSG_VERSION 0x0002
#define MSG_SYS_RESET 0x0005
#define MSG_QUERY_FW_CAPS 0x0022
#define MSG_SET_CLOCK_STATE 0x0100
#define MSG_GET_CLOCK_STATE 0x0101
#define MSG_SET_CLOCK_PARENT 0x0102
#define MSG_GET_CLOCK_PARENT 0x0103
#define MSG_GET_NUM_CLOCK_PARENTS 0x0104
#define MSG_SET_CLOCK_FREQ 0x010c
#define MSG_QUERY_CLOCK_FREQ 0x010d
#define MSG_GET_CLOCK_FREQ 0x010e
#define MSG_SET_DEVICE_STATE 0x0200
#define MSG_GET_DEVICE_STATE 0x0201
#define MSG_SET_DEVICE_RESETS 0x0202
#define MSG_FWL_SET 0x9000
#define MSG_FWL_GET 0x9001
#define MSG_FWL_CHANGE_OWNER 0x9002
#define MSG_SA2UL_GET_DKEK 0x9029
#define MSG_READ_SWREV 0x9033
#define MSG_READ_KEYCNT_KEYREV 0x9034
#define MSG_PROC_REQUEST 0xc000
#define MSG_PROC_RELEASE 0xc001
#define MSG_PROC_HANDOVER 0xc005
#define MSG_SET_PROC_BOOT_CONFIG 0xc100
#define MSG_SET_PROC_BOOT_CTRL 0xc101
#define MSG_GET_PROC_BOOT_STATUS 0xc400
#define MSG_WAIT_PROC_BOOT_STATUS 0xc401

#define DEVICE_SW_STATE_AUTO_OFF 0
#define DEVICE_SW_STATE_ON 2
#define DEVICE_HW_STATE_OFF 0
#define DEVICE_HW_STATE_ON 1
#define CLOCK_SW_STATE_REQ 2
#define CLOCK_HW_STATE_READY 1
#define CAPS_GENERIC (1ull << 0)

/* A clock index of 255 means the real index is in the 32-bit field that follows. */
#define CLOCK_ID_EXTENDED 255

/*
 * Security manager SYS_STATUS: device type in bits 3:0, sub-type in bits 11:8 (U-Boot
 * arch/arm/mach-k3/include/mach/hardware.h, the reference client).
 */
#define SYS_STATUS_DEV_TYPE_GP 0x3
#define SYS_STATUS_DEV_TYPE_HS 0xa
#define SYS_STATUS_SUB_TYPE_SHIFT 8
#define SYS_STATUS_SUB_TYPE_FS 0xa

/* Device type when the "device-type" property isn't set: the reference board's silicon. */
#define DEFAULT_DEVICE_TYPE "hs-fs"

#define FIRMWARE_DESCRIPTION "virtual-am64x TIFS model"
#define FIRMWARE_REVISION 1
#define ABI_MAJOR 3
#define ABI_MINOR 1

/** Entry of the request dispatch table. */
typedef struct RequestType
{
    uint16_t type;            /**< TI-SCI message type. */
    const char *name;         /**< Name for logs. */
    TifsRequestHandler handle;  /**< Handler. */
} RequestType;

/** A device type the model can report. */
typedef struct DeviceType
{
    const char *name;      /**< Value of the "device-type" property. */
    uint32_t sys_status;   /**< SYS_STATUS value reported for it. */
} DeviceType;

static const DeviceType device_types[] = {
    { "hs-fs", SYS_STATUS_DEV_TYPE_HS | (SYS_STATUS_SUB_TYPE_FS << SYS_STATUS_SUB_TYPE_SHIFT) },
    { "gp", SYS_STATUS_DEV_TYPE_GP },
};

/**
 * @brief Reads a clock index, following the 8-bit/32-bit extension rule.
 * @param msg Request bytes.
 * @param id8_offset Offset of the 8-bit clock index.
 * @param id32_offset Offset of the 32-bit clock index.
 * @return Clock index.
 */
static uint32_t clock_id_at(const uint8_t *msg, size_t id8_offset, size_t id32_offset)
{
    uint8_t id8 = msg[id8_offset];

    if (id8 == CLOCK_ID_EXTENDED)
    {
        return ldl_le_p(&msg[id32_offset]);
    }

    return id8;
}

/**
 * @brief Finds a known clock.
 * @param s TIFS model.
 * @param dev_id TI-SCI device ID.
 * @param clk_id Clock index within the device.
 * @return The clock, or NULL (after logging) if the model doesn't know it.
 */
static TiTifsClock *find_clock(TiTifsState *s, uint32_t dev_id, uint32_t clk_id)
{
    for (size_t i = 0; i < s->config.num_clocks; i++)
    {
        if (s->clocks[i].dev_id == dev_id && s->clocks[i].clk_id == clk_id)
        {
            return &s->clocks[i];
        }
    }

    qemu_log_mask(LOG_UNIMP, "%s: unknown clock dev %u clk %u\n", TYPE_TI_TIFS, dev_id, clk_id);
    return NULL;
}

/**
 * @brief TI_SCI_MSG_VERSION: reports the firmware identity and ABI.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_version(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    char description[32] = FIRMWARE_DESCRIPTION;

    memcpy(&reply->buf[reply->len], description, sizeof(description));
    reply->len += sizeof(description);
    stw_le_p(&reply->buf[reply->len], FIRMWARE_REVISION);
    reply->len += 2;
    tifs_put_u8(reply, ABI_MAJOR);
    tifs_put_u8(reply, ABI_MINOR);
}

/**
 * @brief TI_SCI_MSG_QUERY_FW_CAPS: reports generic capabilities only (no low-power modes).
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_query_fw_caps(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    tifs_put_u64(reply, CAPS_GENERIC);
}

/**
 * @brief TI_SCI_MSG_SYS_RESET: resets the whole SoC.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_sys_reset(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

/**
 * @brief TI_SCI_MSG_SET_DEVICE_STATE: u32 id @8, u8 state @16.
 *
 * Switching a processor's device on or off starts or stops its core; releasing
 * the board's power device (the SoC's power_off_dev_id) powers the system off.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_set_device_state(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    uint32_t id = ldl_le_p(&msg[8]);
    uint8_t state = msg[16];

    if (id >= TI_TIFS_NUM_DEVICES || state > DEVICE_SW_STATE_ON)
    {
        reply->ack = false;
        return;
    }

    s->device_state[id] = state;
    ti_tifs_proc_device_changed(s, id, state == DEVICE_SW_STATE_ON);

    if (id == s->config.power_off_dev_id && state == DEVICE_SW_STATE_AUTO_OFF)
    {
        qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
    }
}

/**
 * @brief TI_SCI_MSG_GET_DEVICE_STATE: u32 id @8; replies context loss, resets and states.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_get_device_state(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    uint32_t id = ldl_le_p(&msg[8]);

    if (id >= TI_TIFS_NUM_DEVICES)
    {
        reply->ack = false;
        return;
    }

    uint8_t programmed = s->device_state[id];

    tifs_put_u32(reply, 0);
    tifs_put_u32(reply, 0);
    tifs_put_u8(reply, programmed);
    tifs_put_u8(reply, programmed == DEVICE_SW_STATE_ON ? DEVICE_HW_STATE_ON : DEVICE_HW_STATE_OFF);
}

/**
 * @brief TI_SCI_MSG_SET_DEVICE_RESETS: accepted; device resets have no modeled effect yet.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_set_device_resets(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
}

/**
 * @brief TI_SCI_MSG_SET_CLOCK_STATE: u32 dev @8, u8 clk @12, u8 state @13, u32 clk @14.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_set_clock_state(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 12, 14));

    if (clock == NULL || msg[13] > CLOCK_SW_STATE_REQ)
    {
        reply->ack = false;
        return;
    }

    clock->state = msg[13];
}

/**
 * @brief TI_SCI_MSG_GET_CLOCK_STATE: u32 dev @8, u8 clk @12, u32 clk @13.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_get_clock_state(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 12, 13));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    tifs_put_u8(reply, clock->state);
    tifs_put_u8(reply, CLOCK_HW_STATE_READY);
}

/**
 * @brief TI_SCI_MSG_GET_NUM_CLOCK_PARENTS: u32 dev @8, u8 clk @12, u32 clk @13.
 *
 * A clock that isn't muxed reports its single fixed parent.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_get_num_clock_parents(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 12, 13));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    uint8_t num_parents = MAX(clock->num_parents, 1);

    tifs_put_u8(reply, num_parents);
    tifs_put_u32(reply, num_parents);
}

/**
 * @brief TI_SCI_MSG_GET_CLOCK_PARENT: u32 dev @8, u8 clk @12, u32 clk @13 (muxed clocks only).
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_get_clock_parent(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 12, 13));

    if (clock == NULL || clock->num_parents == 0)
    {
        reply->ack = false;
        return;
    }

    tifs_put_u8(reply, MIN(clock->parent, CLOCK_ID_EXTENDED));
    tifs_put_u32(reply, clock->parent);
}

/**
 * @brief TI_SCI_MSG_SET_CLOCK_PARENT: u32 dev @8, u8 clk @12, u8 parent @13, u32 clk @14,
 *        u32 parent @18. Only one of the clock's own parent options is accepted.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_set_clock_parent(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 12, 14));
    uint32_t parent = clock_id_at(msg, 13, 18);

    if (clock == NULL || parent <= clock->clk_id || parent > clock->clk_id + clock->num_parents)
    {
        reply->ack = false;
        return;
    }

    clock->parent = parent;
}

/**
 * @brief TI_SCI_MSG_SET_CLOCK_FREQ: u32 dev @8, u64 min/target/max @12/@20/@28, clk @36/@37.
 *
 * Any rate inside [min, max] is accepted exactly, as no PLL constraints are modeled.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_set_clock_freq(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 36, 37));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    clock->freq_hz = ldq_le_p(&msg[20]);
}

/**
 * @brief TI_SCI_MSG_QUERY_CLOCK_FREQ: same layout as set; replies the rate set would pick.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_query_clock_freq(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;

    if (find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 36, 37)) == NULL)
    {
        reply->ack = false;
        return;
    }

    tifs_put_u64(reply, ldq_le_p(&msg[20]));
}

/**
 * @brief TI_SCI_MSG_GET_CLOCK_FREQ: u32 dev @8, u8 clk @12, u32 clk @13.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
static void handle_get_clock_freq(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    const uint8_t *msg = req->msg;
    TiTifsClock *clock = find_clock(s, ldl_le_p(&msg[8]), clock_id_at(msg, 12, 13));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    tifs_put_u64(reply, clock->freq_hz);
}

static const RequestType request_types[] = {
    { MSG_VERSION, "VERSION", handle_version },
    { MSG_SYS_RESET, "SYS_RESET", handle_sys_reset },
    { MSG_QUERY_FW_CAPS, "QUERY_FW_CAPS", handle_query_fw_caps },
    { MSG_SET_CLOCK_STATE, "SET_CLOCK_STATE", handle_set_clock_state },
    { MSG_GET_CLOCK_STATE, "GET_CLOCK_STATE", handle_get_clock_state },
    { MSG_SET_CLOCK_PARENT, "SET_CLOCK_PARENT", handle_set_clock_parent },
    { MSG_GET_CLOCK_PARENT, "GET_CLOCK_PARENT", handle_get_clock_parent },
    { MSG_GET_NUM_CLOCK_PARENTS, "GET_NUM_CLOCK_PARENTS", handle_get_num_clock_parents },
    { MSG_SET_CLOCK_FREQ, "SET_CLOCK_FREQ", handle_set_clock_freq },
    { MSG_QUERY_CLOCK_FREQ, "QUERY_CLOCK_FREQ", handle_query_clock_freq },
    { MSG_GET_CLOCK_FREQ, "GET_CLOCK_FREQ", handle_get_clock_freq },
    { MSG_SET_DEVICE_STATE, "SET_DEVICE_STATE", handle_set_device_state },
    { MSG_GET_DEVICE_STATE, "GET_DEVICE_STATE", handle_get_device_state },
    { MSG_SET_DEVICE_RESETS, "SET_DEVICE_RESETS", handle_set_device_resets },
    { MSG_FWL_SET, "FWL_SET", ti_tifs_handle_fwl_set },
    { MSG_FWL_GET, "FWL_GET", ti_tifs_handle_fwl_get },
    { MSG_FWL_CHANGE_OWNER, "FWL_CHANGE_OWNER", ti_tifs_handle_fwl_change_owner },
    { MSG_SA2UL_GET_DKEK, "SA2UL_GET_DKEK", ti_tifs_handle_sa2ul_get_dkek },
    { MSG_READ_SWREV, "READ_SWREV", ti_tifs_handle_read_swrev },
    { MSG_READ_KEYCNT_KEYREV, "READ_KEYCNT_KEYREV", ti_tifs_handle_read_keycnt_keyrev },
    { MSG_PROC_REQUEST, "PROC_REQUEST", ti_tifs_handle_proc_request },
    { MSG_PROC_RELEASE, "PROC_RELEASE", ti_tifs_handle_proc_release },
    { MSG_PROC_HANDOVER, "PROC_HANDOVER", ti_tifs_handle_proc_handover },
    { MSG_SET_PROC_BOOT_CONFIG, "SET_PROC_BOOT_CONFIG", ti_tifs_handle_set_proc_boot_config },
    { MSG_SET_PROC_BOOT_CTRL, "SET_PROC_BOOT_CTRL", ti_tifs_handle_set_proc_boot_ctrl },
    { MSG_GET_PROC_BOOT_STATUS, "GET_PROC_BOOT_STATUS", ti_tifs_handle_get_proc_boot_status },
    { MSG_WAIT_PROC_BOOT_STATUS, "WAIT_PROC_BOOT_STATUS", ti_tifs_handle_wait_proc_boot_status },
};

/**
 * @brief Finds the handler for a message type.
 * @param type TI-SCI message type.
 * @return The dispatch entry, or NULL if the type isn't supported.
 */
static const RequestType *find_request_type(uint16_t type)
{
    for (size_t i = 0; i < ARRAY_SIZE(request_types); i++)
    {
        if (request_types[i].type == type)
        {
            return &request_types[i];
        }
    }

    return NULL;
}

/**
 * @brief Finds the host that sends on a thread.
 * @param s TIFS model.
 * @param thread Secure proxy thread.
 * @return The host, or NULL if no host sends on that thread.
 */
static const TiTifsHost *find_host_by_tx_thread(TiTifsState *s, unsigned thread)
{
    for (size_t i = 0; i < s->config.num_hosts; i++)
    {
        if (s->config.hosts[i].tx_thread == thread)
        {
            return &s->config.hosts[i];
        }
    }

    return NULL;
}

bool ti_tifs_is_host(TiTifsState *s, unsigned host_id)
{
    for (size_t i = 0; i < s->config.num_hosts; i++)
    {
        if (s->config.hosts[i].host_id == host_id)
        {
            return true;
        }
    }

    return false;
}

/**
 * @brief Runs the handler of a request and fills in the response header.
 * @param s TIFS model.
 * @param host Sending host.
 * @param thread Thread the request arrived on, for messages.
 * @param msg Request bytes from the TI-SCI header on, TI_K3_SPROXY_MSG_SIZE long.
 * @param reply Output: the response, header first.
 * @return true if the host asked for a response.
 */
static bool handle_request(TiTifsState *s, const TiTifsHost *host, unsigned thread,
                           const uint8_t *msg, TifsReply *reply)
{
    uint16_t type = lduw_le_p(&msg[TIFS_HDR_TYPE]);
    uint32_t flags = ldl_le_p(&msg[TIFS_HDR_FLAGS]);
    const RequestType *request = find_request_type(type);
    TifsRequest req = { .msg = msg, .host_id = host->host_id };

    *reply = (TifsReply) { .len = TIFS_HDR_SIZE, .ack = true };

    if (msg[TIFS_HDR_HOST] != host->host_id)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: host %u sent on thread %u of host %u\n",
                      TYPE_TI_TIFS, msg[TIFS_HDR_HOST], thread, host->host_id);
        reply->ack = false;
    }
    else if (request == NULL)
    {
        qemu_log_mask(LOG_UNIMP, "%s: unsupported TI-SCI message 0x%04x\n", TYPE_TI_TIFS, type);
        reply->ack = false;
    }
    else
    {
        request->handle(s, &req, reply);
    }

    /* The response header echoes type, host and sequence; only the flags change. */
    memcpy(reply->buf, msg, TIFS_HDR_FLAGS);
    stl_le_p(&reply->buf[TIFS_HDR_FLAGS], reply->ack ? FLAG_RESP_ACK : 0);

    if (!reply->ack)
    {
        reply->len = TIFS_HDR_SIZE;
    }

    return (flags & (FLAG_REQ_ACK_ON_RECEIVED | FLAG_REQ_ACK_ON_PROCESSED)) != 0;
}

/**
 * @brief Processes one request from the secure proxy and posts the response.
 *
 * Secure hosts' messages carry the secure header first: it is removed before
 * the request is handled and put back in front of the response.
 * @param opaque TIFS model.
 * @param thread Thread the request arrived on.
 * @param raw Message bytes as sent, TI_K3_SPROXY_MSG_SIZE long.
 */
static void ti_tifs_receive(void *opaque, unsigned thread, const uint8_t *raw)
{
    TiTifsState *s = opaque;
    const TiTifsHost *host = find_host_by_tx_thread(s, thread);
    size_t prefix = 0;
    uint8_t msg[TI_K3_SPROXY_MSG_SIZE] = { 0 };
    uint8_t out[TI_K3_SPROXY_MSG_SIZE] = { 0 };
    TifsReply reply;

    if (host == NULL)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: request on unassigned thread %u\n",
                      TYPE_TI_TIFS, thread);
        return;
    }

    prefix = host->secure ? TIFS_SECURE_HDR_SIZE : 0;
    memcpy(msg, raw + prefix, TI_K3_SPROXY_MSG_SIZE - prefix);

    if (!handle_request(s, host, thread, msg, &reply))
    {
        return;
    }

    memcpy(out + prefix, reply.buf, reply.len);

    if (!ti_k3_sproxy_post(s->sproxy, host->rx_thread, out, prefix + reply.len))
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: host %u response queue full, response dropped\n",
                      TYPE_TI_TIFS, host->host_id);
    }
}

/**
 * @brief Reads SYS_STATUS.
 * @param opaque TIFS model.
 * @param offset Byte offset (always 0).
 * @param size Access size in bytes.
 * @return The device type and sub-type.
 */
static uint64_t sys_status_read(void *opaque, hwaddr offset, unsigned size)
{
    TiTifsState *s = opaque;

    return s->sys_status;
}

/**
 * @brief Ignores writes to the read-only SYS_STATUS and logs them.
 * @param opaque TIFS model.
 * @param offset Byte offset (always 0).
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void sys_status_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "%s: write 0x%" PRIx64 " to read-only SYS_STATUS\n",
                  TYPE_TI_TIFS, value);
}

static const MemoryRegionOps sys_status_ops = {
    .read = sys_status_read,
    .write = sys_status_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/**
 * @brief Finds the SYS_STATUS value of a device type.
 * @param name Device type name.
 * @param sys_status Output: SYS_STATUS value.
 * @return true if the name is a known device type.
 */
static bool find_device_type(const char *name, uint32_t *sys_status)
{
    for (size_t i = 0; i < ARRAY_SIZE(device_types); i++)
    {
        if (strcmp(device_types[i].name, name) == 0)
        {
            *sys_status = device_types[i].sys_status;
            return true;
        }
    }

    return false;
}

void ti_tifs_configure(TiTifsState *tifs, const TiTifsConfig *config)
{
    tifs->config = *config;
}

/**
 * @brief Checks the device type, connects to the secure proxy, assigns host threads,
 *        allocates clock, processor and firewall state and creates the SYS_STATUS register.
 * @param dev TIFS model.
 * @param errp Error output.
 */
static void ti_tifs_realize(DeviceState *dev, Error **errp)
{
    TiTifsState *s = TI_TIFS(dev);

    if (s->sproxy == NULL)
    {
        error_setg(errp, "%s: 'sproxy' link not set", TYPE_TI_TIFS);
        return;
    }

    if (s->device_type == NULL)
    {
        s->device_type = g_strdup(DEFAULT_DEVICE_TYPE);
    }

    if (!find_device_type(s->device_type, &s->sys_status))
    {
        error_setg(errp, "%s: device-type '%s' isn't supported (use 'hs-fs' or 'gp')",
                   TYPE_TI_TIFS, s->device_type);
        return;
    }

    memory_region_init_io(&s->sys_status_mmio, OBJECT(dev), &sys_status_ops, s,
                          "tifs.sys-status", TI_TIFS_SYS_STATUS_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->sys_status_mmio);

    s->clocks = g_new(TiTifsClock, s->config.num_clocks);
    s->processors = g_new(TiTifsProcessorState, s->config.num_processors);
    s->power_down_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, ti_tifs_proc_power_down_poll, s);
    s->firewall_regions = g_new(TiTifsFirewallRegion *, s->config.num_firewalls);

    for (size_t i = 0; i < s->config.num_firewalls; i++)
    {
        s->firewall_regions[i] = g_new(TiTifsFirewallRegion, s->config.firewalls[i].num_regions);
    }

    ti_k3_sproxy_set_handler(s->sproxy, ti_tifs_receive, s);

    for (size_t i = 0; i < s->config.num_hosts; i++)
    {
        ti_k3_sproxy_set_to_host(s->sproxy, s->config.hosts[i].rx_thread);
    }
}

/**
 * @brief Frees the clock, processor and firewall state.
 * @param dev TIFS model.
 */
static void ti_tifs_unrealize(DeviceState *dev)
{
    TiTifsState *s = TI_TIFS(dev);

    for (size_t i = 0; i < s->config.num_firewalls; i++)
    {
        g_free(s->firewall_regions[i]);
    }

    g_clear_pointer(&s->firewall_regions, g_free);
    g_clear_pointer(&s->power_down_timer, timer_free);
    g_clear_pointer(&s->processors, g_free);
    g_clear_pointer(&s->clocks, g_free);
}

/**
 * @brief Returns all devices to auto-off, all clocks to their defaults (muxes on their first
 *        parent), processors to unowned and firewall regions to the firmware.
 * @param obj TIFS model.
 * @param type Reset type.
 */
static void ti_tifs_reset_hold(Object *obj, ResetType type)
{
    TiTifsState *s = TI_TIFS(obj);

    memset(s->device_state, 0, sizeof(s->device_state));
    memcpy(s->clocks, s->config.clocks, s->config.num_clocks * sizeof(*s->clocks));
    ti_tifs_proc_reset(s);
    ti_tifs_security_reset(s);

    for (size_t i = 0; i < s->config.num_clocks; i++)
    {
        TiTifsClock *clock = &s->clocks[i];

        if (clock->num_parents > 0 && clock->parent == 0)
        {
            clock->parent = clock->clk_id + 1;
        }
    }
}

static const Property ti_tifs_properties[] = {
    DEFINE_PROP_LINK("sproxy", TiTifsState, sproxy, TYPE_TI_K3_SPROXY, TiK3SproxyState *),
    DEFINE_PROP_STRING("device-type", TiTifsState, device_type),
};

/**
 * @brief Sets up realize, reset and properties.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_tifs_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = ti_tifs_realize;
    dc->unrealize = ti_tifs_unrealize;
    dc->user_creatable = false;
    rc->phases.hold = ti_tifs_reset_hold;
    device_class_set_props(dc, ti_tifs_properties);
}

static const TypeInfo ti_tifs_types[] = {
    {
        .name = TYPE_TI_TIFS,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiTifsState),
        .class_init = ti_tifs_class_init,
    },
};

DEFINE_TYPES(ti_tifs_types)
