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
 * Message groups live in separate files: ti-tifs.c (transport, system,
 * device and clock messages), ti-tifs-proc.c (processor control) and
 * ti-tifs-security.c (firewalls and keys).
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
    /**
     * Secure host: its messages, both ways, start with the 4-byte secure header
     * (u16 checksum, u16 reserved; TF-A and OP-TEE ti_sci_protocol.h). Neither
     * side checks the checksum; the model sends 0.
     */
    bool secure;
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

/** A processor the firmware controls through the TI-SCI processor messages. */
typedef struct TiTifsProcessor
{
    uint8_t proc_id;     /**< TI-SCI processor ID. */
    uint32_t dev_id;     /**< TI-SCI device ID whose power state starts and stops the core. */
    uint64_t mpidr;      /**< Affinity of the core (QEMU arm_set_cpu_on/off ID). */
} TiTifsProcessor;

/** A firewall whose regions software may claim and program through TI-SCI. */
typedef struct TiTifsFirewall
{
    uint16_t fwl_id;       /**< TI-SCI firewall ID. */
    uint16_t num_regions;  /**< Regions 0 .. num_regions - 1. */
} TiTifsFirewall;

/** SoC facts the generic K3 firmware model is configured with. All tables must outlive it. */
typedef struct TiTifsConfig
{
    const TiTifsHost *hosts;              /**< Hosts the firmware serves. */
    size_t num_hosts;
    const TiTifsClock *clocks;            /**< Clock state after reset. */
    size_t num_clocks;
    const TiTifsProcessor *processors;    /**< Processors under TI-SCI control. */
    size_t num_processors;
    const TiTifsFirewall *firewalls;      /**< Firewalls software may program. */
    size_t num_firewalls;
    uint32_t power_off_dev_id;            /**< Device whose release powers the system off. */
} TiTifsConfig;

/** Run-time state of one processor. */
typedef struct TiTifsProcessorState
{
    int owner;              /**< Host that requested the processor, or -1. */
    uint64_t boot_vector;   /**< Address the core starts at when powered on. */
    uint32_t config_flags;  /**< PROC_BOOT_CFG_FLAG_*. */
    uint32_t control_flags; /**< PROC_BOOT_CTRL_FLAG_*. */
    bool power_down_pending; /**< Device switched off; the core stops when it halts in WFI. */
} TiTifsProcessorState;

/** Number of privilege-ID permission slots of a firewall region (TI-SCI FWL messages). */
#define TI_TIFS_FWL_PERMISSION_SLOTS 3

/** Run-time state of one firewall region. Recorded only: the bus doesn't enforce it. */
typedef struct TiTifsFirewallRegion
{
    int owner;                                           /**< Owning host, or -1 (firmware). */
    uint32_t control;
    uint32_t num_permissions;
    uint32_t permissions[TI_TIFS_FWL_PERMISSION_SLOTS];
    uint64_t start_address;
    uint64_t end_address;
} TiTifsFirewallRegion;

/** TIFS model state. */
struct TiTifsState
{
    SysBusDevice parent_obj;

    TiK3SproxyState *sproxy;          /**< Link: transport to the hosts. */
    TiTifsConfig config;              /**< SoC tables. */
    TiTifsClock *clocks;              /**< Current clock state, owned by the model. */
    TiTifsProcessorState *processors; /**< One per config.processors entry. */
    QEMUTimer *power_down_timer;      /**< Polls cores waiting to power down. */
    TiTifsFirewallRegion **firewall_regions;  /**< Per firewall, its regions. */
    uint8_t device_state[TI_TIFS_NUM_DEVICES];  /**< MSG_DEVICE_SW_STATE_* per device. */
    char *device_type;                /**< Property: "hs-fs" or "gp". */
    uint32_t sys_status;              /**< SYS_STATUS value for device_type. */
    MemoryRegion sys_status_mmio;     /**< SYS_STATUS register. */
};

/**
 * @brief Sets the SoC-specific tables. Call before realize.
 * @param tifs TIFS model.
 * @param config SoC facts; copied, but the tables it points to must outlive the model.
 */
void ti_tifs_configure(TiTifsState *tifs, const TiTifsConfig *config);

#endif
