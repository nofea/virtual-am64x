/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 control module (CTRL_MMR): lock-kick registers plus fixed read-only registers.
 *
 * A CTRL_MMR block is split into 16 KiB partitions. Each partition is locked
 * until software writes the two kick values to LOCK_KICK0/1 at +0x1008/+0x100c
 * (U-Boot arch/arm/mach-k3/common.c mmr_unlock(); AM64x TRM "Control Module").
 * Reading LOCK_KICK0 returns bit 0 set once the partition is unlocked.
 *
 * The other registers of a block are SoC facts (JTAG ID, DEVSTAT, ...): the
 * SoC lists the ones software reads as fixed read-only values. Every other
 * access is logged as unmodeled.
 */

#ifndef VAM64X_TI_K3_CTRL_MMR_H
#define VAM64X_TI_K3_CTRL_MMR_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_TI_K3_CTRL_MMR "ti-k3-ctrl-mmr"
OBJECT_DECLARE_SIMPLE_TYPE(TiK3CtrlMmrState, TI_K3_CTRL_MMR)

/** Size of one lockable partition. */
#define TI_K3_CTRL_MMR_PARTITION_SIZE 0x4000

/** Most partitions a block can have (AM64x CTRL_MMR0: 8 × 16 KiB). */
#define TI_K3_CTRL_MMR_MAX_PARTITIONS 8

/** A read-only register with a fixed value. */
typedef struct TiK3CtrlMmrReg
{
    hwaddr offset;     /**< Offset from the block base. */
    uint32_t value;    /**< Value software reads. */
} TiK3CtrlMmrReg;

/** Lock state of one partition. */
typedef struct TiK3CtrlMmrPartition
{
    uint32_t kick0;    /**< Last value written to LOCK_KICK0. */
    uint32_t kick1;    /**< Last value written to LOCK_KICK1. */
} TiK3CtrlMmrPartition;

/** CTRL_MMR device state. */
struct TiK3CtrlMmrState
{
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    char *name;                         /**< Property: block name for logs. */
    uint32_t size;                      /**< Property: block size, whole partitions. */
    const TiK3CtrlMmrReg *regs;         /**< Fixed registers; owned by the SoC. */
    size_t num_regs;
    TiK3CtrlMmrPartition partitions[TI_K3_CTRL_MMR_MAX_PARTITIONS];
};

/**
 * @brief Sets the fixed read-only registers of the block. Call before realize.
 * @param mmr CTRL_MMR block.
 * @param regs Register table; must outlive the device.
 * @param num_regs Number of entries in @p regs.
 */
void ti_k3_ctrl_mmr_configure(TiK3CtrlMmrState *mmr, const TiK3CtrlMmrReg *regs,
                              size_t num_regs);

#endif
