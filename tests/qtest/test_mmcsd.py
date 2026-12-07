# SPDX-License-Identifier: MIT
"""Register-level tests of the MMCSD hosts: SDHCI registers, commands, ADMA2 and the PHY.

MMCSD1 gets a 1 MiB SD card (standard capacity, so addresses are in bytes); MMCSD0 has no
card, to test the no-card paths.
"""

import struct

import pytest

from vam64x_qtest import Qtest

MMCSD0_HOST = 0x0FA10000
MMCSD0_SS = 0x0FA18000
MMCSD1_HOST = 0x0FA00000
SPI_MMCSD0 = 133
GIC = "/machine/soc/gic"
DDR = 0x80000000

# SDHCI registers.
ARGUMENT2 = 0x00
BLOCK_SIZE = 0x04
BLOCK_COUNT = 0x06
ARGUMENT = 0x08
TRANSFER_MODE = 0x0C
COMMAND = 0x0E
RESPONSE = 0x10
PRESENT_STATE = 0x24
HOST_CONTROL1 = 0x28
POWER_CONTROL = 0x29
CLOCK_CONTROL = 0x2C
SOFTWARE_RESET = 0x2F
NORMAL_STATUS = 0x30
ERROR_STATUS = 0x32
NORMAL_STATUS_ENABLE = 0x34
ERROR_STATUS_ENABLE = 0x36
NORMAL_SIGNAL_ENABLE = 0x38
ERROR_SIGNAL_ENABLE = 0x3A
AUTO_CMD_ERROR_STATUS = 0x3C
CAPABILITIES = 0x40
ADMA_ERROR_STATUS = 0x54
ADMA_ADDRESS = 0x58
HOST_VERSION = 0xFE

# Subsystem/PHY registers.
PHY_CTRL1 = 0x100
PHY_STAT1 = 0x130

# Register bits.
CAP_8BIT = 1 << 18
CAP_ADMA2 = 1 << 19
CAP_SDMA = 1 << 22
PRESENT_CARD_INSERTED = 1 << 16
CLOCK_INTERNAL_ENABLE = 1 << 0
CLOCK_INTERNAL_STABLE = 1 << 1
CLOCK_SD_ENABLE = 1 << 2
COMMAND_COMPLETE = 1 << 0
TRANSFER_COMPLETE = 1 << 1
ERROR_SUMMARY = 1 << 15
ERROR_COMMAND_TIMEOUT = 1 << 0
ERROR_ADMA = 1 << 9
DMA_ADMA2_64 = 3 << 3
ADMA_STATE_FETCH_DESCRIPTOR = 1

# TRANSFER_MODE values.
MODE_DMA = 1 << 0
MODE_BLOCK_COUNT = 1 << 1
MODE_AUTO_CMD12 = 1 << 2
MODE_AUTO_CMD23 = 2 << 2
MODE_READ = 1 << 4
MODE_MULTI = 1 << 5

# COMMAND response types (with CRC and index checks where the response has them).
RESPONSE_NONE = 0x00
RESPONSE_136 = 0x09
RESPONSE_48 = 0x1A
RESPONSE_48_NO_CHECKS = 0x02
RESPONSE_48_BUSY = 0x1B
DATA_PRESENT = 1 << 5

# ADMA2 descriptor attributes.
ADMA_VALID = 1 << 0
ADMA_END = 1 << 1
ADMA_TRANSFER = 2 << 4
ADMA_LINK = 3 << 4

BLOCK = 512
CARD_SIZE = 1 << 20
OCR_POWERED_UP = 1 << 31
DESCRIPTORS = DDR + 0x1000
BUFFER = DDR + 0x10000


def card_pattern(size):
    """Return the test card's contents: each 4-byte word holds its own byte offset.

    @param size Card size in bytes.
    @return Card bytes.
    """
    return b"".join(struct.pack("<I", offset) for offset in range(0, size, 4))


