# SPDX-License-Identifier: MIT
"""Register-level tests of the secure proxy and the TIFS model (TI-SCI over thread 13/12)."""

import struct

SPROXY_DATA = 0x4D000000
SPROXY_RT = 0x4A600000
SPROXY_SCFG = 0x4A400000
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
DEVICE_SW_STATE_ON = 2
DEVICE_HW_STATE_ON = 1
DEV_MAIN_UART0 = 146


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
