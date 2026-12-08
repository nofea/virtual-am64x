# SPDX-License-Identifier: MIT
"""AC-6: images written from inside the guest (U-Boot and Linux) persist and boot on the next power cycle.

Each power cycle is a new QEMU process on the same image files.
"""

import shutil

import pytest

from vam64x_guest import (EMMC_SLOT, SD_SLOT, Guest, drive, log_in, stop_autoboot,
                          uboot_machine)

BOOT_TIMEOUT_S = 180
COPY_TIMEOUT_S = 300
BLOCK = 512
MIB = 1 << 20

# eMMC image layout on am64x-bare: boot0, boot1 (EMMC_BOOT_PARTITION_SIZE each), then user data.
EMMC_BOOT_PARTITION = 4 * MIB
EMMC_USER = 128 * MIB


@pytest.fixture
def sd(guest_dir, tmp_path):
    """A fresh copy of the test SD image.

    @param guest_dir Directory with sd.img.
    @param tmp_path Temporary directory.
    @return Path of the copy.
    """
    path = tmp_path / "sd.img"
    shutil.copy(guest_dir / "sd.img", path)
    return path


@pytest.fixture
def emmc(tmp_path):
    """A blank eMMC image with both boot partitions.

    @param tmp_path Temporary directory.
    @return Path of the image.
    """
    path = tmp_path / "emmc.img"

    with path.open("wb") as image:
        image.truncate(2 * EMMC_BOOT_PARTITION + EMMC_USER)

    return path


def boot_to_login(qemu_binary, guest_dir, drives, log):
    """Power on with the given storage, boot through U-Boot and log in.

    @param qemu_binary Path to QEMU.
    @param guest_dir Directory with u-boot.bin.
    @param drives QEMU drive arguments.
    @param log QEMU log file.
    @return The running guest, logged in; use it as a context manager.
    """
    guest = Guest(qemu_binary, uboot_machine(guest_dir), drives, log)

    try:
        log_in(guest.console, BOOT_TIMEOUT_S)
    except BaseException:
        guest.close()
        raise

    return guest


def assert_boots_from_emmc_alone(qemu_binary, guest_dir, emmc, log):
    """Power on with only the eMMC and check that U-Boot and Linux both use it.

    @param qemu_binary Path to QEMU.
    @param guest_dir Directory with u-boot.bin.
    @param emmc eMMC image.
    @param log QEMU log file.
    """
    with boot_to_login(qemu_binary, guest_dir, drive(emmc, EMMC_SLOT), log) as guest:
        assert "Booting bootflow 'mmc@fa10000.bootdev.part_1' with extlinux" in guest.console.text
        assert "EXT4-fs (mmcblk0p2): mounted" in guest.console.run("dmesg")


def test_file_written_by_linux_persists_on_sd(qemu_binary, guest_dir, sd, tmp_path):
    """A file written to the SD rootfs is there after the next boot from SD."""
    with boot_to_login(qemu_binary, guest_dir, drive(sd, SD_SLOT), tmp_path / "1.log") as guest:
        guest.console.run("echo persisted > /root/marker && sync")

    with boot_to_login(qemu_binary, guest_dir, drive(sd, SD_SLOT), tmp_path / "2.log") as guest:
        assert guest.console.run("cat /root/marker").strip() == "persisted"


def test_image_written_by_linux_boots_from_emmc(qemu_binary, guest_dir, sd, emmc, tmp_path):
    """Linux copies the SD image onto the eMMC with dd; the eMMC alone then boots."""
    drives = drive(emmc, EMMC_SLOT) + drive(sd, SD_SLOT)

    with boot_to_login(qemu_binary, guest_dir, drives, tmp_path / "1.log") as guest:
        guest.console.run("dd if=/dev/mmcblk1 of=/dev/mmcblk0 bs=1M && sync", COPY_TIMEOUT_S)

    assert_boots_from_emmc_alone(qemu_binary, guest_dir, emmc, tmp_path / "2.log")


def test_image_written_by_uboot_boots_from_emmc(qemu_binary, guest_dir, sd, emmc, tmp_path):
    """U-Boot copies the SD image onto the eMMC with mmc read/write; the eMMC alone then boots."""
    blocks = f"0x{sd.stat().st_size // BLOCK:x}"
    drives = drive(emmc, EMMC_SLOT) + drive(sd, SD_SLOT)

    with Guest(qemu_binary, uboot_machine(guest_dir), drives, tmp_path / "1.log") as guest:
        stop_autoboot(guest.console, BOOT_TIMEOUT_S)
        output = guest.console.run(f"mmc dev 1 && mmc read 0x82000000 0 {blocks} && "
                                   f"mmc dev 0 && mmc write 0x82000000 0 {blocks}", COPY_TIMEOUT_S)

    assert "blocks written: OK" in output
    assert_boots_from_emmc_alone(qemu_binary, guest_dir, emmc, tmp_path / "2.log")


def test_uboot_write_to_emmc_boot_partition_persists(qemu_binary, guest_dir, emmc, tmp_path):
    """A block U-Boot writes to eMMC boot0 lands at the start of the eMMC image file."""
    with Guest(qemu_binary, uboot_machine(guest_dir), drive(emmc, EMMC_SLOT),
               tmp_path / "qemu.log") as guest:
        stop_autoboot(guest.console, BOOT_TIMEOUT_S)
        output = guest.console.run("mw.b 0x82000000 0xa5 0x200 && mmc dev 0 1 && "
                                   "mmc write 0x82000000 0 1")

    assert "1 blocks written: OK" in output
    assert emmc.read_bytes()[:BLOCK] == b"\xa5" * BLOCK
