/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 global timebase counter (GTC) model. See ti-k3-gtc.h for the register layout.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "ti-k3-gtc.h"

#define REG_CNTCR 0x00
#define REG_CNTSR 0x04
#define REG_CNTCV_LO 0x08
#define REG_CNTCV_HI 0x0c
#define REG_CNTFID0 0x20

#define CNTCR_EN (1u << 0)
#define CNTCR_HDBG (1u << 1)
#define CNTCR_WRITABLE (CNTCR_EN | CNTCR_HDBG)

/**
 * @brief Returns the current count.
 * @param s GTC.
 * @return Counter value.
 */
static uint64_t current_count(TiK3GtcState *s)
{
    if ((s->cntcr & CNTCR_EN) == 0)
    {
        return s->count_base;
    }

    int64_t elapsed_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->start_ns;

    return s->count_base + muldiv64(elapsed_ns, s->clock_hz, NANOSECONDS_PER_SECOND);
}

/**
 * @brief Restarts counting from a value at the current virtual time.
 * @param s GTC.
 * @param count New counter value.
 */
static void set_count(TiK3GtcState *s, uint64_t count)
{
    s->count_base = count;
    s->start_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/**
 * @brief Writes CNTCR; starting or stopping the counter keeps its value.
 * @param s GTC.
 * @param value Value written.
 */
static void write_cntcr(TiK3GtcState *s, uint32_t value)
{
    uint64_t count = current_count(s);

    if (value & ~CNTCR_WRITABLE)
    {
        qemu_log_mask(LOG_UNIMP, "%s: CNTCR bits 0x%x not modeled\n", TYPE_TI_K3_GTC,
                      value & ~CNTCR_WRITABLE);
    }

    s->cntcr = value & CNTCR_WRITABLE;
    set_count(s, count);
}

/**
 * @brief Reads a GTC register.
 * @param opaque GTC.
 * @param offset Register offset.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t gtc_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3GtcState *s = opaque;

    switch (offset)
    {
    case REG_CNTCR:
        return s->cntcr;

    case REG_CNTSR:
        return 0;

    case REG_CNTCV_LO:
        return (uint32_t)current_count(s);

    case REG_CNTCV_HI:
        return current_count(s) >> 32;

    case REG_CNTFID0:
        return s->cntfid0;

    default:
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented register read (offset 0x%" HWADDR_PRIx ")\n",
                      TYPE_TI_K3_GTC, offset);
        return 0;
    }
}

/**
 * @brief Writes a GTC register.
 * @param opaque GTC.
 * @param offset Register offset.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void gtc_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3GtcState *s = opaque;
    uint64_t count;

    switch (offset)
    {
    case REG_CNTCR:
        write_cntcr(s, value);
        break;

    case REG_CNTCV_LO:
        count = current_count(s);
        set_count(s, (count & ~0xffffffffull) | (uint32_t)value);
        break;

    case REG_CNTCV_HI:
        count = current_count(s);
        set_count(s, (count & 0xffffffffull) | (value << 32));
        break;

    case REG_CNTFID0:
        s->cntfid0 = value;
        break;

    case REG_CNTSR:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write to read-only CNTSR\n", TYPE_TI_K3_GTC);
        break;

    default:
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented register write (offset 0x%"
                      HWADDR_PRIx ", value 0x%" PRIx64 ")\n", TYPE_TI_K3_GTC, offset, value);
        break;
    }
}

static const MemoryRegionOps gtc_ops = {
    .read = gtc_read,
    .write = gtc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/**
 * @brief Checks the clock rate and creates the register window.
 * @param dev GTC.
 * @param errp Error output.
 */
static void ti_k3_gtc_realize(DeviceState *dev, Error **errp)
{
    TiK3GtcState *s = TI_K3_GTC(dev);

    if (s->clock_hz == 0)
    {
        error_setg(errp, "%s: 'clock-hz' not set", TYPE_TI_K3_GTC);
        return;
    }

    memory_region_init_io(&s->mmio, OBJECT(dev), &gtc_ops, s, TYPE_TI_K3_GTC,
                          TI_K3_GTC_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mmio);
}

/**
 * @brief Stops the counter and clears every register.
 * @param obj GTC.
 * @param type Reset type.
 */
static void ti_k3_gtc_reset_hold(Object *obj, ResetType type)
{
    TiK3GtcState *s = TI_K3_GTC(obj);

    s->cntcr = 0;
    s->cntfid0 = 0;
    set_count(s, 0);
}

static const Property ti_k3_gtc_properties[] = {
    DEFINE_PROP_UINT32("clock-hz", TiK3GtcState, clock_hz, 0),
};

/**
 * @brief Sets up realize, reset and properties.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_k3_gtc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = ti_k3_gtc_realize;
    dc->user_creatable = false;
    rc->phases.hold = ti_k3_gtc_reset_hold;
    device_class_set_props(dc, ti_k3_gtc_properties);
}

static const TypeInfo ti_k3_gtc_types[] = {
    {
        .name = TYPE_TI_K3_GTC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiK3GtcState),
        .class_init = ti_k3_gtc_class_init,
    },
};

DEFINE_TYPES(ti_k3_gtc_types)
