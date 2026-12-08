/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief Virtual TI AM64x SoC: cores, memory map and on-chip peripherals.
 *
 * Addresses and interrupt numbers follow the AM64x TRM (SPRUIM2) memory map
 * as reflected by Linux k3-am64-main.dtsi. Every block of the memory map that
 * isn't modeled yet is covered by a logging stub (see ti-am64x-memmap.inc).
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qobject/qlist.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "hw/core/qdev-properties.h"
#include "hw/arm/bsa.h"
#include "hw/intc/arm_gicv3_common.h"
#include "hw/misc/unimp.h"
#include "target/arm/cpu.h"
#include "target/arm/cpu-qom.h"
#include "vam64x/ti-am64x.h"
#include "ti-k3-ctrl-mmr.h"
#include "ti-k3-gtc.h"
#include "ti-k3-mmcsd.h"
#include "ti-k3-sa2ul.h"
#include "ti-k3-sproxy.h"
#include "ti-k3-uart.h"
#include "ti-tifs.h"

/* Memory map (TRM; k3-am64-main.dtsi; GTC from TF-A plat/ti/common/include/ti_platform_defs.h). */
#define GTC_BASE 0x00a90000ULL
#define GICD_BASE 0x01800000ULL
#define GICR_BASE 0x01840000ULL
#define MAIN_UART0_BASE 0x02800000ULL
#define MMCSD0_HOST_BASE 0x0fa10000ULL
#define MMCSD0_SS_BASE 0x0fa18000ULL
#define MMCSD1_HOST_BASE 0x0fa00000ULL
#define MMCSD1_SS_BASE 0x0fa08000ULL
#define SPROXY_TARGET_DATA_BASE 0x4d000000ULL
#define SPROXY_RT_BASE 0x4a600000ULL
#define SPROXY_SCFG_BASE 0x4a400000ULL
#define SEC_MGR_SYS_STATUS_BASE 0x44234100ULL
#define SA2UL_BASE 0x40900000ULL
#define SA2UL_TRNG_BASE 0x40910000ULL

/* The catch-all stub covers the whole 32-bit peripheral space below DDR. */
#define PERIPHERAL_SPACE_SIZE TI_AM64X_DDR_BASE

/* GIC shared peripheral interrupts (k3-am64-main.dtsi). */
#define GIC_NUM_SPIS 256
#define SPI_SPROXY_HOST12_RX 34
#define SPI_MAIN_UART0 178
#define SPI_MMCSD0 133
#define SPI_MMCSD1 134

/* Generic timer frequency: GTC clock used by K3 firmware (TF-A SYS_COUNTER_FREQ_IN_TICKS). */
#define GTC_FREQ_HZ 200000000

/* Stub priorities: named blocks above the catch-all, both below modeled devices (priority 0). */
#define STUB_PRIORITY_NAMED -1000
#define STUB_PRIORITY_CATCH_ALL -2000

/*
 * TI-SCI hosts on the A53 and their secure proxy threads: TF-A (TF-A ti_platform_defs.h,
 * ti_sci_transport.h, K3_SEC_PROXY_LITE), OP-TEE (OP-TEE plat-k3 platform_config.h), and
 * U-Boot/Linux in the non-secure world (k3-am64-main.dtsi).
 */
#define TISCI_HOST_A53_TFA 10
#define SPROXY_THREAD_A53_TFA_RX 8
#define SPROXY_THREAD_A53_TFA_TX 9
#define TISCI_HOST_A53_OPTEE 11
#define SPROXY_THREAD_A53_OPTEE_RX 10
#define SPROXY_THREAD_A53_OPTEE_TX 11
#define TISCI_HOST_A53_NONSECURE 12
#define SPROXY_THREAD_A53_NONSECURE_RX 12
#define SPROXY_THREAD_A53_NONSECURE_TX 13

/* TI-SCI device IDs (AM64x TI-SCI device list). */
#define TISCI_DEV_MAIN_UART0 146
#define TISCI_DEV_MMCSD0 57
#define TISCI_DEV_MMCSD1 58

