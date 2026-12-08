/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief Private to the TIFS model: TI-SCI message building blocks shared by its message groups.
 *
 * Message layouts are the packed little-endian structures of the TI-SCI
 * protocol (public TI-SCI documentation; Linux drivers/firmware/ti_sci.h,
 * TF-A drivers/ti/ti_sci/ti_sci_protocol.h, OP-TEE
 * core/arch/arm/plat-k3/drivers/ti_sci_protocol.h). Offsets in the handlers'
 * comments are byte offsets from the start of the message; the 8-byte header
 * comes first.
 */

#ifndef VAM64X_TI_TIFS_MSG_H
#define VAM64X_TI_TIFS_MSG_H

#include "qemu/bswap.h"
#include "ti-tifs.h"

/* Secure header in front of the header on secure hosts' threads: u16 checksum, u16 reserved. */
#define TIFS_SECURE_HDR_SIZE 4

/* Largest reply a handler may build: it must fit behind a secure header too. */
#define TIFS_REPLY_MAX (TI_K3_SPROXY_MSG_SIZE - TIFS_SECURE_HDR_SIZE)

/* Header: u16 type, u8 host, u8 seq, u32 flags. */
#define TIFS_HDR_SIZE 8
#define TIFS_HDR_TYPE 0
#define TIFS_HDR_HOST 2
#define TIFS_HDR_FLAGS 4

/** Response under construction. */
typedef struct TifsReply
{
    uint8_t buf[TIFS_REPLY_MAX];         /**< Response bytes, header first. */
    size_t len;                          /**< Bytes used, at least TIFS_HDR_SIZE. */
    bool ack;                            /**< false sends a NAK. */
} TifsReply;

/** A request being handled. */
typedef struct TifsRequest
{
    const uint8_t *msg;    /**< Request bytes from the header on, TI_K3_SPROXY_MSG_SIZE long. */
    uint8_t host_id;       /**< Host that sent it (already checked against its thread). */
} TifsRequest;

/**
 * @brief Handles one request type.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response to fill; starts as an empty ACK.
 */
typedef void (*TifsRequestHandler)(TiTifsState *s, const TifsRequest *req, TifsReply *reply);

/**
 * @brief Appends a byte to a reply.
 * @param reply Reply.
 * @param value Byte to append.
 */
static inline void tifs_put_u8(TifsReply *reply, uint8_t value)
{
    reply->buf[reply->len] = value;
    reply->len += 1;
}

/**
 * @brief Appends a little-endian 16-bit value to a reply.
 * @param reply Reply.
 * @param value Value to append.
 */
static inline void tifs_put_u16(TifsReply *reply, uint16_t value)
{
    stw_le_p(&reply->buf[reply->len], value);
    reply->len += 2;
}

/**
 * @brief Appends a little-endian 32-bit value to a reply.
 * @param reply Reply.
 * @param value Value to append.
 */
static inline void tifs_put_u32(TifsReply *reply, uint32_t value)
{
    stl_le_p(&reply->buf[reply->len], value);
    reply->len += 4;
}

/**
 * @brief Appends a little-endian 64-bit value to a reply.
 * @param reply Reply.
 * @param value Value to append.
 */
static inline void tifs_put_u64(TifsReply *reply, uint64_t value)
{
    stq_le_p(&reply->buf[reply->len], value);
    reply->len += 8;
}

/**
 * @brief Appends bytes to a reply.
 * @param reply Reply.
 * @param data Bytes to append.
 * @param len Number of bytes; the caller keeps the reply within TI_K3_SPROXY_MSG_SIZE.
 */
static inline void tifs_put_bytes(TifsReply *reply, const void *data, size_t len)
{
    memcpy(&reply->buf[reply->len], data, len);
    reply->len += len;
}

/**
 * @brief Tells whether a host ID belongs to a host the firmware serves.
 * @param s TIFS model.
 * @param host_id TI-SCI host ID.
 * @return true if the host is in the SoC's host table.
 */
bool ti_tifs_is_host(TiTifsState *s, unsigned host_id);

/* ti-tifs-proc.c: processor control. */
void ti_tifs_handle_proc_request(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_proc_release(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_proc_handover(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_set_proc_boot_config(TiTifsState *s, const TifsRequest *req,
                                         TifsReply *reply);
void ti_tifs_handle_set_proc_boot_ctrl(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_get_proc_boot_status(TiTifsState *s, const TifsRequest *req,
                                         TifsReply *reply);
void ti_tifs_handle_wait_proc_boot_status(TiTifsState *s, const TifsRequest *req,
                                          TifsReply *reply);

/**
 * @brief Starts or stops the core behind a device, if the device is a processor's.
 * @param s TIFS model.
 * @param dev_id TI-SCI device ID whose state changed.
 * @param on true if the device was switched on.
 */
void ti_tifs_proc_device_changed(TiTifsState *s, uint32_t dev_id, bool on);

/**
 * @brief Powers off the cores that were switched off and have halted in WFI; polls again while
 *        any is still running.
 * @param opaque TIFS model.
 */
void ti_tifs_proc_power_down_poll(void *opaque);

/**
 * @brief Returns processors to their reset state (unowned, boot vector 0, no power-down pending).
 * @param s TIFS model.
 */
void ti_tifs_proc_reset(TiTifsState *s);

/* ti-tifs-security.c: firewalls and keys. */
void ti_tifs_handle_fwl_set(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_fwl_get(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_fwl_change_owner(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_sa2ul_get_dkek(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_read_swrev(TiTifsState *s, const TifsRequest *req, TifsReply *reply);
void ti_tifs_handle_read_keycnt_keyrev(TiTifsState *s, const TifsRequest *req,
                                       TifsReply *reply);

/**
 * @brief Returns every firewall region to the firmware with no permissions.
 * @param s TIFS model.
 */
void ti_tifs_security_reset(TiTifsState *s);

#endif
