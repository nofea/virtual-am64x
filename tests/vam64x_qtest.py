# SPDX-License-Identifier: MIT
"""Minimal client for QEMU's qtest protocol (see qemu/system/qtest.c).

qtest lets a test read and write guest-physical memory and watch interrupt
lines without any guest software, so device models can be tested at the
register level.
"""

import socket
import subprocess
import tempfile
from pathlib import Path

TIMEOUT_S = 30


class QtestError(RuntimeError):
    """Raised when QEMU answers a qtest command with an error."""


class Qtest:
    """A QEMU process under qtest control."""

    def __init__(self, qemu, machine, extra_args=()):
        """Start QEMU in qtest mode and connect to it.

        @param qemu Path to qemu-system-aarch64.
        @param machine Machine name, for example ``am64x-bare``.
        @param extra_args Additional QEMU command-line arguments.
        @throws OSError If QEMU can't be started or doesn't connect.
        """
        self._dir = tempfile.TemporaryDirectory(prefix="vam64x-qtest-")
        socket_path = Path(self._dir.name) / "qtest.sock"
        self.log_path = Path(self._dir.name) / "qemu.log"

        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(str(socket_path))
        server.listen(1)
        server.settimeout(TIMEOUT_S)

        command = [
            str(qemu), "-machine", machine, "-accel", "qtest",
            "-qtest", f"unix:{socket_path}", "-display", "none", "-nodefaults",
            "-d", "unimp,guest_errors", "-D", str(self.log_path),
            *extra_args,
        ]
        self._process = subprocess.Popen(command, stdin=subprocess.DEVNULL)

        try:
            self._sock, _ = server.accept()
        finally:
            server.close()

        self._sock.settimeout(TIMEOUT_S)
        self._buffer = b""
        self._irq_levels = {}

    def close(self):
        """Stop QEMU and remove temporary files."""
        self._sock.close()
        self._process.terminate()
        self._process.wait(timeout=TIMEOUT_S)
        self._dir.cleanup()

    def has_exited(self, timeout_s):
        """Tell whether QEMU ends on its own, as after a guest power-off.

        @param timeout_s Seconds to wait.
        @return True if the process ended within the time.
        """
        try:
            self._process.wait(timeout=timeout_s)
        except subprocess.TimeoutExpired:
            return False

        return True

    def log(self):
        """Return QEMU's log (unimplemented accesses and guest errors) so far.

        @return Log text.
        """
        return self.log_path.read_text() if self.log_path.exists() else ""

    def _read_line(self):
        """Read one line from QEMU, recording asynchronous IRQ events.

        @return The next non-IRQ line, without the newline.
        """
        while True:
            while b"\n" not in self._buffer:
                chunk = self._sock.recv(4096)

                if not chunk:
                    raise QtestError("QEMU closed the qtest connection")

                self._buffer += chunk

            line, self._buffer = self._buffer.split(b"\n", 1)
            text = line.decode()

            if text.startswith("IRQ "):
                _, action, number = text.split()
                self._irq_levels[int(number)] = action == "raise"
                continue

            return text

    def command(self, text):
        """Send a command and return its reply arguments.

        @param text Command line without newline.
        @return Words after ``OK``.
        @throws QtestError If QEMU replies with anything but OK.
        """
        self._sock.sendall(text.encode() + b"\n")
        reply = self._read_line().split()

        if not reply or reply[0] != "OK":
            raise QtestError(f"'{text}' failed: {' '.join(reply)}")

        return reply[1:]

    def readl(self, address):
        """Read a 32-bit value from guest-physical memory.

        @param address Guest-physical address.
        @return The value.
        """
        return int(self.command(f"readl 0x{address:x}")[0], 16)

    def writel(self, address, value):
        """Write a 32-bit value to guest-physical memory.

        @param address Guest-physical address.
        @param value Value to write.
        """
        self.command(f"writel 0x{address:x} 0x{value:x}")

    def readw(self, address):
        """Read a 16-bit value from guest-physical memory.

        @param address Guest-physical address.
        @return The value.
        """
        return int(self.command(f"readw 0x{address:x}")[0], 16)

    def writew(self, address, value):
        """Write a 16-bit value to guest-physical memory.

        @param address Guest-physical address.
        @param value Value to write.
        """
        self.command(f"writew 0x{address:x} 0x{value:x}")

    def read_bytes(self, address, length):
        """Read a block of guest-physical memory.

        @param address Guest-physical address.
        @param length Number of bytes.
        @return The bytes.
        """
        return bytes.fromhex(self.command(f"read 0x{address:x} {length}")[0][2:])

    def write_bytes(self, address, data):
        """Write a block of guest-physical memory.

        @param address Guest-physical address.
        @param data Bytes to write.
        """
        self.command(f"write 0x{address:x} {len(data)} 0x{data.hex()}")

    def readb(self, address):
        """Read an 8-bit value from guest-physical memory.

        @param address Guest-physical address.
        @return The value.
        """
        return int(self.command(f"readb 0x{address:x}")[0], 16)

    def writeb(self, address, value):
        """Write an 8-bit value to guest-physical memory.

        @param address Guest-physical address.
        @param value Value to write.
        """
        self.command(f"writeb 0x{address:x} 0x{value:x}")

    def clock_step(self, nanoseconds):
        """Advance virtual time, running the timers that fall due.

        @param nanoseconds Time to advance.
        """
        self.command(f"clock_step {nanoseconds}")

    def intercept_irq_inputs(self, qom_path):
        """Report the input lines of a device (for example the GIC) to the test.

        @param qom_path QOM path of the device.
        """
        self.command(f"irq_intercept_in {qom_path}")

    def irq_is_raised(self, number):
        """Tell whether an intercepted line is high.

        Events are processed while waiting for command replies, so call this
        after a command that follows the event.

        @param number Input line number.
        @return True if the last event for the line raised it.
        """
        return self._irq_levels.get(number, False)
