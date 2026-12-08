/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief am64x-bare: the smallest board around the AM64x SoC, used to test the SoC.
 *
 * It provides DDR, a console on MAIN UART0, an eMMC on MMCSD0
 * (-drive if=sd,index=0) and an SD card slot on MMCSD1 (-drive if=sd,index=1),
 * and nothing else. It uses only the SoC's public connection-point interface
 * (vam64x/ti-am64x.h).
 *
 * Three ways to start software, until the R5 boot chain runs on the model (M4):
 *  - -M am64x-bare,tispl=tispl.bin: start where the R5 SPL hands over to the
 *    A53 cluster: TF-A, OP-TEE and the A53 SPL are loaded from tispl.bin
 *    (am64x-bare-fit.c), the GTC is programmed and A53 core0 enters TF-A in
 *    EL3. TF-A provides PSCI through TI-SCI; the A53 SPL loads u-boot.img
 *    from the device selected by boot-mode;
 *  - -M am64x-bare,bl33=u-boot.bin: start U-Boot proper the way TF-A hands
 *    over to its non-secure payload (BL33): the raw image is loaded at
 *    bl33-addr (default: the K3 A53 U-Boot text base) and the boot A53
 *    enters it in non-secure EL2;
 *  - -kernel Image: direct Linux boot, as QEMU does for any Arm board.
 * The last two skip TF-A, so QEMU's built-in PSCI over SMC stands in for it.
 *
 * boot-mode sets the SoC's BOOTMODE pins (default: SD card, MMCSD1).
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/arm/boot.h"
#include "hw/arm/linux-boot-if.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/sd/sd.h"
#include "system/address-spaces.h"
#include "system/blockdev.h"
#include "system/block-backend.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"
#include "target/arm/cpu.h"
#include "vam64x/ti-am64x.h"
#include "am64x-bare-fit.h"

#define TYPE_AM64X_BARE_MACHINE MACHINE_TYPE_NAME("am64x-bare")
OBJECT_DECLARE_SIMPLE_TYPE(Am64xBareState, AM64X_BARE_MACHINE)

/* eMMC boot partition size (boot0 and boot1 each); the image holds boot0, boot1, then user data. */
#define EMMC_BOOT_PARTITION_SIZE (4 * MiB)

/* SD index of each storage device on -drive if=sd,index=N. */
#define SD_INDEX_EMMC 0
#define SD_INDEX_SD_CARD 1

/* CONFIG_TEXT_BASE of U-Boot proper on K3 A53 cores (U-Boot configs/am64x_evm_a53_defconfig). */
#define BL33_DEFAULT_ADDR 0x80800000ULL

/*
 * BOOTMODE pins for SD card boot: primary boot mode MMCSD (8, bits 6:3) on port 1 (MMCSD1,
 * bit 9), no backup (U-Boot arch/arm/mach-k3/include/mach/am64_hardware.h, am64x/boot.c).
 */
#define BOOT_MODE_SD 0x0240

/*
 * GTC registers the R5 SPL programs before starting the A53 cluster
 * (U-Boot drivers/remoteproc/ti_k3_arm64_rproc.c; GTC base from TF-A ti_platform_defs.h).
 */
#define GTC_BASE 0x00a90000ULL
#define GTC_CNTCR (GTC_BASE + 0x00)
#define GTC_CNTFID0 (GTC_BASE + 0x20)
#define GTC_CNTCR_EN_HDBG 0x3
#define GTC_FREQ_HZ 200000000

/** am64x-bare machine state. */
struct Am64xBareState
{
    MachineState parent_obj;

    struct arm_boot_info boot_info;
    char *bl33;              /**< Path of the BL33 image (U-Boot proper), or NULL. */
    uint64_t bl33_addr;      /**< Load and entry address of BL33. */
    char *tispl;             /**< Path of tispl.bin, or NULL. */
    uint64_t tispl_entry;    /**< Entry point of TF-A from tispl.bin. */
    uint16_t boot_mode;      /**< BOOTMODE pins of the SoC. */
    ARMCPU *boot_cpu;        /**< Core that runs BL33 or TF-A. */
};

