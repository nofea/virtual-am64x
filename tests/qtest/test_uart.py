# SPDX-License-Identifier: MIT
"""Register-level tests of the K3 UART model (MAIN UART0)."""

import time

import pytest

from vam64x_qtest import Qtest

UART0 = 0x02800000
THR = UART0 + 0x00
IER = UART0 + 0x04
EFR = UART0 + 0x08
LCR = UART0 + 0x0C
MCR = UART0 + 0x10
LSR = UART0 + 0x14
SPR = UART0 + 0x1C
MVR = UART0 + 0x50
SYSC = UART0 + 0x54
SYSS = UART0 + 0x58
RXFIFO_LVL = UART0 + 0x64

LCR_MODE_B = 0xBF
LSR_THR_EMPTY = 0x20


def test_reset_values(qtest):
    """After reset: transmitter empty, reset done, TI module version readable."""
    assert qtest.readl(LSR) & LSR_THR_EMPTY
    assert qtest.readl(SYSS) & 1
    assert qtest.readl(MVR) == 0x40000603
    assert qtest.readl(RXFIFO_LVL) == 0


def test_mode_b_registers_do_not_touch_16550_registers(qtest):
    """In mode B, EFR and XON/XOFF replace FCR/MCR/...; operational registers are untouched."""
    qtest.writel(SPR, 0x5A)
    mcr_before = qtest.readl(MCR)
    qtest.writel(LCR, LCR_MODE_B)
    qtest.writel(EFR, 0x10)
    qtest.writel(MCR, 0xAB)
    qtest.writel(SPR, 0xCD)

    assert qtest.readl(EFR) == 0x10
    qtest.writel(LCR, 0x03)

    assert qtest.readl(MCR) == mcr_before
    assert qtest.readl(SPR) == 0x5A
    assert qtest.readl(LCR) == 0x03


def test_soft_reset(qtest):
    """SYSC soft reset clears the operational registers and self-clears."""
    qtest.writel(IER, 0x01)
    qtest.writel(SYSC, 0x02)

    assert qtest.readl(IER) == 0
    assert qtest.readl(SYSC) & 0x02 == 0


@pytest.fixture
def qtest_with_console(qemu_binary, tmp_path):
    """am64x-bare with MAIN UART0 written to a file.

    @param qemu_binary Path to QEMU.
    @param tmp_path Per-test temporary directory.
    @return (Qtest client, console file path).
    """
    console = tmp_path / "console.txt"
    client = Qtest(qemu_binary, "am64x-bare",
                   ["-chardev", f"file,id=con,path={console}", "-serial", "chardev:con"])
    yield client, console
    client.close()


def test_transmit_reaches_chardev(qtest_with_console):
    """Bytes written to THR appear on the board's console backend."""
    qtest, console = qtest_with_console

    for byte in b"am64x":
        qtest.writel(THR, byte)

    deadline = time.monotonic() + 5

    while console.read_bytes() != b"am64x" and time.monotonic() < deadline:
        time.sleep(0.05)

    assert console.read_bytes() == b"am64x"
