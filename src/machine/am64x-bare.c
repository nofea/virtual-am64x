/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief am64x-bare: the smallest board around the AM64x SoC, used to test the SoC.
 *
 * It provides DDR and a console on MAIN UART0, and nothing else. It uses only
 * the SoC's public connection-point interface (vam64x/ti-am64x.h).
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/arm/boot.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "system/qtest.h"
#include "system/system.h"
#include "target/arm/cpu.h"
#include "vam64x/ti-am64x.h"

#define TYPE_AM64X_BARE_MACHINE MACHINE_TYPE_NAME("am64x-bare")
OBJECT_DECLARE_SIMPLE_TYPE(Am64xBareState, AM64X_BARE_MACHINE)

/** am64x-bare machine state. */
struct Am64xBareState
{
    MachineState parent_obj;

    struct arm_boot_info boot_info;
};

/**
 * @brief Builds the board: SoC, DDR and console, then loads the kernel if one was given.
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
    sysbus_realize_and_unref(SYS_BUS_DEVICE(soc), &error_fatal);

    s->boot_info = (struct arm_boot_info) {
        .loader_start = TI_AM64X_DDR_BASE,
        .ram_size = machine->ram_size,
        .board_id = -1,
        .psci_conduit = QEMU_PSCI_CONDUIT_SMC,
    };

    if (!qtest_enabled())
    {
        arm_load_kernel(ti_am64x_boot_cpu(TI_AM64X(soc)), machine, &s->boot_info);
    }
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
    mc->min_cpus = TI_AM64X_NUM_A53;
    mc->max_cpus = TI_AM64X_NUM_A53;
    mc->default_cpus = TI_AM64X_NUM_A53;
    mc->default_ram_id = "am64x-bare.ddr";
    mc->default_ram_size = 1 * GiB;
}

static const TypeInfo am64x_bare_types[] = {
    {
        .name = TYPE_AM64X_BARE_MACHINE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(Am64xBareState),
        .class_init = am64x_bare_class_init,
        .interfaces = aarch64_machine_interfaces,
    },
};

DEFINE_TYPES(am64x_bare_types)
