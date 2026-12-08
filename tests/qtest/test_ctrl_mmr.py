# SPDX-License-Identifier: MIT
"""Register-level tests of the control modules (CTRL_MMR): IDs, boot-mode status, lock kicks."""

import pytest

from vam64x_qtest import Qtest

CTRL_MMR0 = 0x43000000
JTAG_ID = CTRL_MMR0 + 0x14
JTAG_DEVICE_ID = CTRL_MMR0 + 0x18
MAIN_DEVSTAT = CTRL_MMR0 + 0x30

# One lock-kick pair per 16 KiB partition (U-Boot arch/arm/mach-k3/common.c mmr_unlock()).
PARTITION = 0x4000
LOCK_KICK0 = 0x1008
LOCK_KICK1 = 0x100C
KICK0_UNLOCK = 0x68EF3490
KICK1_UNLOCK = 0xD172BC5A

# Blocks the A53 SPL unlocks (U-Boot am64x/am642_init.c ctrl_mmr_unlock()).
UNLOCKED_BY_SPL = [
    (0x000F0000, 1),
    (0x04080000, 1),
    (0x04500000, 0),
    (0x04500000, 6),
    (0x43000000, 0),
    (0x43000000, 6),
]

# AM64x SR2.0: variant 1, part number 0xbb38, TI manufacturer code (U-Boot mach/hardware.h).
JTAG_ID_AM64X_SR2 = 0x1BB3802F
SPEED_GRADE_K = 11


def test_soc_identification(qtest):
    """JTAG_ID names an AM64x SR2.0; JTAG_DEVICE_ID carries speed grade K."""
    assert qtest.readl(JTAG_ID) == JTAG_ID_AM64X_SR2
    assert (qtest.readl(JTAG_DEVICE_ID) >> 6) & 0x1F == SPEED_GRADE_K


@pytest.mark.parametrize("boot_mode", [0x0240, 0x0048])
def test_devstat_latches_boot_mode_pins(qemu_binary, boot_mode):
    """MAIN_DEVSTAT reports the machine's BOOTMODE pins (SD: 0x0240, eMMC: 0x0048)."""
    client = Qtest(qemu_binary, f"am64x-bare,boot-mode={boot_mode}")

    try:
        assert client.readl(MAIN_DEVSTAT) == boot_mode
    finally:
        client.close()


def test_devstat_is_read_only(qtest):
    """Writing DEVSTAT doesn't change it and is reported as a guest error."""
    before = qtest.readl(MAIN_DEVSTAT)
    qtest.writel(MAIN_DEVSTAT, 0xFFFF)

    assert qtest.readl(MAIN_DEVSTAT) == before
    assert "read-only register 0x30" in qtest.log()


@pytest.mark.parametrize("base, partition", UNLOCKED_BY_SPL)
def test_partitions_unlock_with_kick_sequence(qtest, base, partition):
    """Each partition the SPL unlocks reports unlocked after both kick values, silently."""
    kick0 = base + partition * PARTITION + LOCK_KICK0
    kick1 = base + partition * PARTITION + LOCK_KICK1

    assert qtest.readl(kick0) & 1 == 0

    qtest.writel(kick0, KICK0_UNLOCK)
    qtest.writel(kick1, KICK1_UNLOCK)

    assert qtest.readl(kick0) & 1 == 1
    assert "unimplemented" not in qtest.log()


def test_unmodeled_register_is_logged(qtest):
    """Other control registers stay visible as unimplemented accesses."""
    qtest.readl(CTRL_MMR0 + 0x4008)

    assert "ctrl_mmr0: unimplemented register read (offset 0x4008)" in qtest.log()
