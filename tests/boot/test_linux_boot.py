# SPDX-License-Identifier: MIT
"""AC-2: mainline Linux boots to a shell on am64x-bare by direct kernel boot."""

import re
import subprocess
import time

import pytest

BOOT_TIMEOUT_S = 120
COMMAND_TIMEOUT_S = 20
READY = "vam64x-guest: ready"


class Console:
    """Serial console of a booting QEMU, driven over stdin/stdout."""

    def __init__(self, process):
        """Wrap a running QEMU process.

        @param process QEMU started with the console on stdio.
        """
        self._process = process
        self.text = ""

    def wait_for(self, pattern, timeout_s):
        """Read console output until a regular expression matches.

        @param pattern Regular expression.
        @param timeout_s Seconds to wait.
        @return The match.
        @throws AssertionError If the pattern doesn't appear in time.
        """
        deadline = time.monotonic() + timeout_s
        regex = re.compile(pattern, re.DOTALL)

        while time.monotonic() < deadline:
            match = regex.search(self.text)

            if match:
                return match

            chunk = self._process.stdout.read1(4096).decode(errors="replace")

            if not chunk and self._process.poll() is not None:
                break

            self.text += chunk

        raise AssertionError(f"'{pattern}' not seen; console:\n{self.text}")

    def run(self, command):
        """Run a shell command in the guest and return its output.

        The output is bracketed by markers printed by the guest, because the
        console also echoes the typed command line.

        @param command Shell command.
        @return The command's output, with line endings normalised to newlines.
        """
        tag = time.monotonic_ns()
        line = f"echo START-{tag}; {command}; echo END-{tag}\n"
        self._process.stdin.write(line.encode())
        self._process.stdin.flush()
        match = self.wait_for(rf"\nSTART-{tag}\r?\n(.*?)\r?\nEND-{tag}", COMMAND_TIMEOUT_S)
        return match.group(1).replace("\r\n", "\n")


@pytest.fixture(scope="module")
def booted(qemu_binary, guest_dir, tmp_path_factory):
    """Boot the test guest once for all tests in this module.

    @param qemu_binary Path to QEMU.
    @param guest_dir Directory with Image, initramfs and DTB.
    @param tmp_path_factory Temporary directory factory.
    @return (Console, path of QEMU's log).
    """
    log = tmp_path_factory.mktemp("boot") / "qemu.log"
    command = [
        str(qemu_binary), "-machine", "am64x-bare", "-m", "1G",
        "-kernel", str(guest_dir / "Image"),
        "-initrd", str(guest_dir / "initramfs.cpio.gz"),
        "-dtb", str(guest_dir / "am64x-bare.dtb"),
        "-append", "console=ttyS2,115200n8 rdinit=/init",
        "-display", "none", "-nodefaults", "-serial", "stdio", "-monitor", "none",
        "-d", "unimp,guest_errors", "-D", str(log),
    ]
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
    console = Console(process)

    try:
        console.wait_for(READY, BOOT_TIMEOUT_S)
        yield console, log
    finally:
        process.kill()
        process.wait()


def test_shell_is_reached(booted):
    """The init script reports readiness and the shell runs commands."""
    console, _ = booted

    assert console.run("echo hello").strip() == "hello"


def test_both_a53_cores_are_online(booted):
    """The secondary A53 is started through PSCI."""
    console, _ = booted

    assert console.run("cat /sys/devices/system/cpu/online").strip() == "0-1"


def test_tisci_firmware_is_detected(booted):
    """Linux's TI-SCI driver talks to the TIFS model over the secure proxy."""
    console, _ = booted

    assert "virtual-am64x TIFS model" in console.run("dmesg | grep -i 'ABI'")


def test_console_runs_on_k3_uart_driver(booted):
    """MAIN UART0 is driven by the 8250_omap driver as ttyS2."""
    console, _ = booted

    assert "2800000.serial" in console.run("ls /sys/bus/platform/drivers/omap8250")
    assert "2800000.serial: ttyS2" in console.run("dmesg")


def test_no_unexpected_unmodeled_access(booted):
    """Booting doesn't touch blocks that aren't modeled (AC-2)."""
    _, log = booted

    unexpected = [line for line in log.read_text().splitlines() if "unimplemented" in line]

    assert unexpected == []
