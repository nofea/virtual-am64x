/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 control module (CTRL_MMR) model. See ti-k3-ctrl-mmr.h.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "ti-k3-ctrl-mmr.h"

/* Lock-kick registers inside each partition (U-Boot arch/arm/mach-k3/include/mach/hardware.h). */
#define REG_LOCK_KICK0 0x1008
#define REG_LOCK_KICK1 0x100c
#define KICK0_UNLOCK 0x68ef3490
#define KICK1_UNLOCK 0xd172bc5a
#define KICK0_UNLOCKED (1u << 0)

/**
 * @brief Finds a fixed register.
 * @param s CTRL_MMR block.
 * @param offset Offset from the block base.
 * @return The register, or NULL.
 */
static const TiK3CtrlMmrReg *find_reg(TiK3CtrlMmrState *s, hwaddr offset)
{
    for (size_t i = 0; i < s->num_regs; i++)
    {
        if (s->regs[i].offset == offset)
        {
            return &s->regs[i];
        }
    }

    return NULL;
}

/**
 * @brief Tells whether a partition has been unlocked.
 * @param p Partition.
 * @return true once both kick values have been written.
 */
static bool is_unlocked(const TiK3CtrlMmrPartition *p)
{
    return p->kick0 == KICK0_UNLOCK && p->kick1 == KICK1_UNLOCK;
}

/**
 * @brief Reads a register.
 * @param opaque CTRL_MMR block.
 * @param offset Offset from the block base.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t ctrl_mmr_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3CtrlMmrState *s = opaque;
    TiK3CtrlMmrPartition *p = &s->partitions[offset / TI_K3_CTRL_MMR_PARTITION_SIZE];
    hwaddr reg = offset % TI_K3_CTRL_MMR_PARTITION_SIZE;
    const TiK3CtrlMmrReg *fixed = find_reg(s, offset);

    if (fixed != NULL)
    {
        return fixed->value;
    }

    if (reg == REG_LOCK_KICK0)
    {
        return is_unlocked(p) ? KICK0_UNLOCKED : 0;
    }

    if (reg == REG_LOCK_KICK1)
    {
        return 0;
    }

    qemu_log_mask(LOG_UNIMP, "%s: unimplemented register read (offset 0x%" HWADDR_PRIx ")\n",
                  s->name, offset);
    return 0;
}

/**
 * @brief Writes a register: kick values are recorded, fixed registers are read-only.
 * @param opaque CTRL_MMR block.
 * @param offset Offset from the block base.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void ctrl_mmr_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3CtrlMmrState *s = opaque;
    TiK3CtrlMmrPartition *p = &s->partitions[offset / TI_K3_CTRL_MMR_PARTITION_SIZE];
    hwaddr reg = offset % TI_K3_CTRL_MMR_PARTITION_SIZE;

    if (reg == REG_LOCK_KICK0)
    {
        p->kick0 = value;
    }
    else if (reg == REG_LOCK_KICK1)
    {
        p->kick1 = value;
    }
    else if (find_reg(s, offset) != NULL)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write 0x%" PRIx64 " to read-only register 0x%"
                      HWADDR_PRIx "\n", s->name, value, offset);
    }
    else
    {
        qemu_log_mask(LOG_UNIMP, "%s: unimplemented register write (offset 0x%"
                      HWADDR_PRIx ", value 0x%" PRIx64 ")\n", s->name, offset, value);
    }
}

static const MemoryRegionOps ctrl_mmr_ops = {
    .read = ctrl_mmr_read,
    .write = ctrl_mmr_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

void ti_k3_ctrl_mmr_configure(TiK3CtrlMmrState *mmr, const TiK3CtrlMmrReg *regs,
                              size_t num_regs)
{
    mmr->regs = regs;
    mmr->num_regs = num_regs;
}

/**
 * @brief Checks the block size and creates the register window.
 * @param dev CTRL_MMR block.
 * @param errp Error output.
 */
static void ti_k3_ctrl_mmr_realize(DeviceState *dev, Error **errp)
{
    TiK3CtrlMmrState *s = TI_K3_CTRL_MMR(dev);

    if (s->name == NULL || s->size == 0 || s->size % TI_K3_CTRL_MMR_PARTITION_SIZE != 0 ||
        s->size / TI_K3_CTRL_MMR_PARTITION_SIZE > TI_K3_CTRL_MMR_MAX_PARTITIONS)
    {
        error_setg(errp, "%s: 'name' and 'size' (up to %d partitions of 16 KiB) must be set",
                   TYPE_TI_K3_CTRL_MMR, TI_K3_CTRL_MMR_MAX_PARTITIONS);
        return;
    }

    memory_region_init_io(&s->mmio, OBJECT(dev), &ctrl_mmr_ops, s, s->name, s->size);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mmio);
}

/**
 * @brief Locks every partition again.
 * @param obj CTRL_MMR block.
 * @param type Reset type.
 */
static void ti_k3_ctrl_mmr_reset_hold(Object *obj, ResetType type)
{
    TiK3CtrlMmrState *s = TI_K3_CTRL_MMR(obj);

    memset(s->partitions, 0, sizeof(s->partitions));
}

static const Property ti_k3_ctrl_mmr_properties[] = {
    DEFINE_PROP_STRING("name", TiK3CtrlMmrState, name),
    DEFINE_PROP_UINT32("size", TiK3CtrlMmrState, size, 0),
};

/**
 * @brief Sets up realize, reset and properties.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_k3_ctrl_mmr_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = ti_k3_ctrl_mmr_realize;
    dc->user_creatable = false;
    rc->phases.hold = ti_k3_ctrl_mmr_reset_hold;
    device_class_set_props(dc, ti_k3_ctrl_mmr_properties);
}

static const TypeInfo ti_k3_ctrl_mmr_types[] = {
    {
        .name = TYPE_TI_K3_CTRL_MMR,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiK3CtrlMmrState),
        .class_init = ti_k3_ctrl_mmr_class_init,
    },
};

DEFINE_TYPES(ti_k3_ctrl_mmr_types)
