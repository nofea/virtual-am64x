/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TIFS model, security services: firewall regions, derived keys and OTP revisions.
 *
 * These are the services OP-TEE uses at boot (core/arch/arm/plat-k3/: claims
 * the SA2UL TRNG firewall, reads its hardware unique key and the secure
 * board-configuration revision). Layouts: OP-TEE
 * core/arch/arm/plat-k3/drivers/ti_sci_protocol.h.
 *
 * Firewall settings are recorded and reported back, but the bus doesn't
 * enforce them. The derived key (DKEK) is a fixed function of label and
 * context: the model has no device secret, so keys it hands out aren't
 * confidential (accepted risk, doc/architecture.md).
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "crypto/hmac.h"
#include "ti-tifs-msg.h"

/* FWL_SET request / FWL_GET response: u16 fwl @8, u16 region @10, u32 n_perm @12,
 * u32 control @16, u32 permissions[3] @20, u64 start @32, u64 end @40. */
#define FWL_ID 8
#define FWL_REGION 10
#define FWL_NUM_PERMISSIONS 12
#define FWL_CONTROL 16
#define FWL_PERMISSIONS 20
#define FWL_START 32
#define FWL_END 40

/* FWL_CHANGE_OWNER request: u16 fwl @8, u16 region @10, u8 owner host @12. */
#define FWL_OWNER 12

/* SA2UL_GET_DKEK request: u8 instance @8, u8 label length @9, u8 context length @10,
 * label then context @11, 41 bytes at most. */
#define DKEK_INSTANCE 8
#define DKEK_LABEL_LEN 9
#define DKEK_CONTEXT_LEN 10
#define DKEK_LABEL_AND_CONTEXT 11
#define DKEK_LABEL_AND_CONTEXT_MAX 41
#define DKEK_LEN 32

/* The AM64x has one SA2UL instance. */
#define SA2UL_INSTANCES 1

/*
 * Stand-in for the device-unique secret TIFS derives keys from. It is public:
 * every model derives the same keys, so they survive restarts and replays.
 */
static const char dkek_model_key[] = "virtual-am64x TIFS model DKEK";

#define NO_OWNER (-1)

/**
 * @brief Finds the firewall region a request names.
 * @param s TIFS model.
 * @param req Request with u16 firewall ID @8 and u16 region @10.
 * @return The region, or NULL (after logging) if the firewall or region isn't known.
 */
static TiTifsFirewallRegion *find_region(TiTifsState *s, const TifsRequest *req)
{
    uint16_t fwl_id = lduw_le_p(&req->msg[FWL_ID]);
    uint16_t region = lduw_le_p(&req->msg[FWL_REGION]);

    for (size_t i = 0; i < s->config.num_firewalls; i++)
    {
        const TiTifsFirewall *firewall = &s->config.firewalls[i];

        if (firewall->fwl_id == fwl_id && region < firewall->num_regions)
        {
            return &s->firewall_regions[i][region];
        }
    }

    qemu_log_mask(LOG_UNIMP, "%s: unknown firewall %u region %u\n", TYPE_TI_TIFS, fwl_id,
                  region);
    return NULL;
}