/* A53 cores as TI-SCI processors and devices; board power device (TF-A lite board_def.h). */
#define TISCI_PROC_A53_0 32
#define TISCI_DEV_A53_0 135
#define TISCI_DEV_BOARD 157

/*
 * SA2UL firewall: OP-TEE claims region 0 (background) and region 3 (TRNG) (OP-TEE plat-k3
 * platform_config.h, RNG_TI_SCI_FW_RGN_ID). Regions 0-3 are modeled; the silicon's region
 * count isn't public (assumed at least 4).
 */
#define TISCI_FWL_SA2UL 35
#define TISCI_FWL_SA2UL_REGIONS 4

/*
 * WKUP CTRL_MMR0 registers read by TF-A and U-Boot (U-Boot arch/arm/mach-k3/include/mach/
 * hardware.h, am64_hardware.h): JTAG_ID of an AM64x SR2.0 (variant 1, part 0xbb38, TI's
 * manufacturer code), JTAG_DEVICE_ID with speed grade K (bits 10:6; other fields 0 - assumed),
 * and MAIN_DEVSTAT, which latches the BOOTMODE pins at power-on.
 */
#define CTRL_MMR0_JTAG_ID 0x14
#define CTRL_MMR0_JTAG_DEVICE_ID 0x18
#define CTRL_MMR0_MAIN_DEVSTAT 0x30
#define JTAG_ID_AM64X_SR2 0x1bb3802f
#define JTAG_DEVICE_ID_SPEED_K (11u << 6)
#define NUM_CTRL_MMR0_REGS 3

/*
 * Clock rates aren't listed by TI-SCI; these are the AM64x TRM defaults assumed by the
 * model (doc/architecture.md, Assumptions): VBUS 250 MHz, XIN 200 MHz.
 */
#define MMCSD_VBUS_HZ 250000000
#define MMCSD_XIN_HZ 200000000

/** One block of the memory map. */
typedef struct TiAm64xBlock
{
    const char *name;
    hwaddr base;
    uint64_t size;
} TiAm64xBlock;

static const TiAm64xBlock memory_map[] = {
#include "ti-am64x-memmap.inc"
};

static const TiTifsHost tifs_hosts[] = {
    {
        .host_id = TISCI_HOST_A53_TFA,
        .tx_thread = SPROXY_THREAD_A53_TFA_TX,
        .rx_thread = SPROXY_THREAD_A53_TFA_RX,
        .secure = true,
    },
    {
        .host_id = TISCI_HOST_A53_OPTEE,
        .tx_thread = SPROXY_THREAD_A53_OPTEE_TX,
        .rx_thread = SPROXY_THREAD_A53_OPTEE_RX,
        .secure = true,
    },
    {
        .host_id = TISCI_HOST_A53_NONSECURE,
        .tx_thread = SPROXY_THREAD_A53_NONSECURE_TX,
        .rx_thread = SPROXY_THREAD_A53_NONSECURE_RX,
    },
};

/*
 * Clock IDs from the TI-SCI AM64x clock list; muxed clocks' parent options follow their ID.
 * Only the default parent of each mux is listed: its rate is the mux's rate. The other
 * parent's rate isn't known, so requests for it are NAKed and logged.
 */
static const TiTifsClock tifs_clocks[] = {
    { .dev_id = TISCI_DEV_MAIN_UART0, .clk_id = 0, .freq_hz = 48000000 },
    { .dev_id = TISCI_DEV_MMCSD0, .clk_id = 0, .freq_hz = MMCSD_VBUS_HZ },
    { .dev_id = TISCI_DEV_MMCSD0, .clk_id = 1, .freq_hz = MMCSD_XIN_HZ, .num_parents = 2 },
    { .dev_id = TISCI_DEV_MMCSD0, .clk_id = 2, .freq_hz = MMCSD_XIN_HZ },
    { .dev_id = TISCI_DEV_MMCSD1, .clk_id = 3, .freq_hz = MMCSD_VBUS_HZ },
    { .dev_id = TISCI_DEV_MMCSD1, .clk_id = 4, .freq_hz = MMCSD_XIN_HZ, .num_parents = 2 },
    { .dev_id = TISCI_DEV_MMCSD1, .clk_id = 5, .freq_hz = MMCSD_XIN_HZ },
};

