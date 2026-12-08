/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 global timebase counter (GTC): the system counter behind the A53 generic timers.
 *
 * Only the control frame is modeled (Arm generic counter CNTControlBase layout,
 * AM64x TRM "Global Timebase Counter"):
 *  - 0x00 CNTCR: bit 0 EN (count), bit 1 HDBG (halt on debug);
 *  - 0x04 CNTSR: status, reads 0 (the counter never halts for debug here);
 *  - 0x08/0x0c CNTCV low/high: current count;
 *  - 0x20 CNTFID0: frequency of the counter, written by the boot loader for
 *    later software to read (U-Boot drivers/remoteproc/ti_k3_arm64_rproc.c
 *    writes it; TF-A plat/ti/common/ti_bl31_setup.c reads it with CNTCR).
 * Everything resets to 0, as on silicon. The counter runs at the GTC clock
 * rate in virtual time while EN is set.
 *
 * Limit: the A53 generic timers are QEMU's, driven by virtual time; clearing
 * EN stops CNTCV here but not the cores' view of the counter.
 */

#ifndef VAM64X_TI_K3_GTC_H
#define VAM64X_TI_K3_GTC_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_TI_K3_GTC "ti-k3-gtc"
OBJECT_DECLARE_SIMPLE_TYPE(TiK3GtcState, TI_K3_GTC)

/** Size of the modeled control frame. */
#define TI_K3_GTC_MMIO_SIZE 0x1000

/** GTC device state. */
struct TiK3GtcState
{
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    uint32_t clock_hz;      /**< Property: rate of the GTC input clock. */
    uint32_t cntcr;         /**< CNTCR: EN and HDBG. */
    uint32_t cntfid0;       /**< CNTFID0: frequency recorded by software. */
    uint64_t count_base;    /**< Count when counting last started or CNTCV was written. */
    int64_t start_ns;       /**< Virtual time at count_base, while EN is set. */
};

#endif
