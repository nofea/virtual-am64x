# SPDX-License-Identifier: MIT
"""AC-4: tispl.bin (TF-A + OP-TEE + A53 SPL) runs and hands over to U-Boot proper from SD/eMMC.

The machine starts the A53 cluster from tispl.bin as the R5 SPL would; the A53
SPL then loads u-boot.img from the device the BOOTMODE pins select. From then
on TF-A provides PSCI, through TI-SCI to the TIFS model.
"""

import shutil

import pytest

from vam64x_guest import (BOOT_MODE_EMMC, BOOT_MODE_SD, EMMC_SLOT, SD_SLOT, Guest, device_type,
                          drive, log_in, stop_autoboot, tispl_machine)

BOOT_TIMEOUT_S = 180
POWER_OFF_TIMEOUT_S = 60
MIB = 1 << 20

# eMMC image layout on am64x-bare: boot0, boot1, then user data (a power of 2).
EMMC_BOOT_PARTITION = 4 * MIB
EMMC_USER = 64 * MIB

# With the eMMC's boot partitions not enabled (PARTITION_CONFIG 0, the QEMU eMMC's default), the
# A53 SPL reads u-boot.img raw from the user area at this sector
# (CONFIG_SYS_MMCSD_RAW_MODE_U_BOOT_SECTOR of am64x_evm_a53_defconfig).
UBOOT_RAW_SECTOR = 0x1800
SECTOR = 512

TFA_BANNER = "NOTICE:  BL31: v2.16.0"


@pytest.fixture(scope="module")
def booted(qemu_binary, guest_dir, tmp_path_factory):
    """Boot from tispl.bin, with u-boot.img and Linux on the SD card, once for this module; log in.

    @param qemu_binary Path to QEMU.
    @param guest_dir Directory with tispl.bin and sd.img.
    @param tmp_path_factory Temporary directory factory.
    @return The running guest, logged in as root.
    """
    work = tmp_path_factory.mktemp("tispl-sd")
    sd = work / "sd.img"
    shutil.copy(guest_dir / "sd.img", sd)

    with Guest(qemu_binary, tispl_machine(guest_dir, BOOT_MODE_SD), drive(sd, SD_SLOT),
               work / "qemu.log") as guest:
        log_in(guest.console, BOOT_TIMEOUT_S)
        yield guest


def test_secure_world_initialises(booted):
    """TF-A reaches the TIFS model; OP-TEE gets its TRNG, firewalls and hardware unique key."""
    text = booted.console.text

    assert TFA_BANNER in text
    assert "I/TC: OP-TEE version: 4.11.0" in text
    assert "I/TC: Enabled firewalls for SA2UL TRNG device" in text
    assert "I/TC: EIP76D TRNG initialized" in text
    assert "I/TC: HUK Initialized" in text
    assert "ERROR:" not in text
    assert "E/TC:" not in text


def test_spl_loads_uboot_from_sd(booted):
    """The A53 SPL boots from MMCSD1, as the BOOTMODE pins say, and starts U-Boot proper."""
    text = booted.console.text

    assert "U-Boot SPL 2026.07" in text
    assert "Trying to boot from MMC2" in text
    assert "\nU-Boot 2026.07" in text


def test_optee_memory_is_reserved(booted):
    """Linux keeps out of OP-TEE's memory."""
    assert "optee@9e800000" in booted.console.run("dmesg | grep 'reserved mem'")


def test_both_cores_start_through_tfa(booted):
    """Linux brings core 1 up with PSCI CPU_ON, which TF-A carries out through TI-SCI."""
    console = booted.console

    assert console.run("nproc").strip() == "2"
    assert "PSCIv1.1 detected in firmware" in console.run("dmesg | grep psci")


def test_core_can_go_offline_and_back(booted):
    """CPU hotplug: PSCI CPU_OFF stops core 1 through TI-SCI, CPU_ON starts it again."""
    console = booted.console

    console.run("echo 0 > /sys/devices/system/cpu/cpu1/online")
    assert console.run("cat /sys/devices/system/cpu/online").strip() == "0"

    console.run("echo 1 > /sys/devices/system/cpu/cpu1/online")
    assert console.run("cat /sys/devices/system/cpu/online").strip() == "0-1"


def test_no_unexpected_unmodeled_access(booted):
    """TF-A, OP-TEE, the SPL, U-Boot and Linux touch no unmodeled register except known ones."""
    assert booted.unexpected_unmodeled_accesses() == []


def test_reboot_and_power_off(qemu_binary, guest_dir, tmp_path):
    """PSCI SYSTEM_RESET restarts from TF-A; PSCI SYSTEM_OFF powers the board off."""
    sd = tmp_path / "sd.img"
    shutil.copy(guest_dir / "sd.img", sd)

    with Guest(qemu_binary, tispl_machine(guest_dir, BOOT_MODE_SD), drive(sd, SD_SLOT),
               tmp_path / "qemu.log") as guest:
        log_in(guest.console, BOOT_TIMEOUT_S)
        guest.console.send("reboot")
        guest.console.wait_for(TFA_BANNER, BOOT_TIMEOUT_S)
        log_in(guest.console, BOOT_TIMEOUT_S)
        guest.console.send("poweroff")

        assert guest.has_exited(POWER_OFF_TIMEOUT_S)


@pytest.fixture
def emmc_with_uboot(guest_dir, tmp_path):
    """An eMMC image with u-boot.img where the A53 SPL reads it in eMMC boot mode.

    @param guest_dir Directory with u-boot.img.
    @param tmp_path Temporary directory.
    @return Path of the image.
    """
    path = tmp_path / "emmc.img"
    uboot = (guest_dir / "u-boot.img").read_bytes()

    with path.open("wb") as image:
        image.truncate(2 * EMMC_BOOT_PARTITION + EMMC_USER)
        image.seek(2 * EMMC_BOOT_PARTITION + UBOOT_RAW_SECTOR * SECTOR)
        image.write(uboot)

    return path


def test_spl_loads_uboot_from_emmc_on_gp(qemu_binary, guest_dir, emmc_with_uboot, tmp_path):
    """From the eMMC (MMCSD0) on a GP device, the A53 SPL starts U-Boot proper without warnings."""
    with Guest(qemu_binary, tispl_machine(guest_dir, BOOT_MODE_EMMC),
               [*drive(emmc_with_uboot, EMMC_SLOT), *device_type("gp")],
               tmp_path / "qemu.log") as guest:
        stop_autoboot(guest.console, BOOT_TIMEOUT_S)
        text = guest.console.text

        assert "Trying to boot from MMC1" in text
        assert "\nU-Boot 2026.07" in text
        assert "Did not detect image signing certificate" not in text
        assert guest.unexpected_unmodeled_accesses() == []
