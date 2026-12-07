# SPDX-License-Identifier: MIT
"""Tests of the SoC memory map: memories and logging stubs."""

DDR = 0x80000000
OC_SRAM = 0x70000000
MAIN_GPIO0 = 0x00600000
UNNAMED_HOLE = 0x07000000


def test_ddr_and_sram_hold_data(qtest):
    """DDR (from the board) and on-chip SRAM (from the SoC) are read/write memory."""
    qtest.writel(DDR + 0x100, 0x12345678)
    qtest.writel(OC_SRAM + 0x1FFFFC, 0xCAFEF00D)

    assert qtest.readl(DDR + 0x100) == 0x12345678
    assert qtest.readl(OC_SRAM + 0x1FFFFC) == 0xCAFEF00D


def test_unmodeled_block_is_logged_by_name(qtest):
    """An access to a block that isn't modeled yet is logged with the block's name."""
    assert qtest.readl(MAIN_GPIO0 + 0x10) == 0

    assert "main_gpio0" in qtest.log()


def test_hole_in_peripheral_space_is_logged(qtest):
    """Accesses outside any named block are caught by the catch-all stub."""
    qtest.writel(UNNAMED_HOLE, 1)

    assert "am64x-peripheral-space" in qtest.log()