/**
 * @brief Puts the boot core where TF-A leaves it for BL33: non-secure EL2 at the BL33 entry.
 * @param opaque Machine state.
 */
static void am64x_bare_bl33_reset(void *opaque)
{
    Am64xBareState *s = opaque;
    CPUState *cs = CPU(s->boot_cpu);

    cpu_reset(cs);
    arm_emulate_firmware_reset(cs, 2);

    /* The translator caches the exception level; without this, BL33 would run with EL3 flags. */
    arm_rebuild_hflags(&s->boot_cpu->env);
    cpu_set_pc(cs, s->bl33_addr);
}

/**
 * @brief Lets one device prepare for a non-secure OS, as TF-A would (the GIC moves every
 *        interrupt to non-secure group 1 on reset).
 * @param obj Object in the machine's QOM tree.
 * @param opaque Unused.
 * @return 0, to visit every object.
 */
static int prepare_for_nonsecure_os(Object *obj, void *opaque)
{
    if (object_dynamic_cast(obj, TYPE_ARM_LINUX_BOOT_IF))
    {
        ARMLinuxBootIfClass *klass = ARM_LINUX_BOOT_IF_GET_CLASS(obj);

        if (klass->arm_linux_init != NULL)
        {
            klass->arm_linux_init(ARM_LINUX_BOOT_IF(obj), false);
        }
    }

    return 0;
}

/**
 * @brief Loads BL33 and arranges for the boot core to enter it after every reset.
 * @param s Machine state.
 */
static void am64x_bare_load_bl33(Am64xBareState *s)
{
    MachineState *machine = MACHINE(s);
    uint64_t ddr_end = TI_AM64X_DDR_BASE + machine->ram_size;
    CPUState *cs;

    if (s->bl33_addr < TI_AM64X_DDR_BASE || s->bl33_addr >= ddr_end ||
        load_image_targphys(s->bl33, s->bl33_addr, ddr_end - s->bl33_addr, NULL) < 0)
    {
        error_report("am64x-bare: could not load bl33 image '%s' at 0x%" PRIx64, s->bl33,
                     s->bl33_addr);
        exit(1);
    }

    /* TF-A configures the GIC for the non-secure world and provides PSCI; QEMU stands in. */
    object_child_foreach_recursive(OBJECT(s), prepare_for_nonsecure_os, NULL);

    CPU_FOREACH(cs)
    {
        object_property_set_int(OBJECT(cs), "psci-conduit", QEMU_PSCI_CONDUIT_SMC, &error_abort);
    }

    qemu_register_reset(am64x_bare_bl33_reset, s);
}

/**
 * @brief Puts the A53 cluster where the R5 SPL leaves it: GTC running, core0 at TF-A's entry in
 *        EL3, the other cores off until TF-A starts them through TI-SCI.
 * @param s Machine state, with the SoC's devices just reset.
 */
