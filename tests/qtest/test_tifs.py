# SPDX-License-Identifier: MIT
"""Register-level tests of the secure proxy and the TIFS model (TI-SCI over thread 13/12)."""

import struct

from vam64x_qtest import Qtest

SPROXY_DATA = 0x4D000000
SPROXY_RT = 0x4A600000
SPROXY_SCFG = 0x4A400000
SYS_STATUS = 0x44234100
THREAD_STRIDE = 0x1000
MSG_WORDS = 15
TX_THREAD = 13
RX_THREAD = 12
HOST_ID = 12
SPI_SPROXY_RX = 34
GIC = "/machine/soc/gic"

FLAG_ACK_ON_PROCESSED = 1 << 1
FLAG_RESP_ACK = 1 << 1

MSG_VERSION = 0x0002
MSG_SET_DEVICE_STATE = 0x0200
MSG_GET_DEVICE_STATE = 0x0201
MSG_GET_CLOCK_FREQ = 0x010E
MSG_SET_CLOCK_PARENT = 0x0102
MSG_GET_CLOCK_PARENT = 0x0103
MSG_GET_NUM_CLOCK_PARENTS = 0x0104
DEVICE_SW_STATE_ON = 2
DEVICE_HW_STATE_ON = 1
DEV_MAIN_UART0 = 146
DEV_MMCSD0 = 57
MMCSD0_CLK_XIN = 1

# SYS_STATUS: device type in bits 3:0, sub-type in bits 11:8.
SYS_STATUS_HS_FS = 0x0A0A
SYS_STATUS_GP = 0x0003


def send(qtest, msg_type, payload=b"", seq=1, host=HOST_ID):
    """Write one TI-SCI request into the host's transmit thread.

    @param qtest Qtest client.
    @param msg_type TI-SCI message type.
    @param payload Bytes after the header.
    @param seq Sequence number.
    @param host Host ID in the header.
    """
    message = struct.pack("<HBBI", msg_type, host, seq, FLAG_ACK_ON_PROCESSED) + payload
    message = message.ljust(MSG_WORDS * 4, b"\0")

    for index, (word,) in enumerate(struct.iter_unpack("<I", message)):
        qtest.writel(SPROXY_DATA + TX_THREAD * THREAD_STRIDE + 4 + index * 4, word)


def pending(qtest):
    """Return how many responses wait in the host's receive thread.

    @param qtest Qtest client.
    @return Message count.
    """
    return qtest.readl(SPROXY_RT + RX_THREAD * THREAD_STRIDE) & 0xFF


def receive(qtest):
    """Read one response from the host's receive thread.

    @param qtest Qtest client.
    @return (type, host, seq, flags, payload) of the response.
    """
    words = [qtest.readl(SPROXY_DATA + RX_THREAD * THREAD_STRIDE + 4 + i * 4)
             for i in range(MSG_WORDS)]
    message = struct.pack(f"<{MSG_WORDS}I", *words)
    msg_type, host, seq, flags = struct.unpack_from("<HBBI", message)
    return msg_type, host, seq, flags, message[8:]


def test_thread_directions(qtest):
    """The host's receive thread reports host-bound, its transmit thread firmware-bound."""
    assert qtest.readl(SPROXY_SCFG + (RX_THREAD + 1) * THREAD_STRIDE) & (1 << 31)
    assert not qtest.readl(SPROXY_SCFG + (TX_THREAD + 1) * THREAD_STRIDE) & (1 << 31)
    assert qtest.readl(SPROXY_RT + TX_THREAD * THREAD_STRIDE) & 0xFF >= 1


def test_version_round_trip_raises_and_clears_interrupt(qtest):
    """VERSION is ACKed with the model's identity; the RX interrupt follows the queue."""
    qtest.intercept_irq_inputs(GIC)
    send(qtest, MSG_VERSION, seq=7)

    assert pending(qtest) == 1
    assert qtest.irq_is_raised(SPI_SPROXY_RX)

    msg_type, host, seq, flags, payload = receive(qtest)
    description = payload[:32].rstrip(b"\0").decode()
    abi_major, abi_minor = payload[34], payload[35]

    assert (msg_type, host, seq) == (MSG_VERSION, HOST_ID, 7)
    assert flags & FLAG_RESP_ACK
    assert description == "virtual-am64x TIFS model"
    assert (abi_major, abi_minor) == (3, 1)
    assert pending(qtest) == 0
    assert not qtest.irq_is_raised(SPI_SPROXY_RX)


def test_device_state_is_remembered(qtest):
    """A device switched on with SET_DEVICE_STATE reads back as on."""
    send(qtest, MSG_SET_DEVICE_STATE, struct.pack("<IIB", DEV_MAIN_UART0, 0, DEVICE_SW_STATE_ON))
    assert receive(qtest)[3] & FLAG_RESP_ACK

    send(qtest, MSG_GET_DEVICE_STATE, struct.pack("<I", DEV_MAIN_UART0), seq=2)
    _, _, _, flags, payload = receive(qtest)
    programmed, current = payload[8], payload[9]

    assert flags & FLAG_RESP_ACK
    assert (programmed, current) == (DEVICE_SW_STATE_ON, DEVICE_HW_STATE_ON)