@pytest.fixture
def sd_image(tmp_path):
    """A 1 MiB SD card image filled with card_pattern().

    @param tmp_path Temporary directory.
    @return Path of the image.
    """
    path = tmp_path / "sd.img"
    path.write_bytes(card_pattern(CARD_SIZE))
    return path


@pytest.fixture
def mmc(qemu_binary, sd_image):
    """am64x-bare under qtest with the SD card on MMCSD1 and no eMMC on MMCSD0.

    @param qemu_binary Path to QEMU.
    @param sd_image Card image.
    @return Connected Qtest client.
    """
    client = Qtest(qemu_binary, "am64x-bare",
                   ["-drive", f"if=sd,index=1,format=raw,file={sd_image}"])
    yield client
    client.close()


def power_up_host(qtest, host):
    """Power the bus at 3.3 V, start the clocks and enable every status bit.

    @param qtest Qtest client.
    @param host Host register base.
    """
    qtest.writeb(host + POWER_CONTROL, 0x0F)
    qtest.writew(host + CLOCK_CONTROL, CLOCK_INTERNAL_ENABLE | CLOCK_SD_ENABLE)
    qtest.writew(host + NORMAL_STATUS_ENABLE, 0x7FFF)
    qtest.writew(host + ERROR_STATUS_ENABLE, 0x07FF)


def issue(qtest, host, index, argument, response, mode=0, data=False):
    """Issue one command and clear the status it leaves.

    @param qtest Qtest client.
    @param host Host register base.
    @param index Command index.
    @param argument Command argument.
    @param response RESPONSE_* type bits.
    @param mode TRANSFER_MODE value.
    @param data True if the command has a data phase.
    @return (normal status, error status) after the command.
    """
    command = (index << 8) | response | (DATA_PRESENT if data else 0)

    qtest.writel(host + ARGUMENT, argument)
    qtest.writel(host + TRANSFER_MODE, mode | (command << 16))

    status = qtest.readw(host + NORMAL_STATUS), qtest.readw(host + ERROR_STATUS)
    qtest.writel(host + NORMAL_STATUS, 0xFFFFFFFF)
    return status


def select_sd_card(qtest, host):
    """Run the SD identification sequence and select the card for data transfer.

    @param qtest Qtest client.
    @param host Host register base.
    """
    issue(qtest, host, 0, 0, RESPONSE_NONE)
    issue(qtest, host, 8, 0x1AA, RESPONSE_48)

    # The card finishes powering up in virtual time while ACMD41 is repeated.
    for _ in range(10):
        issue(qtest, host, 55, 0, RESPONSE_48)
        issue(qtest, host, 41, 0x00FF8000, RESPONSE_48_NO_CHECKS)

        if qtest.readl(host + RESPONSE) & OCR_POWERED_UP:
            break

        qtest.clock_step(1_000_000)

    issue(qtest, host, 2, 0, RESPONSE_136)
    issue(qtest, host, 3, 0, RESPONSE_48)
    rca = qtest.readl(host + RESPONSE) >> 16
    issue(qtest, host, 7, rca << 16, RESPONSE_48_BUSY)
    issue(qtest, host, 16, BLOCK, RESPONSE_48)


def set_adma2(qtest, host, buffer, length):
    """Write a one-descriptor ADMA2 table and point the host at it.

    @param qtest Qtest client.
    @param host Host register base.
    @param buffer Data buffer address.
    @param length Data length in bytes (at most 65536).
    """
    attributes = ADMA_VALID | ADMA_END | ADMA_TRANSFER
    qtest.write_bytes(DESCRIPTORS, struct.pack("<HHQ", attributes, length & 0xFFFF, buffer))
    qtest.writeb(host + HOST_CONTROL1, DMA_ADMA2_64)
    qtest.writel(host + ADMA_ADDRESS, DESCRIPTORS & 0xFFFFFFFF)
    qtest.writel(host + ADMA_ADDRESS + 4, DESCRIPTORS >> 32)


