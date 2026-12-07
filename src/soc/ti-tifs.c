/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TIFS behaviour model: answers TI-SCI requests arriving over the secure proxy.
 *
 * Message layouts are the packed little-endian structures of the TI-SCI
 * protocol (public TI-SCI documentation; Linux drivers/firmware/ti_sci.h).
 * Field offsets below are byte offsets from the start of the message.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "system/runstate.h"
#include "ti-tifs.h"

/* Header: u16 type, u8 host, u8 seq, u32 flags. */
#define HDR_SIZE 8
#define HDR_TYPE 0
#define HDR_HOST 2
#define HDR_FLAGS 4

#define FLAG_REQ_ACK_ON_RECEIVED (1u << 0)
#define FLAG_REQ_ACK_ON_PROCESSED (1u << 1)
#define FLAG_RESP_ACK (1u << 1)

#define MSG_VERSION 0x0002
#define MSG_SYS_RESET 0x0005
#define MSG_QUERY_FW_CAPS 0x0022
#define MSG_SET_CLOCK_STATE 0x0100
#define MSG_GET_CLOCK_STATE 0x0101
#define MSG_GET_NUM_CLOCK_PARENTS 0x0104
#define MSG_SET_CLOCK_FREQ 0x010c
#define MSG_QUERY_CLOCK_FREQ 0x010d
#define MSG_GET_CLOCK_FREQ 0x010e
#define MSG_SET_DEVICE_STATE 0x0200
#define MSG_GET_DEVICE_STATE 0x0201
#define MSG_SET_DEVICE_RESETS 0x0202

#define DEVICE_SW_STATE_ON 2
#define DEVICE_HW_STATE_OFF 0
#define DEVICE_HW_STATE_ON 1
#define CLOCK_SW_STATE_REQ 2
#define CLOCK_HW_STATE_READY 1
#define CAPS_GENERIC (1ull << 0)

/* A clock index of 255 means the real index is in the 32-bit field that follows. */
#define CLOCK_ID_EXTENDED 255

#define FIRMWARE_DESCRIPTION "virtual-am64x TIFS model"
#define FIRMWARE_REVISION 1
#define ABI_MAJOR 3
#define ABI_MINOR 1

/** Response under construction. */
typedef struct Reply
{
    uint8_t buf[TI_K3_SPROXY_MSG_SIZE];  /**< Response bytes, header first. */
    size_t len;                          /**< Bytes used, at least HDR_SIZE. */
    bool ack;                            /**< false sends a NAK. */
} Reply;

/**
 * @brief Handles one request type.
 * @param s TIFS model.
 * @param req Request bytes, TI_K3_SPROXY_MSG_SIZE long.
 * @param reply Response to fill; starts as an empty ACK.
 */
typedef void (*RequestHandler)(TiTifsState *s, const uint8_t *req, Reply *reply);

/** Entry of the request dispatch table. */
typedef struct RequestType
{
    uint16_t type;            /**< TI-SCI message type. */
    const char *name;         /**< Name for logs. */
    RequestHandler handle;    /**< Handler. */
} RequestType;

/**
 * @brief Appends a byte to a reply.
 * @param reply Reply.
 * @param value Byte to append.
 */
static void put_u8(Reply *reply, uint8_t value)
{
    reply->buf[reply->len] = value;
    reply->len += 1;
}

/**
 * @brief Appends a little-endian 32-bit value to a reply.
 * @param reply Reply.
 * @param value Value to append.
 */
static void put_u32(Reply *reply, uint32_t value)
{
    stl_le_p(&reply->buf[reply->len], value);
    reply->len += 4;
}

/**
 * @brief Appends a little-endian 64-bit value to a reply.
 * @param reply Reply.
 * @param value Value to append.
 */
static void put_u64(Reply *reply, uint64_t value)
{
    stq_le_p(&reply->buf[reply->len], value);
    reply->len += 8;
}

/**
 * @brief Reads a clock index, following the 8-bit/32-bit extension rule.
 * @param req Request bytes.
 * @param id8_offset Offset of the 8-bit clock index.
 * @param id32_offset Offset of the 32-bit clock index.
 * @return Clock index.
 */