def test_uart_clock_rate(qtest):
    """MAIN UART0's functional clock is 48 MHz."""
    send(qtest, MSG_GET_CLOCK_FREQ, struct.pack("<IBI", DEV_MAIN_UART0, 0, 0))
    _, _, _, flags, payload = receive(qtest)

    assert flags & FLAG_RESP_ACK
    assert struct.unpack_from("<Q", payload)[0] == 48_000_000


def test_unknown_message_is_nacked_and_logged(qtest):
    """Unsupported messages get a NAK and a LOG_UNIMP entry."""
    send(qtest, 0x7777)
    msg_type, _, _, flags, _ = receive(qtest)

    assert msg_type == 0x7777
    assert not flags & FLAG_RESP_ACK
    assert "unsupported TI-SCI message 0x7777" in qtest.log()


def test_wrong_host_is_nacked(qtest):
    """A request whose host ID doesn't own the thread is refused."""
    send(qtest, MSG_VERSION, host=HOST_ID + 1)

    assert not receive(qtest)[3] & FLAG_RESP_ACK


def test_sys_status_reports_hs_fs_by_default(qtest):
    """Without a device-type property the SoC reports HS-FS silicon."""
    assert qtest.readl(SYS_STATUS) == SYS_STATUS_HS_FS


def test_sys_status_reports_gp_when_configured(qemu_binary):
    """device-type=gp on the SoC is reported as a GP device."""
    client = Qtest(qemu_binary, "am64x-bare", ["-global", "ti-am64x.device-type=gp"])

    try:
        assert client.readl(SYS_STATUS) == SYS_STATUS_GP
    finally:
        client.close()


def test_sys_status_is_read_only(qtest):
    """Writes to SYS_STATUS are ignored and logged."""
    qtest.writel(SYS_STATUS, 0)

    assert qtest.readl(SYS_STATUS) == SYS_STATUS_HS_FS
    assert "read-only SYS_STATUS" in qtest.log()


def clock_request(dev_id, clk_id, *extra):
    """Pack a clock request payload: u32 device, u8 clock, extra fields, then the u32 clock.

    @param dev_id TI-SCI device ID.
    @param clk_id Clock index (below 255).
    @param extra Extra u8 fields between the 8-bit and the 32-bit clock index.
    @return Payload bytes.
    """
    return struct.pack(f"<IB{len(extra)}BI", dev_id, clk_id, *extra, clk_id)


def test_muxed_clock_parents(qtest):
    """MMCSD0's XIN clock has two parents, starts on the first and accepts only its own."""
    first, second = MMCSD0_CLK_XIN + 1, MMCSD0_CLK_XIN + 2

    send(qtest, MSG_GET_NUM_CLOCK_PARENTS, clock_request(DEV_MMCSD0, MMCSD0_CLK_XIN))
    _, _, _, flags, payload = receive(qtest)
    assert flags & FLAG_RESP_ACK and payload[0] == 2

    send(qtest, MSG_GET_CLOCK_PARENT, clock_request(DEV_MMCSD0, MMCSD0_CLK_XIN), seq=2)
    _, _, _, flags, payload = receive(qtest)
    assert flags & FLAG_RESP_ACK and payload[0] == first

    send(qtest, MSG_SET_CLOCK_PARENT, struct.pack("<IBBII", DEV_MMCSD0, MMCSD0_CLK_XIN, second,
                                                  MMCSD0_CLK_XIN, second), seq=3)
    assert receive(qtest)[3] & FLAG_RESP_ACK

    send(qtest, MSG_GET_CLOCK_PARENT, clock_request(DEV_MMCSD0, MMCSD0_CLK_XIN), seq=4)
    assert receive(qtest)[4][0] == second

    send(qtest, MSG_SET_CLOCK_PARENT, struct.pack("<IBBII", DEV_MMCSD0, MMCSD0_CLK_XIN,
                                                  second + 1, MMCSD0_CLK_XIN, second + 1), seq=5)
    assert not receive(qtest)[3] & FLAG_RESP_ACK


def test_unmuxed_clock_has_one_parent(qtest):
    """A clock that isn't a mux reports a single parent and has no parent to get."""
    send(qtest, MSG_GET_NUM_CLOCK_PARENTS, clock_request(DEV_MAIN_UART0, 0))
    _, _, _, flags, payload = receive(qtest)
    assert flags & FLAG_RESP_ACK and payload[0] == 1

    send(qtest, MSG_GET_CLOCK_PARENT, clock_request(DEV_MAIN_UART0, 0), seq=2)
    assert not receive(qtest)[3] & FLAG_RESP_ACK
