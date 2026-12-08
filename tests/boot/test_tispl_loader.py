# SPDX-License-Identifier: MIT
"""The tispl= loader treats tispl.bin as untrusted (trust boundary TB1).

Malformed files must stop QEMU with an error before any guest code runs, never
crash it or load data outside MSRAM/DDR (doc/architecture.md, threat model).
"""

import re
import subprocess

import libfdt
import pytest

EXIT_TIMEOUT_S = 30


def edited_tispl(guest_dir, tmp_path, edit):
    """Write a copy of the test guest's tispl.bin changed by a function.

    @param guest_dir Directory with tispl.bin.
    @param tmp_path Temporary directory.
    @param edit Function taking a libfdt.Fdt (with free space) to change in place.
    @return Path of the changed file.
    """
    data = bytearray((guest_dir / "tispl.bin").read_bytes())
    fit = libfdt.Fdt(data)
    fit.resize(fit.totalsize() + 1024)
    edit(fit)
    path = tmp_path / "tispl.bin"
    path.write_bytes(fit.as_bytearray())
    return path


def set_atf_load_in_peripheral_space(fit):
    """Point TF-A's load address at the peripheral space.

    @param fit FIT to change.
    """
    fit.setprop_u32(fit.path_offset("/images/atf"), "load", 0x10000000)


def sign_tee(fit):
    """Replace OP-TEE's data by something that starts like a TI X.509 certificate.

    @param fit FIT to change.
    """
    fit.setprop(fit.path_offset("/images/tee"), "data", b"\x30\x82\x01\x00\x30\x82" + bytes(26))


def move_spl_data_outside_file(fit):
    """Make the SPL's data external, pointing past the end of the file.

    @param fit FIT to change.
    """
    node = fit.path_offset("/images/spl")
    fit.delprop(node, "data")
    fit.setprop_u32(node, "data-offset", 0x7FFFFFF0)
    fit.setprop_u32(node, "data-size", 0x100)


def run_qemu(qemu_binary, tispl):
    """Start am64x-bare with a tispl.bin and wait for QEMU to stop.

    @param qemu_binary Path to QEMU.
    @param tispl Path of tispl.bin.
    @return Completed process with its output.
    """
    command = [str(qemu_binary), "-M", f"am64x-bare,tispl={tispl}", "-m", "1G",
               "-display", "none", "-nodefaults"]
    return subprocess.run(command, capture_output=True, text=True, timeout=EXIT_TIMEOUT_S,
                          stdin=subprocess.DEVNULL, check=False)


@pytest.mark.parametrize("edit, message", [
    (set_atf_load_in_peripheral_space,
     r"image 'atf' \(0x[0-9a-f]+ bytes at 0x10000000\) is outside"),
    (sign_tee, r"image 'tee' is signed"),
    (move_spl_data_outside_file, r"image 'spl' data lies outside the file"),
])
def test_bad_image_is_refused(qemu_binary, guest_dir, tmp_path, edit, message):
    """A load outside memory, a signed image or data outside the file stops QEMU with an error."""
    result = run_qemu(qemu_binary, edited_tispl(guest_dir, tmp_path, edit))

    assert result.returncode == 1
    assert re.search(message, result.stderr)


@pytest.mark.parametrize("content", [
    pytest.param(lambda tispl: tispl[:4096], id="truncated"),
    pytest.param(lambda tispl: bytes(range(256)) * 16, id="not-a-fit"),
])
def test_invalid_file_is_refused(qemu_binary, guest_dir, tmp_path, content):
    """A truncated file or one that isn't a FIT stops QEMU with an error."""
    path = tmp_path / "tispl.bin"
    path.write_bytes(content((guest_dir / "tispl.bin").read_bytes()))
    result = run_qemu(qemu_binary, path)

    assert result.returncode == 1
    assert "not a valid FIT image" in result.stderr
