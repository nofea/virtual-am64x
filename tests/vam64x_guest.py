# SPDX-License-Identifier: MIT
"""Boot-test helpers: run am64x-bare with the guest console on stdio and drive the console."""

import re
import select
import subprocess
import time

COMMAND_TIMEOUT_S = 20

# Shell prompt of root on the test rootfs (BusyBox ash in /root).
SHELL_PROMPT = r"~ # "

# -drive if=sd,index=N of each storage device on am64x-bare.
EMMC_SLOT = 0
SD_SLOT = 1

# BOOTMODE pins: primary boot from the SD card (MMCSD1) or the eMMC (MMCSD0)
# (U-Boot arch/arm/mach-k3/include/mach/am64_hardware.h, am64x/boot.c).
BOOT_MODE_SD = 0x0240
BOOT_MODE_EMMC = 0x0048

# Stub accesses that reference software makes to registers left unmodeled on purpose.
EXPECTED_UNMODELED_ACCESSES = (
    # Linux sdhci_am654 reads the CQHCI version; the command queueing engine isn't modeled.
    re.compile(r"sdhci[01]\.0: unimplemented device read  \(size 4, offset 0x200\)"),
    # The A53 SPL's board file (stock EVM, board/ti/am64x/evm.c spl_board_init()) sets the
    # USB0 PHY core voltage in CTRLMMR_USB0_PHY_CTRL; USB isn't modeled.
    re.compile(r"ctrl_mmr0: unimplemented register (read|write) \(offset 0x4008"),
    # The A53 SPL's libfdt is built assuming a valid devicetree (ASSUME_VALID_DTB): when
    # fdtdec_setup_memory_banksize() walks past the last memory node, fdt_next_tag() reads the
    # word at address 0 through a NULL pointer. Harmless; happens twice per SPL run.
    re.compile(r"am64x-peripheral-space: unimplemented device read  \(size 4, offset 0x00000000\)"),
)


class Console:
    """Serial console of a running QEMU, driven over stdin/stdout.

    Like expect, each wait consumes the output up to its match, so a later wait
    only sees what the guest printed after it.
    """

    def __init__(self, process):
        """Wrap a running QEMU process.

        @param process QEMU started with the console on stdio.
        """
        self._process = process
        self._position = 0
        self.text = ""

    def wait_for(self, pattern, timeout_s):
        """Read console output until a regular expression matches after the previous match.

        @param pattern Regular expression.
        @param timeout_s Seconds to wait.
        @return The match.
        @throws AssertionError If the pattern doesn't appear in time.
        """
        deadline = time.monotonic() + timeout_s
        regex = re.compile(pattern, re.DOTALL)

        while time.monotonic() < deadline:
            match = regex.search(self.text, self._position)

            if match:
                self._position = match.end()
                return match

            # Wait for output only until the deadline: a silent guest must not block the test.
            remaining = max(0.0, deadline - time.monotonic())
            readable, _, _ = select.select([self._process.stdout], [], [], remaining)

            if not readable:
                continue

            chunk = self._process.stdout.read1(4096).decode(errors="replace")

            if not chunk and self._process.poll() is not None:
                break

            self.text += chunk

        raise AssertionError(f"'{pattern}' not seen; console:\n{self.text}")

    def send(self, line):
        """Type a line on the console.

        @param line Text without the newline.
        """
        self._process.stdin.write(line.encode() + b"\n")
        self._process.stdin.flush()

    def run(self, command, timeout_s=COMMAND_TIMEOUT_S):
        """Run a command in the guest's shell (Linux or U-Boot) and return its output.

        The output is bracketed by markers printed by the guest, because the
        console also echoes the typed command line.

        @param command Shell command.
        @param timeout_s Seconds the command may take.
        @return The command's output, with line endings normalised to newlines.
        """
        tag = time.monotonic_ns()
        self.send(f"echo START-{tag}; {command}; echo END-{tag}")
        match = self.wait_for(rf"\nSTART-{tag}\r?\n(.*?)END-{tag}", timeout_s)
        output = match.group(1).replace("\r\n", "\n")

        # END starts a line of its own, so non-empty output ends with that line's newline.
        return output.removesuffix("\n")


class Guest:
    """An am64x-bare QEMU process with its console on stdio, used as a context manager."""

    def __init__(self, qemu, machine, args, log_path):
        """Start QEMU.

        @param qemu Path to qemu-system-aarch64.
        @param machine Machine option, for example ``am64x-bare,bl33=u-boot.bin``.
        @param args Further QEMU arguments (images, drives).
        @param log_path File for QEMU's unimplemented-access and guest-error log.
        """
        command = [
            str(qemu), "-machine", machine, "-m", "1G",
            "-display", "none", "-nodefaults", "-serial", "stdio", "-monitor", "none",
            "-d", "unimp,guest_errors", "-D", str(log_path), *args,
        ]
        self._process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                         stderr=subprocess.STDOUT)
        self.log_path = log_path
        self.console = Console(self._process)

    def __enter__(self):
        """Return the running guest.

        @return This guest.
        """
        return self

    def __exit__(self, *exc):
        """Stop QEMU, as when power is removed.

        @param exc Exception details, unused.
        """
        self.close()

    def close(self):
        """Stop QEMU and wait for it; image writes already made stay in their files."""
        self._process.kill()
        self._process.wait()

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

    def unexpected_unmodeled_accesses(self):
        """Return the stub accesses that aren't listed as expected.

        @return Log lines of unexpected accesses to unmodeled registers.
        """
        lines = self.log_path.read_text().splitlines() if self.log_path.exists() else []
        return [line for line in lines
                if "unimplemented" in line
                and not any(regex.search(line) for regex in EXPECTED_UNMODELED_ACCESSES)]


def drive(path, slot):
    """Return the QEMU arguments that attach an image to a storage slot.

    @param path Raw image file.
    @param slot EMMC_SLOT or SD_SLOT.
    @return Argument list.
    """
    return ["-drive", f"if=sd,index={slot},format=raw,file={path}"]


def uboot_machine(guest_dir):
    """Return the machine option that starts U-Boot proper from the test guest.

    @param guest_dir Directory with u-boot.bin.
    @return Machine option.
    """
    return f"am64x-bare,bl33={guest_dir / 'u-boot.bin'}"


def tispl_machine(guest_dir, boot_mode):
    """Return the machine option that starts the A53 cluster from tispl.bin, as the R5 SPL does.

    @param guest_dir Directory with tispl.bin.
    @param boot_mode BOOT_MODE_SD or BOOT_MODE_EMMC: where the A53 SPL finds u-boot.img.
    @return Machine option.
    """
    return f"am64x-bare,tispl={guest_dir / 'tispl.bin'},boot-mode={boot_mode}"


def device_type(name):
    """Return the QEMU arguments that select the SoC's device type.

    @param name "hs-fs" or "gp".
    @return Argument list.
    """
    return ["-global", f"ti-am64x.device-type={name}"]


def log_in(console, timeout_s):
    """Wait for the login prompt and log in as root.

    @param console Guest console.
    @param timeout_s Seconds the boot may take.
    """
    console.wait_for(r"login: ", timeout_s)
    console.send("root")
    console.wait_for(SHELL_PROMPT, COMMAND_TIMEOUT_S)


def stop_autoboot(console, timeout_s):
    """Interrupt U-Boot's autoboot countdown and wait for its prompt.

    @param console Guest console.
    @param timeout_s Seconds U-Boot may take to reach the countdown.
    """
    console.wait_for("Hit any key to stop autoboot", timeout_s)
    console.send("")
    console.wait_for(r"=> ", COMMAND_TIMEOUT_S)
