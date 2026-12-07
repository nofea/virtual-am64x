# SPDX-License-Identifier: MIT
"""AC-3: U-Boot proper loads kernel, devicetree and root filesystem from an SD card and boots to login."""

import shutil

import pytest

from vam64x_guest import SD_SLOT, Guest, drive, log_in, uboot_machine

BOOT_TIMEOUT_S = 180
ROOT_PARTUUID = "7a3d6400-02"


@pytest.fixture(scope="module")
def booted(qemu_binary, guest_dir, tmp_path_factory):
    """Boot U-Boot from a copy of the SD image once for all tests in this module, and log in.

    @param qemu_binary Path to QEMU.
    @param guest_dir Directory with u-boot.bin and sd.img.
    @param tmp_path_factory Temporary directory factory.
    @return The running guest, logged in as root.
    """
    work = tmp_path_factory.mktemp("sd-boot")
    sd = work / "sd.img"
    shutil.copy(guest_dir / "sd.img", sd)

    with Guest(qemu_binary, uboot_machine(guest_dir), drive(sd, SD_SLOT),
               work / "qemu.log") as guest:
        log_in(guest.console, BOOT_TIMEOUT_S)
        yield guest


def test_uboot_boots_extlinux_entry_from_sd(booted):
    """U-Boot's bootflow finds the extlinux menu on the SD card (MMCSD1) and loads the kernel."""
    text = booted.console.text

    assert "Booting bootflow 'mmc@fa00000.bootdev.part_1' with extlinux" in text
    assert "Retrieving file: /Image" in text
    assert "Timeout" not in text


def test_root_filesystem_is_the_sd_rootfs_partition(booted):
    """The kernel mounts the SD card's second partition, found by PARTUUID, as root."""
    console = booted.console

    assert f"root=PARTUUID={ROOT_PARTUUID}" in console.run("cat /proc/cmdline")
    assert "/dev/root / ext4 rw" in console.run("grep ' / ' /proc/mounts")
    assert "EXT4-fs (mmcblk1p2): mounted" in console.run("dmesg")


def test_login_shell_runs_as_root(booted):
    """The login on the console gives a root shell on the am64x-bare rootfs."""
    console = booted.console

    assert console.run("id -u").strip() == "0"
    assert console.run("hostname").strip() == "am64x-bare"


def test_no_unexpected_unmodeled_access(booted):
    """Neither U-Boot nor Linux touches registers that aren't modeled, apart from known ones."""
    assert booted.unexpected_unmodeled_accesses() == []
