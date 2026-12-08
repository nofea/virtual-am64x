/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief Public connection-point interface of the virtual TI AM64x SoC.
 *
 * This header is the only part of the SoC that boards may use. Boards create
 * a TYPE_TI_AM64X device, set the properties listed below, realize it and
 * attach their parts to the exposed connection points.
 *
 * Properties (set before realize):
 *  - "ddr" (link to MemoryRegion, required): DDR backing memory, mapped at
 *    TI_AM64X_DDR_BASE. Its size is the board's DDR size.
 *  - "main-uart0-chardev" (chardev): host backend of MAIN UART0.
 *  - "device-type" (string): "hs-fs" (default) or "gp", as reported to software.
 *  - "boot-mode" (uint16): level of the BOOTMODE[15:0] pins at power-on, as
 *    latched in CTRLMMR_MAIN_DEVSTAT (AM64x TRM "Boot Mode Pins"); default 0.
 *
 * Buses (after realize):
 *  - ti_am64x_mmc_bus(): SD bus of MMCSD0 (8-bit, eMMC) and MMCSD1 (4-bit, SD).
 *
 * Interface changes follow semantic versioning in TI_AM64X_IFACE_VERSION.
 */

#ifndef VAM64X_TI_AM64X_H
#define VAM64X_TI_AM64X_H

#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "qemu/units.h"
#include "target/arm/cpu-qom.h"

/** Version of this connection-point interface (semantic versioning). */
#define TI_AM64X_IFACE_VERSION "0.3.0"

/** QOM type name of the SoC device. */
#define TYPE_TI_AM64X "ti-am64x"

/** Number of Cortex-A53 cores on an AM6442. */
#define TI_AM64X_NUM_A53 2

/** Number of MMCSD hosts: MMCSD0 (eMMC, 8-bit) and MMCSD1 (SD, 4-bit). */
#define TI_AM64X_NUM_MMCSD 2

/** On-chip SRAM (MSRAM), where the boot chain runs before DDR (TRM memory map). */
#define TI_AM64X_MSRAM_BASE 0x70000000ULL

/** Size of MSRAM on an AM6442. */
#define TI_AM64X_MSRAM_SIZE (2 * MiB)

/** Start of the low DDR window (TRM memory map, DDR0 region). */
#define TI_AM64X_DDR_BASE 0x80000000ULL

/** Largest DDR size reachable through the low 32-bit DDR window. */
#define TI_AM64X_DDR_LOW_MAX (2 * GiB)

/** Opaque SoC state; boards must not access its members. */
typedef struct TiAm64xState TiAm64xState;

DECLARE_INSTANCE_CHECKER(TiAm64xState, TI_AM64X, TYPE_TI_AM64X)

/**
 * @brief Returns the A53 core that starts executing after reset.
 * @param soc Realized SoC.
 * @return The boot A53 core (A53 cluster core 0).
 */
ARMCPU *ti_am64x_boot_cpu(TiAm64xState *soc);

/**
 * @brief Returns the SD bus of an MMCSD host, where boards attach an SD card or eMMC device.
 * @param soc Realized SoC.
 * @param index MMCSD instance, below TI_AM64X_NUM_MMCSD.
 * @return The host's SD bus.
 */
BusState *ti_am64x_mmc_bus(TiAm64xState *soc, unsigned index);

#endif
