# SPDX-License-Identifier: MIT
"""Shared pytest fixtures: paths to the QEMU build and the test guest."""

import os
from pathlib import Path

import pytest

from vam64x_qtest import Qtest

REPO = Path(__file__).resolve().parent.parent


@pytest.fixture(scope="session")
def qemu_binary():
    """Path to the qemu-system-aarch64 built with the AM64x models.

    @return Path to the binary.
    """
    path = REPO / os.environ.get("VAM64X_QEMU", "build/qemu/qemu-system-aarch64")

    if not path.is_file():
        pytest.fail(f"QEMU binary not found at {path}; run 'make build'")

    return path


@pytest.fixture(scope="session")
def guest_dir():
    """Directory with the test guest's Image, initramfs and devicetree.

    @return Path to the directory.
    """
    path = REPO / os.environ.get("VAM64X_GUEST", "build/guest")

    if not (path / "Image").is_file():
        pytest.fail(f"test guest not found in {path}; run 'make guest'")

    return path


@pytest.fixture
def qtest(qemu_binary):
    """An am64x-bare machine under qtest control.

    @param qemu_binary Path to QEMU.
    @return Connected Qtest client; QEMU is stopped after the test.
    """
    client = Qtest(qemu_binary, "am64x-bare")
    yield client
    client.close()