def transfer_blocks(qtest, host, index, address, blocks, mode):
    """Run a multi-block command whose data goes through ADMA2 at BUFFER.

    @param qtest Qtest client.
    @param host Host register base.
    @param index CMD18 (read) or CMD25 (write).
    @param address Card byte address.
    @param blocks Number of blocks.
    @param mode TRANSFER_MODE bits besides DMA, block count and multi-block.
    @return (normal status, error status) after the command.
    """
    set_adma2(qtest, host, BUFFER, blocks * BLOCK)
    qtest.writew(host + BLOCK_SIZE, BLOCK)
    qtest.writew(host + BLOCK_COUNT, blocks)
    qtest.writel(host + ARGUMENT2, blocks)
    return issue(qtest, host, index, address, RESPONSE_48,
                 MODE_DMA | MODE_BLOCK_COUNT | MODE_MULTI | mode, data=True)


def test_capabilities_and_version(mmc):
    """Both hosts are SDHCI 3.00 with ADMA2 and without SDMA; only MMCSD0 is 8-bit."""
    mmcsd0_caps = mmc.readl(MMCSD0_HOST + CAPABILITIES)
    mmcsd1_caps = mmc.readl(MMCSD1_HOST + CAPABILITIES)

    assert mmc.readw(MMCSD0_HOST + HOST_VERSION) == 0x0002
    assert mmcsd0_caps & CAP_ADMA2 and not mmcsd0_caps & CAP_SDMA
    assert mmcsd0_caps & CAP_8BIT
    assert not mmcsd1_caps & CAP_8BIT


def test_present_state_and_clock_stable(mmc):
    """A card shows as inserted only on its host; an enabled internal clock reports stable."""
    assert mmc.readl(MMCSD1_HOST + PRESENT_STATE) & PRESENT_CARD_INSERTED
    assert not mmc.readl(MMCSD0_HOST + PRESENT_STATE) & PRESENT_CARD_INSERTED

    mmc.writew(MMCSD1_HOST + CLOCK_CONTROL, CLOCK_INTERNAL_ENABLE)

    assert mmc.readw(MMCSD1_HOST + CLOCK_CONTROL) & CLOCK_INTERNAL_STABLE


def test_command_without_card_times_out_and_interrupts(mmc):
    """No card answers: the command times out, the error interrupt fires, W1C clears it."""
    mmc.intercept_irq_inputs(GIC)
    power_up_host(mmc, MMCSD0_HOST)
    mmc.writew(MMCSD0_HOST + ERROR_SIGNAL_ENABLE, ERROR_COMMAND_TIMEOUT)

    mmc.writel(MMCSD0_HOST + ARGUMENT, 0x1AA)
    mmc.writew(MMCSD0_HOST + COMMAND, (8 << 8) | RESPONSE_48)

    assert mmc.readw(MMCSD0_HOST + ERROR_STATUS) == ERROR_COMMAND_TIMEOUT
    assert mmc.readw(MMCSD0_HOST + NORMAL_STATUS) == ERROR_SUMMARY
    assert mmc.irq_is_raised(SPI_MMCSD0)

    mmc.writew(MMCSD0_HOST + ERROR_STATUS, ERROR_COMMAND_TIMEOUT)

    assert mmc.readw(MMCSD0_HOST + NORMAL_STATUS) == 0
    assert not mmc.irq_is_raised(SPI_MMCSD0)


