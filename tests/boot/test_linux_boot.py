# SPDX-License-Identifier: MIT
"""AC-2: mainline Linux boots to a shell on am64x-bare by direct kernel boot."""

import pytest

from vam64x_guest import Guest

BOOT_TIMEOUT_S = 120
READY = "vam64x-guest: ready"


@pytest.fixture(scope="module")
def booted(qemu_binary, guest_dir, tmp_path_factory):
    """Boot the test guest once for all tests in this module.

    @param qemu_binary Path to QEMU.
    @param guest_dir Directory with Image, initramfs and DTB.
    @param tmp_path_factory Temporary directory factory.
    @return The running guest, at its shell.
    """
    log = tmp_path_factory.mktemp("boot") / "qemu.log"
    args = [
        "-kernel", str(guest_dir / "Image"),
        "-initrd", str(guest_dir / "initramfs.cpio.gz"),
        "-dtb", str(guest_dir / "am64x-bare.dtb"),
        "-append", "console=ttyS2,115200n8 rdinit=/init",
    ]

    with Guest(qemu_binary, "am64x-bare", args, log) as guest:
        guest.console.wait_for(READY, BOOT_TIMEOUT_S)
        yield guest


def test_shell_is_reached(booted):
    """The init script reports readiness and the shell runs commands."""
    console = booted.console

    assert console.run("echo hello").strip() == "hello"


def test_both_a53_cores_are_online(booted):
    """The secondary A53 is started through PSCI."""
    console = booted.console

    assert console.run("cat /sys/devices/system/cpu/online").strip() == "0-1"


def test_tisci_firmware_is_detected(booted):
    """Linux's TI-SCI driver talks to the TIFS model over the secure proxy."""
    console = booted.console

    assert "virtual-am64x TIFS model" in console.run("dmesg | grep -i 'ABI'")


def test_console_runs_on_k3_uart_driver(booted):
    """MAIN UART0 is driven by the 8250_omap driver as ttyS2."""
    console = booted.console

    assert "2800000.serial" in console.run("ls /sys/bus/platform/drivers/omap8250")
    assert "2800000.serial: ttyS2" in console.run("dmesg")


def test_no_unexpected_unmodeled_access(booted):
    """Booting doesn't touch blocks that aren't modeled (AC-2)."""
    assert booted.unexpected_unmodeled_accesses() == []
