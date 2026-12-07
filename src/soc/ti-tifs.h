/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief Behaviour model of TI Foundational Security firmware (TIFS).
 *
 * TI's TIFS binary can't be executed, so this model answers TI-SCI requests
 * the way TIFS does, as documented in the public TI-SCI protocol pages and as
 * used by the Linux, U-Boot and TF-A TI-SCI clients. Unsupported requests are
 * NAKed and logged with LOG_UNIMP.
 *
 * MMIO region 0 is the security manager's read-only SYS_STATUS register, which
 * reports the "device-type" property ("hs-fs" or "gp") to software.
 */

#ifndef VAM64X_TI_TIFS_H
#define VAM64X_TI_TIFS_H

#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "ti-k3-sproxy.h"

#define TYPE_TI_TIFS "ti-tifs"
OBJECT_DECLARE_SIMPLE_TYPE(TiTifsState, TI_TIFS)

/** Size of the SYS_STATUS register region. */
#define TI_TIFS_SYS_STATUS_SIZE 4

/** Number of TI-SCI device IDs tracked; AM64x IDs are below this. */
#define TI_TIFS_NUM_DEVICES 512

/** Pairing of the threads one TI-SCI host uses. */
typedef struct TiTifsHost
{
    uint8_t host_id;     /**< TI-SCI host ID carried in message headers. */
    uint8_t tx_thread;   /**< Thread the host sends requests on. */
    uint8_t rx_thread;   /**< Thread the host receives responses on. */
} TiTifsHost;

/** One clock whose rate the model knows. */
typedef struct TiTifsClock
{
    uint32_t dev_id;     /**< TI-SCI device ID. */
    uint32_t clk_id;     /**< Clock index within the device. */
    uint64_t freq_hz;    /**< Current rate. */
    uint8_t state;       /**< Requested state (MSG_CLOCK_SW_STATE_*). */
    /**
     * Number of selectable parents of a muxed clock, 0 if not muxed. As in the
     * TI-SCI clock lists, the parent options are the next clock IDs
     * (clk_id + 1 .. clk_id + num_parents).
     */
    uint8_t num_parents;
    uint32_t parent;     /**< Selected parent clock ID; defaults to the first option. */
} TiTifsClock;

/** TIFS model state. */
struct TiTifsState
{
    SysBusDevice parent_obj;

    TiK3SproxyState *sproxy;          /**< Link: transport to the hosts. */
    const TiTifsHost *hosts;          /**< Hosts the firmware serves. */
    size_t num_hosts;
    const TiTifsClock *clock_defaults;  /**< Clock state after reset. */
    TiTifsClock *clocks;              /**< Current clock state, owned by the model. */
    size_t num_clocks;
    uint8_t device_state[TI_TIFS_NUM_DEVICES];  /**< MSG_DEVICE_SW_STATE_* per device. */
    char *device_type;                /**< Property: "hs-fs" or "gp". */
    uint32_t sys_status;              /**< SYS_STATUS value for device_type. */
    MemoryRegion sys_status_mmio;     /**< SYS_STATUS register. */
};

/**
 * @brief Sets the SoC-specific host and clock tables. Call before realize.
 * @param tifs TIFS model.
 * @param hosts Host table; must outlive the model.
 * @param num_hosts Number of hosts.
 * @param clocks Clock state after reset; must outlive the model.
 * @param num_clocks Number of clocks.
 */
void ti_tifs_configure(TiTifsState *tifs, const TiTifsHost *hosts, size_t num_hosts,
                       const TiTifsClock *clocks, size_t num_clocks);

#endif
