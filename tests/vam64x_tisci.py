# SPDX-License-Identifier: MIT
"""TI-SCI client for register-level tests: sends requests through the secure proxy like a host.

Each host owns a transmit and a receive thread. Secure hosts (TF-A, OP-TEE)
put a 4-byte secure header (u16 checksum, u16 reserved) in front of every
message, both ways (TF-A drivers/ti/ti_sci/ti_sci_protocol.h).
"""

import struct

SPROXY_DATA = 0x4D000000
SPROXY_RT = 0x4A600000
SPROXY_SCFG = 0x4A400000
THREAD_STRIDE = 0x1000
MSG_WORDS = 15
SECURE_HEADER = b"\0" * 4

FLAG_ACK_ON_PROCESSED = 1 << 1
FLAG_RESP_ACK = 1 << 1


class TiSciHost:
    """One TI-SCI host: its ID, its threads and whether it is secure."""

    def __init__(self, host_id, tx_thread, rx_thread, secure):
        """Describe a host.

        @param host_id TI-SCI host ID.
        @param tx_thread Thread the host sends requests on.
        @param rx_thread Thread the host receives responses on.
        @param secure True if messages carry the secure header.
        """
        self.host_id = host_id
        self.tx_thread = tx_thread
        self.rx_thread = rx_thread
        self.secure = secure

    def send(self, qtest, msg_type, payload=b"", seq=1, host=None, flags=FLAG_ACK_ON_PROCESSED):
        """Write one request into the host's transmit thread.

        @param qtest Qtest client.
        @param msg_type TI-SCI message type.
        @param payload Bytes after the header.
        @param seq Sequence number.
        @param host Host ID in the header; the host's own by default.
        @param flags Header flags; by default, ask for a response.
        """
        host = self.host_id if host is None else host
        message = struct.pack("<HBBI", msg_type, host, seq, flags) + payload

        if self.secure:
            message = SECURE_HEADER + message

        message = message.ljust(MSG_WORDS * 4, b"\0")

        for index, (word,) in enumerate(struct.iter_unpack("<I", message)):
            qtest.writel(SPROXY_DATA + self.tx_thread * THREAD_STRIDE + 4 + index * 4, word)

    def pending(self, qtest):
        """Return how many responses wait in the host's receive thread.

        @param qtest Qtest client.
        @return Message count.
        """
        return qtest.readl(SPROXY_RT + self.rx_thread * THREAD_STRIDE) & 0xFF

    def receive(self, qtest):
        """Read one response from the host's receive thread.

        @param qtest Qtest client.
        @return (type, host, seq, flags, payload) of the response.
        """
        words = [qtest.readl(SPROXY_DATA + self.rx_thread * THREAD_STRIDE + 4 + i * 4)
                 for i in range(MSG_WORDS)]
        message = struct.pack(f"<{MSG_WORDS}I", *words)

        if self.secure:
            message = message[len(SECURE_HEADER):]

        msg_type, host, seq, flags = struct.unpack_from("<HBBI", message)
        return msg_type, host, seq, flags, message[8:]

    def request(self, qtest, msg_type, payload=b"", seq=1):
        """Send a request and read its response.

        @param qtest Qtest client.
        @param msg_type TI-SCI message type.
        @param payload Bytes after the header.
        @param seq Sequence number.
        @return (acked, payload) of the response.
        """
        self.send(qtest, msg_type, payload, seq)
        _, _, _, flags, response = self.receive(qtest)
        return bool(flags & FLAG_RESP_ACK), response


# Hosts on the AM64x A53 cluster (doc/architecture.md; TF-A, OP-TEE, k3-am64-main.dtsi).
TFA = TiSciHost(host_id=10, tx_thread=9, rx_thread=8, secure=True)
OPTEE = TiSciHost(host_id=11, tx_thread=11, rx_thread=10, secure=True)
NONSECURE_A53 = TiSciHost(host_id=12, tx_thread=13, rx_thread=12, secure=False)
