# SPDX-License-Identifier: MIT
"""Register-level tests of the global timebase counter (GTC) control frame."""

GTC = 0x00A90000
CNTCR = GTC + 0x00
CNTSR = GTC + 0x04
CNTCV_LO = GTC + 0x08
CNTCV_HI = GTC + 0x0C
CNTFID0 = GTC + 0x20

CNTCR_EN = 1 << 0
CNTCR_HDBG = 1 << 1
GTC_HZ = 200_000_000
NS_PER_S = 1_000_000_000


def count(qtest):
    """Read the 64-bit counter.

    @param qtest Qtest client.
    @return CNTCV.
    """
    return (qtest.readl(CNTCV_HI) << 32) | qtest.readl(CNTCV_LO)


def test_reset_values(qtest):
    """Everything resets to 0: the boot loader enables the counter and records its rate."""
    assert qtest.readl(CNTCR) == 0
    assert qtest.readl(CNTSR) == 0
    assert qtest.readl(CNTFID0) == 0
    assert count(qtest) == 0


def test_frequency_and_control_are_stored(qtest):
    """CNTFID0 and CNTCR's EN and HDBG read back what the R5 SPL writes."""
    qtest.writel(CNTFID0, GTC_HZ)
    qtest.writel(CNTCR, CNTCR_EN | CNTCR_HDBG)

    assert qtest.readl(CNTFID0) == GTC_HZ
    assert qtest.readl(CNTCR) == CNTCR_EN | CNTCR_HDBG


def test_counter_runs_at_gtc_rate_only_while_enabled(qtest):
    """CNTCV advances 200 counts per microsecond of virtual time while EN is set, else holds."""
    qtest.clock_step(1000)
    assert count(qtest) == 0

    qtest.writel(CNTCR, CNTCR_EN)
    qtest.clock_step(1000)
    running = count(qtest)

    assert running == 1000 * GTC_HZ // NS_PER_S

    qtest.writel(CNTCR, 0)
    qtest.clock_step(1000)

    assert count(qtest) == running


def test_counter_value_is_writable(qtest):
    """Software can set CNTCV; counting continues from the new value."""
    qtest.writel(CNTCV_HI, 0x1)
    qtest.writel(CNTCV_LO, 0x10)

    assert count(qtest) == 0x1_0000_0010


def test_unmodeled_offset_is_logged(qtest):
    """Accesses outside the modeled registers show up in the unimplemented log."""
    qtest.readl(GTC + 0x24)

    assert "ti-k3-gtc: unimplemented register read (offset 0x24)" in qtest.log()