static uint32_t clock_id_at(const uint8_t *req, size_t id8_offset, size_t id32_offset)
{
    uint8_t id8 = req[id8_offset];

    if (id8 == CLOCK_ID_EXTENDED)
    {
        return ldl_le_p(&req[id32_offset]);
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
    for (size_t i = 0; i < s->num_clocks; i++)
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
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_version(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    char description[32] = FIRMWARE_DESCRIPTION;

    memcpy(&reply->buf[reply->len], description, sizeof(description));
    reply->len += sizeof(description);
    stw_le_p(&reply->buf[reply->len], FIRMWARE_REVISION);
    reply->len += 2;
    put_u8(reply, ABI_MAJOR);
    put_u8(reply, ABI_MINOR);
}

/**
 * @brief TI_SCI_MSG_QUERY_FW_CAPS: reports generic capabilities only (no low-power modes).
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_query_fw_caps(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    put_u64(reply, CAPS_GENERIC);
}

/**
 * @brief TI_SCI_MSG_SYS_RESET: resets the whole SoC.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_sys_reset(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

/**
 * @brief TI_SCI_MSG_SET_DEVICE_STATE: u32 id @8, u8 state @16.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_set_device_state(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    uint32_t id = ldl_le_p(&req[8]);
    uint8_t state = req[16];

    if (id >= TI_TIFS_NUM_DEVICES || state > DEVICE_SW_STATE_ON)
    {
        reply->ack = false;
        return;
    }

    s->device_state[id] = state;
}

/**
 * @brief TI_SCI_MSG_GET_DEVICE_STATE: u32 id @8; replies context loss, resets and states.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_get_device_state(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    uint32_t id = ldl_le_p(&req[8]);

    if (id >= TI_TIFS_NUM_DEVICES)
    {
        reply->ack = false;
        return;
    }

    uint8_t programmed = s->device_state[id];

    put_u32(reply, 0);
    put_u32(reply, 0);
    put_u8(reply, programmed);
    put_u8(reply, programmed == DEVICE_SW_STATE_ON ? DEVICE_HW_STATE_ON : DEVICE_HW_STATE_OFF);
}

/**
 * @brief TI_SCI_MSG_SET_DEVICE_RESETS: accepted; device resets have no modeled effect yet.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_set_device_resets(TiTifsState *s, const uint8_t *req, Reply *reply)
{
}

/**
 * @brief TI_SCI_MSG_SET_CLOCK_STATE: u32 dev @8, u8 clk @12, u8 state @13, u32 clk @14.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_set_clock_state(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    TiTifsClock *clock = find_clock(s, ldl_le_p(&req[8]), clock_id_at(req, 12, 14));

    if (clock == NULL || req[13] > CLOCK_SW_STATE_REQ)
    {
        reply->ack = false;
        return;
    }

    clock->state = req[13];
}

/**
 * @brief TI_SCI_MSG_GET_CLOCK_STATE: u32 dev @8, u8 clk @12, u32 clk @13.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_get_clock_state(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    TiTifsClock *clock = find_clock(s, ldl_le_p(&req[8]), clock_id_at(req, 12, 13));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    put_u8(reply, clock->state);
    put_u8(reply, CLOCK_HW_STATE_READY);
}

/**
 * @brief TI_SCI_MSG_GET_NUM_CLOCK_PARENTS: known clocks have a single fixed parent.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_get_num_clock_parents(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    if (find_clock(s, ldl_le_p(&req[8]), clock_id_at(req, 12, 13)) == NULL)
    {
        reply->ack = false;
        return;
    }

    put_u8(reply, 1);
    put_u32(reply, 1);
}

/**
 * @brief TI_SCI_MSG_SET_CLOCK_FREQ: u32 dev @8, u64 min/target/max @12/@20/@28, clk @36/@37.
 *
 * Any rate inside [min, max] is accepted exactly, as no PLL constraints are modeled.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_set_clock_freq(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    TiTifsClock *clock = find_clock(s, ldl_le_p(&req[8]), clock_id_at(req, 36, 37));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    clock->freq_hz = ldq_le_p(&req[20]);
}

/**
 * @brief TI_SCI_MSG_QUERY_CLOCK_FREQ: same layout as set; replies the rate set would pick.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_query_clock_freq(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    if (find_clock(s, ldl_le_p(&req[8]), clock_id_at(req, 36, 37)) == NULL)
    {
        reply->ack = false;
        return;
    }

    put_u64(reply, ldq_le_p(&req[20]));
}

/**
 * @brief TI_SCI_MSG_GET_CLOCK_FREQ: u32 dev @8, u8 clk @12, u32 clk @13.
 * @param s TIFS model.
 * @param req Request bytes.
 * @param reply Response.
 */
static void handle_get_clock_freq(TiTifsState *s, const uint8_t *req, Reply *reply)
{
    TiTifsClock *clock = find_clock(s, ldl_le_p(&req[8]), clock_id_at(req, 12, 13));

    if (clock == NULL)
    {
        reply->ack = false;
        return;
    }

    put_u64(reply, clock->freq_hz);
}

static const RequestType request_types[] = {
    { MSG_VERSION, "VERSION", handle_version },
    { MSG_SYS_RESET, "SYS_RESET", handle_sys_reset },
    { MSG_QUERY_FW_CAPS, "QUERY_FW_CAPS", handle_query_fw_caps },
    { MSG_SET_CLOCK_STATE, "SET_CLOCK_STATE", handle_set_clock_state },
    { MSG_GET_CLOCK_STATE, "GET_CLOCK_STATE", handle_get_clock_state },
    { MSG_GET_NUM_CLOCK_PARENTS, "GET_NUM_CLOCK_PARENTS", handle_get_num_clock_parents },
    { MSG_SET_CLOCK_FREQ, "SET_CLOCK_FREQ", handle_set_clock_freq },
    { MSG_QUERY_CLOCK_FREQ, "QUERY_CLOCK_FREQ", handle_query_clock_freq },
    { MSG_GET_CLOCK_FREQ, "GET_CLOCK_FREQ", handle_get_clock_freq },
    { MSG_SET_DEVICE_STATE, "SET_DEVICE_STATE", handle_set_device_state },
    { MSG_GET_DEVICE_STATE, "GET_DEVICE_STATE", handle_get_device_state },
    { MSG_SET_DEVICE_RESETS, "SET_DEVICE_RESETS", handle_set_device_resets },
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
    for (size_t i = 0; i < s->num_hosts; i++)
    {
        if (s->hosts[i].tx_thread == thread)
        {
            return &s->hosts[i];
        }
    }

    return NULL;
}

/**
 * @brief Processes one request from the secure proxy and posts the response.
 * @param opaque TIFS model.
 * @param thread Thread the request arrived on.
 * @param req Request bytes, TI_K3_SPROXY_MSG_SIZE long.
 */
static void ti_tifs_receive(void *opaque, unsigned thread, const uint8_t *req)
{
    TiTifsState *s = opaque;
    const TiTifsHost *host = find_host_by_tx_thread(s, thread);

    if (host == NULL)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: request on unassigned thread %u\n",
                      TYPE_TI_TIFS, thread);
        return;
    }

    uint16_t type = lduw_le_p(&req[HDR_TYPE]);
    uint32_t flags = ldl_le_p(&req[HDR_FLAGS]);
    const RequestType *request = find_request_type(type);
    Reply reply = { .len = HDR_SIZE, .ack = true };

    if (req[HDR_HOST] != host->host_id)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: host %u sent on thread %u of host %u\n",
                      TYPE_TI_TIFS, req[HDR_HOST], thread, host->host_id);
        reply.ack = false;
    }
    else if (request == NULL)
    {
        qemu_log_mask(LOG_UNIMP, "%s: unsupported TI-SCI message 0x%04x\n", TYPE_TI_TIFS, type);
        reply.ack = false;
    }
    else
    {
        request->handle(s, req, &reply);
    }

    if ((flags & (FLAG_REQ_ACK_ON_RECEIVED | FLAG_REQ_ACK_ON_PROCESSED)) == 0)
    {
        return;
    }

    /* The response header echoes type, host and sequence; only the flags change. */
    memcpy(reply.buf, req, HDR_FLAGS);
    stl_le_p(&reply.buf[HDR_FLAGS], reply.ack ? FLAG_RESP_ACK : 0);

    if (!reply.ack)
    {
        reply.len = HDR_SIZE;
    }

    if (!ti_k3_sproxy_post(s->sproxy, host->rx_thread, reply.buf, reply.len))
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: host %u response queue full, response dropped\n",
                      TYPE_TI_TIFS, host->host_id);
    }
}