static const TiTifsFirewall tifs_firewalls[] = {
    { .fwl_id = TISCI_FWL_SA2UL, .num_regions = TISCI_FWL_SA2UL_REGIONS },
};

/** Placement of one control module (CTRL_MMR) block. */
typedef struct CtrlMmrInstance
{
    const char *name;
    hwaddr base;
    uint32_t size;
} CtrlMmrInstance;

/*
 * Control module blocks whose partitions the A53 SPL unlocks (U-Boot arch/arm/mach-k3/am64x/
 * am642_init.c ctrl_mmr_unlock(); bases from am64_hardware.h, sizes from the TRM memory map).
 * CTRL_MMR0 comes first: it carries the fixed registers.
 */
#define NUM_CTRL_MMR 4
#define CTRL_MMR0 0

static const CtrlMmrInstance ctrl_mmr_instances[NUM_CTRL_MMR] = {
    [CTRL_MMR0] = { "ctrl_mmr0", 0x43000000ULL, 0x20000 },
    { "mcu_ctrl_mmr0", 0x04500000ULL, 0x20000 },
    { "padcfg_mmr1", 0x000f0000ULL, 0x8000 },
    { "mcu_padcfg_mmr1", 0x04080000ULL, 0x8000 },
};

/** Placement of one MMCSD instance. */
typedef struct MmcsdInstance
{
    hwaddr host_base;
    hwaddr ss_base;
    int spi;
    bool bus_8bit;
} MmcsdInstance;

/* MMCSD0 is the 8-bit eMMC host, MMCSD1 the 4-bit SD host. */
static const MmcsdInstance mmcsd_instances[TI_AM64X_NUM_MMCSD] = {
    { MMCSD0_HOST_BASE, MMCSD0_SS_BASE, SPI_MMCSD0, true },
    { MMCSD1_HOST_BASE, MMCSD1_SS_BASE, SPI_MMCSD1, false },
};

/** AM64x SoC state. */
struct TiAm64xState
{
    SysBusDevice parent_obj;

    ARMCPU a53[TI_AM64X_NUM_A53];
    GICv3State gic;
    TiK3GtcState gtc;
    TiK3CtrlMmrState ctrl_mmr[NUM_CTRL_MMR];
    TiK3SproxyState sproxy;
    TiTifsState tifs;
    TiK3Sa2ulState sa2ul;
    TiK3UartState main_uart0;
    TiK3MmcsdState mmcsd[TI_AM64X_NUM_MMCSD];
    MemoryRegion oc_sram;

    TiTifsProcessor tifs_processors[TI_AM64X_NUM_A53];  /**< A53 cores, filled at realize. */
    TiK3CtrlMmrReg ctrl_mmr0_regs[NUM_CTRL_MMR0_REGS];  /**< Fixed CTRL_MMR0 values. */

    MemoryRegion *ddr;   /**< Link: DDR provided by the board. */
    uint16_t boot_mode;  /**< Property: BOOTMODE[15:0] pins. */
};

ARMCPU *ti_am64x_boot_cpu(TiAm64xState *soc)
{
    return &soc->a53[0];
}

BusState *ti_am64x_mmc_bus(TiAm64xState *soc, unsigned index)
{
    assert(index < TI_AM64X_NUM_MMCSD);
    return qdev_get_child_bus(DEVICE(&soc->mmcsd[index]), "sd-bus");
}

/**
 * @brief Maps a logging stub over a block.
 * @param name Block name used in log messages.
 * @param base Block base address.
 * @param size Block size in bytes.
 * @param priority Memory region priority.
 */
