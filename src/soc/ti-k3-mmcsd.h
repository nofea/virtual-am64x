/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TI K3 MMCSD subsystem: an SD Host Controller (SDHCI 3.00) plus its subsystem/PHY registers.
 *
 * Two MMIO regions, in sysbus_mmio_map() order:
 *  - 0: the SDHCI host registers (TI_K3_MMCSD_HOST_SIZE bytes);
 *  - 1: the subsystem configuration and PHY registers (CTL_CFG_*, PHY_CTRL1..6,
 *    PHY_STAT1/2), as used by the Linux and U-Boot sdhci_am654 drivers.
 *
 * The host runs each command, and its ADMA2 data transfer, to completion when the
 * guest writes the COMMAND register. Auto-CMD12 and Auto-CMD23 are supported. SDMA,
 * PIO data transfers, UHS modes and the command queueing engine (CQHCI, at 0x200
 * in the host window) aren't modeled, because the reference drivers don't use them
 * with the capabilities this host reports.
 *
 * The PHY is behavioural: the DLL reports ready while it is enabled and the IO
 * calibration reports done while the PHY is powered up (PDB set).
 */

#ifndef VAM64X_TI_K3_MMCSD_H
#define VAM64X_TI_K3_MMCSD_H

#include "hw/core/sysbus.h"
#include "hw/sd/sd.h"
#include "qom/object.h"

#define TYPE_TI_K3_MMCSD "ti-k3-mmcsd"
OBJECT_DECLARE_SIMPLE_TYPE(TiK3MmcsdState, TI_K3_MMCSD)

/** Size of the SDHCI host register region (standard registers only). */
#define TI_K3_MMCSD_HOST_SIZE 0x100

/** Size of the subsystem/PHY register region. */
#define TI_K3_MMCSD_SS_SIZE 0x134

/** MMIO region indices. */
enum TiK3MmcsdRegion
{
    TI_K3_MMCSD_HOST = 0,
    TI_K3_MMCSD_SS = 1,
};

/** MMCSD subsystem state. */
struct TiK3MmcsdState
{
    SysBusDevice parent_obj;

    SDBus sdbus;                                 /**< Bus of the card ("sd-bus"). */
    MemoryRegion host;                           /**< SDHCI host registers. */
    MemoryRegion ss;                             /**< Subsystem/PHY registers. */
    qemu_irq irq;                                /**< Host interrupt. */
    uint8_t regs[TI_K3_MMCSD_HOST_SIZE];         /**< SDHCI registers, little-endian. */
    uint32_t ss_regs[TI_K3_MMCSD_SS_SIZE / 4];   /**< Subsystem/PHY registers. */
    bool bus_8bit;                               /**< Property: host supports an 8-bit bus. */
};

#endif