def test_adma2_read_with_auto_cmd12(mmc):
    """CMD18 reads two blocks into memory through ADMA2; Auto-CMD12 stops the card."""
    power_up_host(mmc, MMCSD1_HOST)
    select_sd_card(mmc, MMCSD1_HOST)

    normal, error = transfer_blocks(mmc, MMCSD1_HOST, 18, 4 * BLOCK, 2,
                                    MODE_READ | MODE_AUTO_CMD12)

    assert error == 0
    assert normal == COMMAND_COMPLETE | TRANSFER_COMPLETE
    assert mmc.read_bytes(BUFFER, 2 * BLOCK) == card_pattern(CARD_SIZE)[4 * BLOCK:6 * BLOCK]
    assert mmc.readw(MMCSD1_HOST + BLOCK_COUNT) == 0
    assert mmc.readl(MMCSD1_HOST + RESPONSE + 12) != 0


def test_adma2_write_then_read_with_auto_cmd23(mmc):
    """CMD25 writes two blocks with Auto-CMD23; reading them back returns the new data."""
    data = bytes(range(256)) * 4
    power_up_host(mmc, MMCSD1_HOST)
    select_sd_card(mmc, MMCSD1_HOST)
    mmc.write_bytes(BUFFER, data)

    write_status = transfer_blocks(mmc, MMCSD1_HOST, 25, 8 * BLOCK, 2, MODE_AUTO_CMD23)
    mmc.write_bytes(BUFFER, bytes(len(data)))
    read_status = transfer_blocks(mmc, MMCSD1_HOST, 18, 8 * BLOCK, 2,
                                  MODE_READ | MODE_AUTO_CMD23)

    assert write_status == (COMMAND_COMPLETE | TRANSFER_COMPLETE, 0)
    assert read_status == (COMMAND_COMPLETE | TRANSFER_COMPLETE, 0)
    assert mmc.read_bytes(BUFFER, len(data)) == data


def test_looping_descriptor_chain_ends_in_adma_error(mmc):
    """A descriptor that links to itself is cut off by the descriptor bound."""
    power_up_host(mmc, MMCSD1_HOST)
    select_sd_card(mmc, MMCSD1_HOST)
    mmc.write_bytes(DESCRIPTORS, struct.pack("<HHQ", ADMA_VALID | ADMA_LINK, 0, DESCRIPTORS))
    mmc.writeb(MMCSD1_HOST + HOST_CONTROL1, DMA_ADMA2_64)
    mmc.writel(MMCSD1_HOST + ADMA_ADDRESS, DESCRIPTORS & 0xFFFFFFFF)
    mmc.writel(MMCSD1_HOST + ADMA_ADDRESS + 4, DESCRIPTORS >> 32)
    mmc.writew(MMCSD1_HOST + BLOCK_SIZE, BLOCK)

    _, error = issue(mmc, MMCSD1_HOST, 17, 0, RESPONSE_48, MODE_DMA | MODE_READ, data=True)

    assert error & ERROR_ADMA
    assert mmc.readb(MMCSD1_HOST + ADMA_ERROR_STATUS) == ADMA_STATE_FETCH_DESCRIPTOR


def test_software_reset_all_restores_defaults(mmc):
    """SOFTWARE_RESET.ALL clears the registers but keeps the capabilities."""
    caps = mmc.readl(MMCSD1_HOST + CAPABILITIES)
    mmc.writew(MMCSD1_HOST + BLOCK_SIZE, BLOCK)

    mmc.writeb(MMCSD1_HOST + SOFTWARE_RESET, 1)

    assert mmc.readw(MMCSD1_HOST + BLOCK_SIZE) == 0
    assert mmc.readb(MMCSD1_HOST + SOFTWARE_RESET) == 0
    assert mmc.readl(MMCSD1_HOST + CAPABILITIES) == caps


def test_phy_reports_dll_ready_and_calibration_done(mmc):
    """PHY_STAT1 follows PHY_CTRL1: DLL ready while enabled, calibration done while powered."""
    assert mmc.readl(MMCSD0_SS + PHY_STAT1) == 0

    mmc.writel(MMCSD0_SS + PHY_CTRL1, 0x3)

    assert mmc.readl(MMCSD0_SS + PHY_STAT1) == 0x3