static void map_stub(const char *name, hwaddr base, uint64_t size, int priority)
{
    DeviceState *dev = qdev_new(TYPE_UNIMPLEMENTED_DEVICE);

    qdev_prop_set_string(dev, "name", name);
    qdev_prop_set_uint64(dev, "size", size);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map_overlap(SYS_BUS_DEVICE(dev), 0, base, priority);
}

/**
 * @brief Maps a logging stub over every block, and a catch-all over the rest of the peripheral space.
 */
static void map_stubs(void)
{
    map_stub("am64x-peripheral-space", 0, PERIPHERAL_SPACE_SIZE, STUB_PRIORITY_CATCH_ALL);

    for (size_t i = 0; i < ARRAY_SIZE(memory_map); i++)
    {
        map_stub(memory_map[i].name, memory_map[i].base, memory_map[i].size, STUB_PRIORITY_NAMED);
    }
}

/**
 * @brief Creates and realizes the A53 cores.
 * @param s SoC.
 * @param errp Error output.
 * @return true on success.
 */
static bool realize_a53_cluster(TiAm64xState *s, Error **errp)
{
    for (int i = 0; i < TI_AM64X_NUM_A53; i++)
    {
        Object *cpu = OBJECT(&s->a53[i]);

        object_property_set_int(cpu, "cntfrq", GTC_FREQ_HZ, &error_abort);
        object_property_set_bool(cpu, "has_el2", true, &error_abort);
        object_property_set_bool(cpu, "has_el3", true, &error_abort);

        /* Secondary cores stay off until started through PSCI or TI-SCI. */
        object_property_set_bool(cpu, "start-powered-off", i > 0, &error_abort);

        if (!qdev_realize(DEVICE(cpu), NULL, errp))
        {
            return false;
        }
    }

    return true;
}

/**
 * @brief Connects one core's timer, maintenance and PMU outputs and interrupt inputs to the GIC.
 * @param s SoC.
 * @param core Core index.
 */
static void wire_core_to_gic(TiAm64xState *s, int core)
{
    static const int timer_ppis[] = {
        [GTIMER_PHYS] = ARCH_TIMER_NS_EL1_IRQ,
        [GTIMER_VIRT] = ARCH_TIMER_VIRT_IRQ,
        [GTIMER_HYP] = ARCH_TIMER_NS_EL2_IRQ,
        [GTIMER_SEC] = ARCH_TIMER_S_EL1_IRQ,
    };
    DeviceState *gic = DEVICE(&s->gic);
    DeviceState *cpu = DEVICE(&s->a53[core]);
    SysBusDevice *gic_sbd = SYS_BUS_DEVICE(&s->gic);
    int ppi_base = GIC_NUM_SPIS + core * GIC_INTERNAL;

    for (int timer = 0; timer < ARRAY_SIZE(timer_ppis); timer++)
    {
        qdev_connect_gpio_out(cpu, timer, qdev_get_gpio_in(gic, ppi_base + timer_ppis[timer]));
    }

    qdev_connect_gpio_out_named(cpu, "gicv3-maintenance-interrupt", 0,
                                qdev_get_gpio_in(gic, ppi_base + ARCH_GIC_MAINT_IRQ));
    qdev_connect_gpio_out_named(cpu, "pmu-interrupt", 0,
                                qdev_get_gpio_in(gic, ppi_base + VIRTUAL_PMU_IRQ));

    sysbus_connect_irq(gic_sbd, core, qdev_get_gpio_in(cpu, ARM_CPU_IRQ));
    sysbus_connect_irq(gic_sbd, core + TI_AM64X_NUM_A53, qdev_get_gpio_in(cpu, ARM_CPU_FIQ));
    sysbus_connect_irq(gic_sbd, core + 2 * TI_AM64X_NUM_A53, qdev_get_gpio_in(cpu, ARM_CPU_VIRQ));
    sysbus_connect_irq(gic_sbd, core + 3 * TI_AM64X_NUM_A53, qdev_get_gpio_in(cpu, ARM_CPU_VFIQ));
}