/**
 * @brief TI_SCI_MSG_FWL_CHANGE_OWNER: gives a region to a host; replies fwl, region, owner,
 *        owner privilege ID and permission bits (not modeled: 0).
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_fwl_change_owner(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    TiTifsFirewallRegion *region = find_region(s, req);
    uint8_t owner = req->msg[FWL_OWNER];

    if (region == NULL || !ti_tifs_is_host(s, owner))
    {
        reply->ack = false;
        return;
    }

    region->owner = owner;
    tifs_put_bytes(reply, &req->msg[FWL_ID], 4);
    tifs_put_u8(reply, owner);
    tifs_put_u8(reply, 0);
    tifs_put_u16(reply, 0);
}

/**
 * @brief TI_SCI_MSG_FWL_SET: programs a region the requesting host owns.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_fwl_set(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    TiTifsFirewallRegion *region = find_region(s, req);
    uint32_t num_permissions = ldl_le_p(&req->msg[FWL_NUM_PERMISSIONS]);

    if (region == NULL || region->owner != req->host_id ||
        num_permissions > TI_TIFS_FWL_PERMISSION_SLOTS)
    {
        reply->ack = false;
        return;
    }

    region->control = ldl_le_p(&req->msg[FWL_CONTROL]);
    region->num_permissions = num_permissions;

    for (size_t i = 0; i < TI_TIFS_FWL_PERMISSION_SLOTS; i++)
    {
        region->permissions[i] = i < num_permissions ?
                                 ldl_le_p(&req->msg[FWL_PERMISSIONS + 4 * i]) : 0;
    }

    region->start_address = ldq_le_p(&req->msg[FWL_START]);
    region->end_address = ldq_le_p(&req->msg[FWL_END]);
}

/**
 * @brief TI_SCI_MSG_FWL_GET: u16 fwl @8, u16 region @10, u32 n_perm @12; replies the settings.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_fwl_get(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    TiTifsFirewallRegion *region = find_region(s, req);

    if (region == NULL || ldl_le_p(&req->msg[FWL_NUM_PERMISSIONS]) > TI_TIFS_FWL_PERMISSION_SLOTS)
    {
        reply->ack = false;
        return;
    }

    tifs_put_bytes(reply, &req->msg[FWL_ID], 4);
    tifs_put_u32(reply, region->num_permissions);
    tifs_put_u32(reply, region->control);

    for (size_t i = 0; i < TI_TIFS_FWL_PERMISSION_SLOTS; i++)
    {
        tifs_put_u32(reply, region->permissions[i]);
    }

    tifs_put_u64(reply, region->start_address);
    tifs_put_u64(reply, region->end_address);
}

/**
 * @brief Derives a key from a label and context with HMAC-SHA256 under the model key.
 * @param label_and_context Label bytes followed by context bytes.
 * @param label_len Label length.
 * @param context_len Context length.
 * @param key Output: DKEK_LEN bytes.
 * @return true on success.
 */
static bool derive_key(const uint8_t *label_and_context, uint8_t label_len, uint8_t context_len,
                       uint8_t key[DKEK_LEN])
{
    g_autoptr(QCryptoHmac) hmac = qcrypto_hmac_new(QCRYPTO_HASH_ALGO_SHA256,
                                                   (const uint8_t *)dkek_model_key,
                                                   strlen(dkek_model_key), &error_abort);
    uint8_t lengths[2] = { label_len, context_len };
    struct iovec input[2] = {
        { .iov_base = lengths, .iov_len = sizeof(lengths) },
        { .iov_base = (void *)label_and_context, .iov_len = label_len + context_len },
    };
    g_autofree uint8_t *digest = NULL;
    size_t digest_len = 0;

    if (qcrypto_hmac_bytesv(hmac, input, ARRAY_SIZE(input), &digest, &digest_len, NULL) < 0 ||
        digest_len != DKEK_LEN)
    {
        return false;
    }

    memcpy(key, digest, DKEK_LEN);
    return true;
}

/**
 * @brief TI_SCI_MSG_SA2UL_GET_DKEK: replies a 32-byte key derived from label and context.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_sa2ul_get_dkek(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    uint8_t label_len = req->msg[DKEK_LABEL_LEN];
    uint8_t context_len = req->msg[DKEK_CONTEXT_LEN];
    uint8_t key[DKEK_LEN];

    if (req->msg[DKEK_INSTANCE] >= SA2UL_INSTANCES ||
        label_len + context_len > DKEK_LABEL_AND_CONTEXT_MAX ||
        !derive_key(&req->msg[DKEK_LABEL_AND_CONTEXT], label_len, context_len, key))
    {
        reply->ack = false;
        return;
    }

    tifs_put_bytes(reply, key, sizeof(key));
}

/**
 * @brief TI_SCI_MSG_READ_SWREV: u8 identifier @8; replies u32 revision. No OTP revision has
 *        been programmed, as on a device fresh from the factory.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_read_swrev(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    tifs_put_u32(reply, 0);
}

/**
 * @brief TI_SCI_MSG_READ_KEYCNT_KEYREV: replies u32 key count and u32 key revision; no
 *        customer keys are programmed (HS-FS and GP devices).
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_read_keycnt_keyrev(TiTifsState *s, const TifsRequest *req,
                                       TifsReply *reply)
{
    tifs_put_u32(reply, 0);
    tifs_put_u32(reply, 0);
}

void ti_tifs_security_reset(TiTifsState *s)
{
    for (size_t i = 0; i < s->config.num_firewalls; i++)
    {
        for (size_t r = 0; r < s->config.firewalls[i].num_regions; r++)
        {
            s->firewall_regions[i][r] = (TiTifsFirewallRegion) { .owner = NO_OWNER };
        }
    }
}