static void am64x_bare_tispl_start(Am64xBareState *s)
{
    CPUState *cs;

    CPU_FOREACH(cs)
    {
        cpu_reset(cs);
    }

    address_space_stl_le(&address_space_memory, GTC_CNTFID0, GTC_FREQ_HZ,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    address_space_stl_le(&address_space_memory, GTC_CNTCR, GTC_CNTCR_EN_HDBG,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    cpu_set_pc(CPU(s->boot_cpu), s->tispl_entry);
}

/**
 * @brief Loads tispl.bin; am64x_bare_reset() starts it after every reset.
 * @param s Machine state.
 */
static void am64x_bare_load_tispl(Am64xBareState *s)
{
    Error *err = NULL;

    if (!am64x_bare_fit_load(s->tispl, MACHINE(s)->ram_size, &s->tispl_entry, &err))
    {
        error_report_err(err);
        exit(1);
    }
}

/**
 * @brief Resets the board. With tispl=, the hand-over from the R5 SPL is applied after the
 *        devices' reset, so the GTC keeps the values the R5 SPL would have written.
 * @param machine Machine.
 * @param type Reset type.
 */
static void am64x_bare_reset(MachineState *machine, ResetType type)
{
    Am64xBareState *s = AM64X_BARE_MACHINE(machine);

    qemu_devices_reset(type);

    if (s->tispl != NULL && !qtest_enabled())
    {
        am64x_bare_tispl_start(s);
    }
}

/**
 * @brief Returns the bl33 machine property.
 * @param obj Machine object.
 * @param errp Error output.
 * @return Newly allocated copy of the path, or NULL.
 */
static char *am64x_bare_get_bl33(Object *obj, Error **errp)
{
    return g_strdup(AM64X_BARE_MACHINE(obj)->bl33);
}

/**
 * @brief Sets the bl33 machine property.
 * @param obj Machine object.
 * @param value Path of the BL33 ELF.
 * @param errp Error output.
 */
static void am64x_bare_set_bl33(Object *obj, const char *value, Error **errp)
{
    Am64xBareState *s = AM64X_BARE_MACHINE(obj);

    g_free(s->bl33);
    s->bl33 = g_strdup(value);
}

/**
 * @brief Returns the tispl machine property.
 * @param obj Machine object.
 * @param errp Error output.
 * @return Newly allocated copy of the path, or NULL.
 */
static char *am64x_bare_get_tispl(Object *obj, Error **errp)
{
    return g_strdup(AM64X_BARE_MACHINE(obj)->tispl);
}

/**
 * @brief Sets the tispl machine property.
 * @param obj Machine object.
 * @param value Path of tispl.bin.
 * @param errp Error output.
 */
static void am64x_bare_set_tispl(Object *obj, const char *value, Error **errp)
{
    Am64xBareState *s = AM64X_BARE_MACHINE(obj);

    g_free(s->tispl);
    s->tispl = g_strdup(value);
}

/**
 * @brief Attaches the eMMC and SD card given with -drive if=sd to their MMCSD hosts.
 * @param soc Realized SoC.
 */
static void am64x_bare_attach_storage(TiAm64xState *soc)
{
    DriveInfo *emmc_drive = drive_get(IF_SD, 0, SD_INDEX_EMMC);
    DriveInfo *sd_drive = drive_get(IF_SD, 0, SD_INDEX_SD_CARD);

    if (emmc_drive != NULL)
    {
        DeviceState *emmc = qdev_new(TYPE_EMMC);

        qdev_prop_set_uint64(emmc, "boot-partition-size", EMMC_BOOT_PARTITION_SIZE);
        qdev_prop_set_drive_err(emmc, "drive", blk_by_legacy_dinfo(emmc_drive), &error_fatal);
        qdev_realize_and_unref(emmc, ti_am64x_mmc_bus(soc, 0), &error_fatal);
    }

    if (sd_drive != NULL)
    {
        DeviceState *card = qdev_new(TYPE_SD_CARD);

        qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(sd_drive), &error_fatal);
        qdev_realize_and_unref(card, ti_am64x_mmc_bus(soc, 1), &error_fatal);
    }
}

/**
 * @brief Builds the board: SoC, DDR, console and storage, then starts the given software.
 * @param machine Machine being initialised.
 */
static void am64x_bare_init(MachineState *machine)
{
    Am64xBareState *s = AM64X_BARE_MACHINE(machine);

    if (machine->ram_size > TI_AM64X_DDR_LOW_MAX)
    {
        error_report("am64x-bare: at most %" PRIu64 " MiB of DDR is supported",
                     (uint64_t)(TI_AM64X_DDR_LOW_MAX / MiB));
        exit(1);
    }

    DeviceState *soc = qdev_new(TYPE_TI_AM64X);

    object_property_add_child(OBJECT(machine), "soc", OBJECT(soc));
    object_property_set_link(OBJECT(soc), "ddr", OBJECT(machine->ram), &error_fatal);
    qdev_prop_set_chr(soc, "main-uart0-chardev", serial_hd(0));
    qdev_prop_set_uint16(soc, "boot-mode", s->boot_mode);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(soc), &error_fatal);
    am64x_bare_attach_storage(TI_AM64X(soc));

    s->boot_info = (struct arm_boot_info) {
        .loader_start = TI_AM64X_DDR_BASE,
        .ram_size = machine->ram_size,
        .board_id = -1,
        .psci_conduit = QEMU_PSCI_CONDUIT_SMC,
    };

    s->boot_cpu = ti_am64x_boot_cpu(TI_AM64X(soc));

    if (qtest_enabled())
    {
        return;
    }

    if ((s->bl33 != NULL) + (s->tispl != NULL) + (machine->kernel_filename != NULL) > 1)
    {
        error_report("am64x-bare: use only one of tispl=, bl33= and -kernel");
        exit(1);
    }

    if (s->tispl != NULL)
    {
        am64x_bare_load_tispl(s);
        return;
    }

    if (s->bl33 != NULL)
    {
        am64x_bare_load_bl33(s);
        return;
    }

    arm_load_kernel(s->boot_cpu, machine, &s->boot_info);
}