/**
 * @brief Realizes the GICv3 and connects it to the A53 cores.
 * @param s SoC.
 * @param errp Error output.
 * @return true on success.
 */
static bool realize_gic(TiAm64xState *s, Error **errp)
{
    DeviceState *gic = DEVICE(&s->gic);
    QList *redist_region_count = qlist_new();

    qlist_append_int(redist_region_count, TI_AM64X_NUM_A53);
    qdev_prop_set_uint32(gic, "num-cpu", TI_AM64X_NUM_A53);
    qdev_prop_set_uint32(gic, "num-irq", GIC_NUM_SPIS + GIC_INTERNAL);
    qdev_prop_set_array(gic, "redist-region-count", redist_region_count);

    /* GIC-500 with security: TF-A and OP-TEE use secure interrupt groups. */
    qdev_prop_set_bit(gic, "has-security-extensions", true);
    object_property_set_link(OBJECT(gic), "sysmem", OBJECT(get_system_memory()), &error_abort);

    if (!sysbus_realize(SYS_BUS_DEVICE(gic), errp))
    {
        return false;
    }

    sysbus_mmio_map(SYS_BUS_DEVICE(gic), 0, GICD_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(gic), 1, GICR_BASE);

    for (int core = 0; core < TI_AM64X_NUM_A53; core++)
    {
        wire_core_to_gic(s, core);
    }

    return true;
}

/**
 * @brief Returns the GIC input of a shared peripheral interrupt.
 * @param s SoC.
 * @param spi SPI number as written in the devicetree.
 * @return GIC input line.
 */
static qemu_irq gic_spi(TiAm64xState *s, int spi)
{
    return qdev_get_gpio_in(DEVICE(&s->gic), spi);
}

/**
 * @brief Realizes the secure proxy and the TIFS model behind it.
 * @param s SoC.
 * @param errp Error output.
 * @return true on success.
 */
static bool realize_system_firmware(TiAm64xState *s, Error **errp)
{
    SysBusDevice *sproxy = SYS_BUS_DEVICE(&s->sproxy);

    if (!sysbus_realize(sproxy, errp))
    {
        return false;
    }

    sysbus_mmio_map(sproxy, TI_K3_SPROXY_TARGET_DATA, SPROXY_TARGET_DATA_BASE);
    sysbus_mmio_map(sproxy, TI_K3_SPROXY_RT, SPROXY_RT_BASE);
    sysbus_mmio_map(sproxy, TI_K3_SPROXY_SCFG, SPROXY_SCFG_BASE);
    sysbus_connect_irq(sproxy, SPROXY_THREAD_A53_NONSECURE_RX, gic_spi(s, SPI_SPROXY_HOST12_RX));

    for (int i = 0; i < TI_AM64X_NUM_A53; i++)
    {
        s->tifs_processors[i] = (TiTifsProcessor) {
            .proc_id = TISCI_PROC_A53_0 + i,
            .dev_id = TISCI_DEV_A53_0 + i,
            .mpidr = s->a53[i].mp_affinity,
        };
    }

    TiTifsConfig config = {
        .hosts = tifs_hosts,
        .num_hosts = ARRAY_SIZE(tifs_hosts),
        .clocks = tifs_clocks,
        .num_clocks = ARRAY_SIZE(tifs_clocks),
        .processors = s->tifs_processors,
        .num_processors = TI_AM64X_NUM_A53,
        .firewalls = tifs_firewalls,
        .num_firewalls = ARRAY_SIZE(tifs_firewalls),
        .power_off_dev_id = TISCI_DEV_BOARD,
    };

    ti_tifs_configure(&s->tifs, &config);
    object_property_set_link(OBJECT(&s->tifs), "sproxy", OBJECT(&s->sproxy), &error_abort);

    if (!sysbus_realize(SYS_BUS_DEVICE(&s->tifs), errp))
    {
        return false;
    }

    sysbus_mmio_map(SYS_BUS_DEVICE(&s->tifs), 0, SEC_MGR_SYS_STATUS_BASE);
    return true;
}