void ti_tifs_configure(TiTifsState *tifs, const TiTifsHost *hosts, size_t num_hosts,
                       const TiTifsClock *clocks, size_t num_clocks)
{
    tifs->hosts = hosts;
    tifs->num_hosts = num_hosts;
    tifs->clock_defaults = clocks;
    tifs->num_clocks = num_clocks;
}

/**
 * @brief Connects to the secure proxy and assigns host threads.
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

    s->clocks = g_new(TiTifsClock, s->num_clocks);
    ti_k3_sproxy_set_handler(s->sproxy, ti_tifs_receive, s);

    for (size_t i = 0; i < s->num_hosts; i++)
    {
        ti_k3_sproxy_set_to_host(s->sproxy, s->hosts[i].rx_thread);
    }
}

/**
 * @brief Frees the clock state.
 * @param dev TIFS model.
 */
static void ti_tifs_unrealize(DeviceState *dev)
{
    TiTifsState *s = TI_TIFS(dev);

    g_free(s->clocks);
    s->clocks = NULL;
}

/**
 * @brief Returns all devices to auto-off and all clocks to their defaults.
 * @param obj TIFS model.
 * @param type Reset type.
 */
static void ti_tifs_reset_hold(Object *obj, ResetType type)
{
    TiTifsState *s = TI_TIFS(obj);

    memset(s->device_state, 0, sizeof(s->device_state));
    memcpy(s->clocks, s->clock_defaults, s->num_clocks * sizeof(*s->clocks));
}

static const Property ti_tifs_properties[] = {
    DEFINE_PROP_LINK("sproxy", TiTifsState, sproxy, TYPE_TI_K3_SPROXY, TiK3SproxyState *),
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