/**
 * @brief Describes the machine: two A53 cores and 1 GiB DDR by default.
 * @param oc Machine class.
 * @param data Unused.
 */
static void am64x_bare_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Minimal test board for the virtual TI AM64x SoC";
    mc->init = am64x_bare_init;
    mc->reset = am64x_bare_reset;
    mc->min_cpus = TI_AM64X_NUM_A53;
    mc->max_cpus = TI_AM64X_NUM_A53;
    mc->default_cpus = TI_AM64X_NUM_A53;
    mc->default_ram_id = "am64x-bare.ddr";
    mc->default_ram_size = 1 * GiB;

    object_class_property_add_str(oc, "bl33", am64x_bare_get_bl33, am64x_bare_set_bl33);
    object_class_property_set_description(oc, "bl33",
                                          "U-Boot proper image (u-boot.bin), started as TF-A starts BL33");
    object_class_property_add_str(oc, "tispl", am64x_bare_get_tispl, am64x_bare_set_tispl);
    object_class_property_set_description(oc, "tispl",
                                          "tispl.bin (TF-A, OP-TEE, A53 SPL), started as the "
                                          "R5 SPL starts it");
}

/**
 * @brief Adds the per-instance properties: bl33-addr (default: the K3 A53 U-Boot text base)
 *        and boot-mode (default: SD card).
 * @param obj Machine object.
 */
static void am64x_bare_instance_init(Object *obj)
{
    Am64xBareState *s = AM64X_BARE_MACHINE(obj);

    s->bl33_addr = BL33_DEFAULT_ADDR;
    object_property_add_uint64_ptr(obj, "bl33-addr", &s->bl33_addr, OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "bl33-addr", "Load and entry address of bl33");

    s->boot_mode = BOOT_MODE_SD;
    object_property_add_uint16_ptr(obj, "boot-mode", &s->boot_mode, OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "boot-mode", "BOOTMODE[15:0] pins of the SoC");
}

/**
 * @brief Frees the image paths.
 * @param obj Machine object.
 */
static void am64x_bare_instance_finalize(Object *obj)
{
    g_free(AM64X_BARE_MACHINE(obj)->bl33);
    g_free(AM64X_BARE_MACHINE(obj)->tispl);
}

static const TypeInfo am64x_bare_types[] = {
    {
        .name = TYPE_AM64X_BARE_MACHINE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(Am64xBareState),
        .class_init = am64x_bare_class_init,
        .instance_init = am64x_bare_instance_init,
        .instance_finalize = am64x_bare_instance_finalize,
        .interfaces = aarch64_machine_interfaces,
    },
};

DEFINE_TYPES(am64x_bare_types)