/**
 * @brief Realizes the GTC and the control modules (lock kicks; JTAG ID and boot-mode status).
 * @param s SoC.
 * @param errp Error output.
 * @return true on success.
 */
static bool realize_system_control(TiAm64xState *s, Error **errp)
{
    SysBusDevice *gtc = SYS_BUS_DEVICE(&s->gtc);

    qdev_prop_set_uint32(DEVICE(gtc), "clock-hz", GTC_FREQ_HZ);

    if (!sysbus_realize(gtc, errp))
    {
        return false;
    }

    sysbus_mmio_map(gtc, 0, GTC_BASE);

    s->ctrl_mmr0_regs[0] = (TiK3CtrlMmrReg) { CTRL_MMR0_JTAG_ID, JTAG_ID_AM64X_SR2 };
    s->ctrl_mmr0_regs[1] = (TiK3CtrlMmrReg) { CTRL_MMR0_JTAG_DEVICE_ID, JTAG_DEVICE_ID_SPEED_K };
    s->ctrl_mmr0_regs[2] = (TiK3CtrlMmrReg) { CTRL_MMR0_MAIN_DEVSTAT, s->boot_mode };
    ti_k3_ctrl_mmr_configure(&s->ctrl_mmr[CTRL_MMR0], s->ctrl_mmr0_regs, NUM_CTRL_MMR0_REGS);

    for (int i = 0; i < NUM_CTRL_MMR; i++)
    {
        const CtrlMmrInstance *instance = &ctrl_mmr_instances[i];
        SysBusDevice *mmr = SYS_BUS_DEVICE(&s->ctrl_mmr[i]);

        qdev_prop_set_string(DEVICE(mmr), "name", instance->name);
        qdev_prop_set_uint32(DEVICE(mmr), "size", instance->size);

        if (!sysbus_realize(mmr, errp))
        {
            return false;
        }

        sysbus_mmio_map(mmr, 0, instance->base);
    }

    return true;
}

/**
 * @brief Realizes the peripheral models.
 * @param s SoC.
 * @param errp Error output.
 * @return true on success.
 */
static bool realize_peripherals(TiAm64xState *s, Error **errp)
{
    SysBusDevice *uart0 = SYS_BUS_DEVICE(&s->main_uart0);

    if (!sysbus_realize(uart0, errp))
    {
        return false;
    }

    sysbus_mmio_map(uart0, 0, MAIN_UART0_BASE);
    sysbus_connect_irq(uart0, 0, gic_spi(s, SPI_MAIN_UART0));

    if (!sysbus_realize(SYS_BUS_DEVICE(&s->sa2ul), errp))
    {
        return false;
    }

    sysbus_mmio_map(SYS_BUS_DEVICE(&s->sa2ul), TI_K3_SA2UL_ENGINE, SA2UL_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->sa2ul), TI_K3_SA2UL_TRNG, SA2UL_TRNG_BASE);

    for (int i = 0; i < TI_AM64X_NUM_MMCSD; i++)
    {
        const MmcsdInstance *instance = &mmcsd_instances[i];
        SysBusDevice *mmcsd = SYS_BUS_DEVICE(&s->mmcsd[i]);

        qdev_prop_set_bit(DEVICE(mmcsd), "bus-8bit", instance->bus_8bit);

        if (!sysbus_realize(mmcsd, errp))
        {
            return false;
        }

        sysbus_mmio_map(mmcsd, TI_K3_MMCSD_HOST, instance->host_base);
        sysbus_mmio_map(mmcsd, TI_K3_MMCSD_SS, instance->ss_base);
        sysbus_connect_irq(mmcsd, 0, gic_spi(s, instance->spi));
    }

    return true;
}

/**
 * @brief Maps on-chip SRAM and the board's DDR.
 * @param s SoC.
 * @param errp Error output.
 * @return true on success.
 */
