# SPDX-License-Identifier: MIT
"""Register-level tests of the SA2UL engine enables and its EIP-76D TRNG."""

from vam64x_qtest import Qtest

SA2UL = 0x40900000
ES = SA2UL + 0x0008
EEC = SA2UL + 0x1000
ENGINE_TRNG = 1 << 3

TRNG = 0x40910000
OUTPUT = [TRNG + 4 * i for i in range(4)]
STATUS = TRNG + 0x10
INTACK = TRNG + 0x10
CONTROL = TRNG + 0x14
CONFIG = TRNG + 0x18
FROENABLE = TRNG + 0x20

STATUS_READY = 1 << 0
CONTROL_ENABLE = 1 << 10


def read_block(qtest):
    """Read the four output words.

    @param qtest Qtest client.
    @return The 128-bit block as a tuple of words.
    """
    return tuple(qtest.readl(address) for address in OUTPUT)


def start_trng(qtest):
    """Enable the TRNG engine and generator as OP-TEE's eip76d driver does.

    @param qtest Qtest client.
    """
    qtest.writel(EEC, ENGINE_TRNG)
    qtest.writel(CONFIG, 0x00220005)
    qtest.writel(FROENABLE, 0xFFFFFF)
    qtest.writel(CONTROL, CONTROL_ENABLE)


def test_reset_values(qtest):
    """Engines and generator start disabled, with no random data ready."""
    assert qtest.readl(ES) == 0
    assert qtest.readl(EEC) == 0
    assert qtest.readl(STATUS) == 0
    assert read_block(qtest) == (0, 0, 0, 0)


def test_engine_status_follows_trng_enable(qtest):
    """ES reports the TRNG engine once EEC enables it."""
    qtest.writel(EEC, ENGINE_TRNG)

    assert qtest.readl(ES) & ENGINE_TRNG


def test_other_engines_are_reported_unmodeled(qtest):
    """Enabling crypto engines other than the TRNG is logged; ES doesn't report them."""
    qtest.writel(EEC, ENGINE_TRNG | 0x1)

    assert qtest.readl(ES) == ENGINE_TRNG
    assert "engines 0x1 not modeled" in qtest.log()


def test_tuning_registers_are_stored(qtest):
    """CONFIG and FROENABLE read back what software wrote."""
    start_trng(qtest)

    assert qtest.readl(CONFIG) == 0x00220005
    assert qtest.readl(FROENABLE) == 0xFFFFFF


def test_each_acknowledge_delivers_a_new_block(qtest):
    """READY rises when enabled; acknowledging it delivers a fresh 128-bit block."""
    start_trng(qtest)
    assert qtest.readl(STATUS) & STATUS_READY

    first = read_block(qtest)
    qtest.writel(INTACK, STATUS_READY)
    second = read_block(qtest)

    assert qtest.readl(STATUS) & STATUS_READY
    assert first != second


def test_disabling_drops_ready(qtest):
    """Clearing ENABLE_TRNG stops the generator."""
    start_trng(qtest)
    qtest.writel(CONTROL, 0)

    assert qtest.readl(STATUS) & STATUS_READY == 0


def test_seeded_output_is_reproducible(qemu_binary):
    """With -seed, the random blocks are the same on every run (AC-9 determinism)."""
    blocks = []

    for _ in range(2):
        client = Qtest(qemu_binary, "am64x-bare", ["-seed", "42"])

        try:
            start_trng(client)
            blocks.append(read_block(client))
        finally:
            client.close()

    assert blocks[0] == blocks[1]
