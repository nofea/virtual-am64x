/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 SA2UL model: engine enables and the EIP-76D TRNG. See ti-k3-sa2ul.h.
 */

#include "qemu/osdep.h"
#include "qemu/guest-random.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "ti-k3-sa2ul.h"

#define REG_ES 0x0008
#define REG_EEC 0x1000
#define ENGINE_TRNG (1u << 3)

#define REG_TRNG_OUTPUT_0 0x00
#define REG_TRNG_OUTPUT_3 0x0c
#define REG_TRNG_STATUS 0x10
#define REG_TRNG_CONTROL 0x14
#define REG_TRNG_CONFIG 0x18
#define REG_TRNG_ALARMSTOP 0x2c

#define TRNG_STATUS_READY (1u << 0)
#define TRNG_CONTROL_ENABLE (1u << 10)

/**
 * @brief Fills the output registers with fresh random bits and marks them ready.
 * @param s SA2UL.
 */
static void trng_refill(TiK3Sa2ulState *s)
{
    qemu_guest_getrandom_nofail(s->trng_output, sizeof(s->trng_output));
    s->trng_ready = true;
}

/**
 * @brief Reads an SA2UL register.
 * @param opaque SA2UL.
 * @param offset Register offset.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t engine_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3Sa2ulState *s = opaque;

    switch (offset)
    {
    case REG_ES:
        return s->eec & ENGINE_TRNG;

    case REG_EEC:
        return s->eec;

    default:
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented register read (offset 0x%" HWADDR_PRIx ")\n",
                      TYPE_TI_K3_SA2UL, offset);
        return 0;
    }
}

/**
 * @brief Writes an SA2UL register; only the TRNG engine can actually be enabled.
 * @param opaque SA2UL.
 * @param offset Register offset.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void engine_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3Sa2ulState *s = opaque;

    if (offset != REG_EEC)
    {
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented register write (offset 0x%"
                      HWADDR_PRIx ", value 0x%" PRIx64 ")\n", TYPE_TI_K3_SA2UL, offset, value);
        return;
    }

    if (value & ~ENGINE_TRNG)
    {
        qemu_log_mask(LOG_UNIMP, "%s: engines 0x%" PRIx64 " not modeled\n", TYPE_TI_K3_SA2UL,
                      value & ~ENGINE_TRNG);
    }

    s->eec = value;
}

/**
 * @brief Reads a TRNG register.
 * @param opaque SA2UL.
 * @param offset Offset into the TRNG window.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t trng_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3Sa2ulState *s = opaque;

    if (offset <= REG_TRNG_OUTPUT_3)
    {
        return s->trng_ready ? s->trng_output[offset / 4] : 0;
    }

    if (offset >= REG_TRNG_CONFIG && offset <= REG_TRNG_ALARMSTOP)
    {
        return s->trng_tuning[(offset - REG_TRNG_CONFIG) / 4];
    }

    switch (offset)
    {
    case REG_TRNG_STATUS:
        return s->trng_ready ? TRNG_STATUS_READY : 0;

    case REG_TRNG_CONTROL:
        return s->trng_control;

    default:
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented TRNG register read (offset 0x%"
                      HWADDR_PRIx ")\n", TYPE_TI_K3_SA2UL, offset);
        return 0;
    }
}

/**
 * @brief Writes a TRNG register.
 * @param opaque SA2UL.
 * @param offset Offset into the TRNG window.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void trng_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3Sa2ulState *s = opaque;

    if (offset >= REG_TRNG_CONFIG && offset <= REG_TRNG_ALARMSTOP)
    {
        s->trng_tuning[(offset - REG_TRNG_CONFIG) / 4] = value;
        return;
    }

    switch (offset)
    {
    case REG_TRNG_STATUS:
        /* INTACK: acknowledging READY consumes the block; the generator delivers the next one. */
        if ((value & TRNG_STATUS_READY) && (s->trng_control & TRNG_CONTROL_ENABLE))
        {
            trng_refill(s);
        }

        break;

    case REG_TRNG_CONTROL:
        s->trng_control = value;

        if (value & TRNG_CONTROL_ENABLE)
        {
            trng_refill(s);
        }
        else
        {
            s->trng_ready = false;
        }

        break;

    default:
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented TRNG register write (offset 0x%"
                      HWADDR_PRIx ", value 0x%" PRIx64 ")\n", TYPE_TI_K3_SA2UL, offset, value);
        break;
    }
}

static const MemoryRegionOps engine_ops = {
    .read = engine_read,
    .write = engine_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps trng_ops = {
    .read = trng_read,
    .write = trng_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/**
 * @brief Creates the two register windows.
 * @param obj SA2UL.
 */
static void ti_k3_sa2ul_init(Object *obj)
{
    TiK3Sa2ulState *s = TI_K3_SA2UL(obj);

    memory_region_init_io(&s->engine_mmio, obj, &engine_ops, s, TYPE_TI_K3_SA2UL,
                          TI_K3_SA2UL_ENGINE_SIZE);
    memory_region_init_io(&s->trng_mmio, obj, &trng_ops, s, TYPE_TI_K3_SA2UL ".trng",
                          TI_K3_SA2UL_TRNG_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->engine_mmio);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->trng_mmio);
}

/**
 * @brief Disables every engine and the generator.
 * @param obj SA2UL.
 * @param type Reset type.
 */
static void ti_k3_sa2ul_reset_hold(Object *obj, ResetType type)
{
    TiK3Sa2ulState *s = TI_K3_SA2UL(obj);

    s->eec = 0;
    s->trng_control = 0;
    s->trng_ready = false;
    memset(s->trng_tuning, 0, sizeof(s->trng_tuning));
    memset(s->trng_output, 0, sizeof(s->trng_output));
}

/**
 * @brief Sets up reset.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_k3_sa2ul_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->user_creatable = false;
    rc->phases.hold = ti_k3_sa2ul_reset_hold;
}

static const TypeInfo ti_k3_sa2ul_types[] = {
    {
        .name = TYPE_TI_K3_SA2UL,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiK3Sa2ulState),
        .instance_init = ti_k3_sa2ul_init,
        .class_init = ti_k3_sa2ul_class_init,
    },
};

DEFINE_TYPES(ti_k3_sa2ul_types)