static bool realize_memories(TiAm64xState *s, Error **errp)
{
    if (s->ddr == NULL)
    {
        error_setg(errp, "%s: 'ddr' link not set", TYPE_TI_AM64X);
        return false;
    }

    if (memory_region_size(s->ddr) > TI_AM64X_DDR_LOW_MAX)
    {
        error_setg(errp, "%s: DDR larger than %" PRIu64 " MiB isn't supported", TYPE_TI_AM64X,
                   (uint64_t)(TI_AM64X_DDR_LOW_MAX / MiB));
        return false;
    }

    if (!memory_region_init_ram(&s->oc_sram, OBJECT(s), "am64x.oc_sram", TI_AM64X_MSRAM_SIZE, errp))
    {
        return false;
    }

    memory_region_add_subregion(get_system_memory(), TI_AM64X_MSRAM_BASE, &s->oc_sram);
    memory_region_add_subregion(get_system_memory(), TI_AM64X_DDR_BASE, s->ddr);
    return true;
}

/**
 * @brief Realizes the whole SoC.
 * @param dev SoC device.
 * @param errp Error output.
 */
static void ti_am64x_realize(DeviceState *dev, Error **errp)
{
    TiAm64xState *s = TI_AM64X(dev);

    if (!realize_memories(s, errp) || !realize_a53_cluster(s, errp) || !realize_gic(s, errp) ||
        !realize_system_control(s, errp) || !realize_system_firmware(s, errp) ||
        !realize_peripherals(s, errp))
    {
        return;
    }

    map_stubs();
}

/**
 * @brief Creates the child devices and exposes the connection points.
 * @param obj SoC object.
 */
static void ti_am64x_init(Object *obj)
{
    TiAm64xState *s = TI_AM64X(obj);

    for (int i = 0; i < TI_AM64X_NUM_A53; i++)
    {
        g_autofree char *name = g_strdup_printf("a53[%d]", i);

        object_initialize_child(obj, name, &s->a53[i], ARM_CPU_TYPE_NAME("cortex-a53"));
    }

    object_initialize_child(obj, "gic", &s->gic, gicv3_class_name());
    object_initialize_child(obj, "gtc", &s->gtc, TYPE_TI_K3_GTC);

    for (int i = 0; i < NUM_CTRL_MMR; i++)
    {
        object_initialize_child(obj, ctrl_mmr_instances[i].name, &s->ctrl_mmr[i],
                                TYPE_TI_K3_CTRL_MMR);
    }

    object_initialize_child(obj, "secure-proxy", &s->sproxy, TYPE_TI_K3_SPROXY);
    object_initialize_child(obj, "tifs", &s->tifs, TYPE_TI_TIFS);
    object_initialize_child(obj, "sa2ul", &s->sa2ul, TYPE_TI_K3_SA2UL);
    object_initialize_child(obj, "main-uart0", &s->main_uart0, TYPE_TI_K3_UART);

    for (int i = 0; i < TI_AM64X_NUM_MMCSD; i++)
    {
        g_autofree char *name = g_strdup_printf("mmcsd%d", i);

        object_initialize_child(obj, name, &s->mmcsd[i], TYPE_TI_K3_MMCSD);
    }

    object_property_add_alias(obj, "main-uart0-chardev", OBJECT(&s->main_uart0), "chardev");
    object_property_add_alias(obj, "device-type", OBJECT(&s->tifs), "device-type");
}

static const Property ti_am64x_properties[] = {
    DEFINE_PROP_LINK("ddr", TiAm64xState, ddr, TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_UINT16("boot-mode", TiAm64xState, boot_mode, 0),
};

/**
 * @brief Sets up realize and properties.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_am64x_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = ti_am64x_realize;
    dc->user_creatable = false;
    device_class_set_props(dc, ti_am64x_properties);
}

static const TypeInfo ti_am64x_types[] = {
    {
        .name = TYPE_TI_AM64X,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiAm64xState),
        .instance_init = ti_am64x_init,
        .class_init = ti_am64x_class_init,
    },
};

DEFINE_TYPES(ti_am64x_types)
