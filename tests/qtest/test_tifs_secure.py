# SPDX-License-Identifier: MIT
"""Register-level tests of the TIFS services used by TF-A and OP-TEE: the secure hosts.

TF-A (host 10) starts and stops A53 cores through the processor messages and
powers the system off; OP-TEE (host 11) claims SA2UL firewall regions and reads
its hardware unique key (doc/architecture.md, TIFS model).
"""

import hashlib
import hmac
import struct

import pytest

from vam64x_qtest import Qtest
from vam64x_tisci import NONSECURE_A53, OPTEE, TFA

MSG_VERSION = 0x0002
MSG_SET_DEVICE_STATE = 0x0200
MSG_GET_DEVICE_STATE = 0x0201
MSG_FWL_SET = 0x9000
MSG_FWL_GET = 0x9001
MSG_FWL_CHANGE_OWNER = 0x9002
MSG_SA2UL_GET_DKEK = 0x9029
MSG_READ_SWREV = 0x9033
MSG_READ_KEYCNT_KEYREV = 0x9034
MSG_PROC_REQUEST = 0xC000
MSG_PROC_RELEASE = 0xC001
MSG_PROC_HANDOVER = 0xC005
MSG_SET_PROC_BOOT_CONFIG = 0xC100
MSG_SET_PROC_BOOT_CTRL = 0xC101
MSG_PROC_AUTH_BOOT_IMAGE = 0xC120
MSG_GET_PROC_BOOT_STATUS = 0xC400

DEVICE_SW_STATE_AUTO_OFF = 0
DEVICE_SW_STATE_ON = 2

# A53 core 1 as TI-SCI processor and device; the board power device (TF-A lite board_def.h).
PROC_A53_1 = 33
DEV_A53_1 = 136
DEV_BOARD = 157
PROC_STATUS_WFI = 0x2

# SA2UL firewall and its TRNG region (OP-TEE plat-k3 platform_config.h).
FWL_SA2UL = 35
FWL_REGION_TRNG = 3

DKEK_MODEL_KEY = b"virtual-am64x TIFS model DKEK"
DKEK_LABEL_AND_CONTEXT_MAX = 41


def dkek_request(label, context, instance=0):
    """Build a SA2UL_GET_DKEK payload.

    @param label KDF label.
    @param context KDF context.
    @param instance SA2UL instance.
    @return Payload bytes.
    """
    data = (label + context).ljust(DKEK_LABEL_AND_CONTEXT_MAX, b"\0")
    return struct.pack("<BBB", instance, len(label), len(context)) + data


def boot_status(qtest, host, proc_id):
    """Read a processor's boot status.

    @param qtest Qtest client.
    @param host Requesting host.
    @param proc_id TI-SCI processor ID.
    @return (boot vector, config flags, control flags, status flags).
    """
    acked, payload = host.request(qtest, MSG_GET_PROC_BOOT_STATUS, struct.pack("<B", proc_id))
    assert acked
    proc, low, high, config, control, status = struct.unpack_from("<BIIIII", payload)
    assert proc == proc_id
    return (high << 32) | low, config, control, status


def test_secure_host_version_uses_secure_header(qtest):
    """TF-A's messages and the responses carry the secure header in front of the TI-SCI header."""
    TFA.send(qtest, MSG_VERSION, seq=3)
    msg_type, host, seq, flags, payload = TFA.receive(qtest)

    assert (msg_type, host, seq) == (MSG_VERSION, TFA.host_id, 3)
    assert flags & 0x2
    assert payload[:32].rstrip(b"\0") == b"virtual-am64x TIFS model"


def test_host_id_must_match_its_thread(qtest):
    """A request on TF-A's thread with OP-TEE's host ID is refused."""
    TFA.send(qtest, MSG_VERSION, host=OPTEE.host_id)
    _, _, _, flags, _ = TFA.receive(qtest)

    assert not flags & 0x2


def test_processor_ownership(qtest):
    """A processor belongs to the host that requested it until released or handed over."""
    proc = struct.pack("<B", PROC_A53_1)

    assert TFA.request(qtest, MSG_PROC_REQUEST, proc)[0]
    assert not OPTEE.request(qtest, MSG_PROC_REQUEST, proc)[0]
    assert not OPTEE.request(qtest, MSG_PROC_RELEASE, proc)[0]

    assert TFA.request(qtest, MSG_PROC_HANDOVER,
                       struct.pack("<BB", PROC_A53_1, NONSECURE_A53.host_id))[0]
    assert not TFA.request(qtest, MSG_PROC_RELEASE, proc)[0]
    assert NONSECURE_A53.request(qtest, MSG_PROC_RELEASE, proc)[0]
    assert OPTEE.request(qtest, MSG_PROC_REQUEST, proc)[0]


def test_boot_configuration_needs_ownership_and_reads_back(qtest):
    """Only the owner sets the boot vector and flags; GET_PROC_BOOT_STATUS reports them."""
    config = struct.pack("<BIIII", PROC_A53_1, 0x701C0000, 0x1, 0x3, 0x0)

    assert not TFA.request(qtest, MSG_SET_PROC_BOOT_CONFIG, config)[0]
    assert TFA.request(qtest, MSG_PROC_REQUEST, struct.pack("<B", PROC_A53_1))[0]
    assert TFA.request(qtest, MSG_SET_PROC_BOOT_CONFIG, config)[0]
    assert TFA.request(qtest, MSG_SET_PROC_BOOT_CTRL,
                       struct.pack("<BII", PROC_A53_1, 0x101, 0x1))[0]

    vector, config_flags, control_flags, status = boot_status(qtest, TFA, PROC_A53_1)

    assert vector == 0x1_701C0000
    assert config_flags == 0x3
    assert control_flags == 0x100
    assert status & PROC_STATUS_WFI


def test_core_starts_with_its_device_and_stops_only_in_wfi(qtest):
    """Switching core 1's device on starts it at the boot vector. Switched off, it keeps running
    until it halts in WFI, as TIFS waits for it; under qtest it never executes, so it stays on.
    The whole off/on cycle runs in the boot tests (CPU hotplug)."""
    assert TFA.request(qtest, MSG_PROC_REQUEST, struct.pack("<B", PROC_A53_1))[0]
    assert TFA.request(qtest, MSG_SET_PROC_BOOT_CONFIG,
                       struct.pack("<BIIII", PROC_A53_1, 0x701C0000, 0, 0, 0))[0]

    assert TFA.request(qtest, MSG_SET_DEVICE_STATE,
                       struct.pack("<IIB", DEV_A53_1, 0, DEVICE_SW_STATE_ON))[0]
    assert not boot_status(qtest, TFA, PROC_A53_1)[3] & PROC_STATUS_WFI

    assert TFA.request(qtest, MSG_SET_DEVICE_STATE,
                       struct.pack("<IIB", DEV_A53_1, 0, DEVICE_SW_STATE_AUTO_OFF))[0]
    qtest.clock_step(1_000_000)

    assert not boot_status(qtest, TFA, PROC_A53_1)[3] & PROC_STATUS_WFI


def test_unknown_processor_is_refused(qtest):
    """Processor IDs that aren't A53 cores are NAKed."""
    assert not TFA.request(qtest, MSG_PROC_REQUEST, struct.pack("<B", 99))[0]


def test_image_authentication_is_not_offered(qtest):
    """PROC_AUTH_BOOT_IMAGE (signed images) comes with the R5 boot chain; until then it is NAKed."""
    assert not NONSECURE_A53.request(qtest, MSG_PROC_AUTH_BOOT_IMAGE, b"\0" * 8)[0]
    assert "unsupported TI-SCI message 0xc120" in qtest.log()


def test_releasing_board_device_powers_off(qemu_binary):
    """TF-A's SYSTEM_OFF releases the board device; the model powers the system off."""
    client = Qtest(qemu_binary, "am64x-bare")

    try:
        TFA.send(client, MSG_SET_DEVICE_STATE,
                 struct.pack("<IIB", DEV_BOARD, 0, DEVICE_SW_STATE_AUTO_OFF), flags=0)
        assert client.has_exited(timeout_s=10)
    finally:
        client.close()


def test_firewall_region_claim_program_and_read_back(qtest):
    """OP-TEE claims the TRNG firewall region, programs it and reads the settings back."""
    acked, owner_info = OPTEE.request(qtest, MSG_FWL_CHANGE_OWNER,
                                      struct.pack("<HHB", FWL_SA2UL, FWL_REGION_TRNG,
                                                  OPTEE.host_id))
    assert acked
    assert struct.unpack_from("<HHB", owner_info) == (FWL_SA2UL, FWL_REGION_TRNG, OPTEE.host_id)

    settings = struct.pack("<II3IQQ", 2, 0x0A, 0x100FF, 0xCA_FFFF, 0, 0x40910000, 0x40910FFF)
    request = struct.pack("<HH", FWL_SA2UL, FWL_REGION_TRNG) + settings

    assert not TFA.request(qtest, MSG_FWL_SET, request)[0]
    assert OPTEE.request(qtest, MSG_FWL_SET, request)[0]

    acked, payload = OPTEE.request(qtest, MSG_FWL_GET,
                                   struct.pack("<HHI", FWL_SA2UL, FWL_REGION_TRNG, 3))
    assert acked
    assert payload[:4 + len(settings)] == request


@pytest.mark.parametrize("firewall, region, permissions", [
    (99, 0, 1),
    (FWL_SA2UL, 4, 1),
    (FWL_SA2UL, 0, 4),
])
def test_bad_firewall_requests_are_refused(qtest, firewall, region, permissions):
    """Unknown firewalls and regions, and more than three permission slots, are NAKed."""
    assert OPTEE.request(qtest, MSG_FWL_CHANGE_OWNER, struct.pack("<HHB", FWL_SA2UL, 0,
                                                                   OPTEE.host_id))[0]
    request = struct.pack("<HHII3IQQ", firewall, region, permissions, 0, 0, 0, 0, 0, 0)

    assert not OPTEE.request(qtest, MSG_FWL_SET, request)[0]


def test_dkek_is_derived_from_label_and_context(qtest):
    """The derived key is HMAC-SHA256 under the model key; it depends on label and context."""
    acked, payload = OPTEE.request(qtest, MSG_SA2UL_GET_DKEK, dkek_request(b"DKEK", b"OP-TEE"))
    expected = hmac.new(DKEK_MODEL_KEY, bytes([4, 6]) + b"DKEKOP-TEE", hashlib.sha256).digest()

    assert acked
    assert payload[:32] == expected

    _, other = OPTEE.request(qtest, MSG_SA2UL_GET_DKEK, dkek_request(b"DKEK", b"other"))
    assert other[:32] != expected


@pytest.mark.parametrize("payload", [
    dkek_request(b"DKEK", b"OP-TEE", instance=1),
    struct.pack("<BBB", 0, 30, 30) + b"\0" * DKEK_LABEL_AND_CONTEXT_MAX,
])
def test_bad_dkek_requests_are_refused(qtest, payload):
    """A second SA2UL instance and label plus context over 41 bytes are NAKed."""
    assert not OPTEE.request(qtest, MSG_SA2UL_GET_DKEK, payload)[0]


def test_otp_revisions_are_zero(qtest):
    """No board-configuration revision or customer keys are programmed."""
    acked, payload = OPTEE.request(qtest, MSG_READ_SWREV, struct.pack("<B", 2))
    assert acked
    assert struct.unpack_from("<I", payload) == (0,)

    acked, payload = OPTEE.request(qtest, MSG_READ_KEYCNT_KEYREV)
    assert acked
    assert struct.unpack_from("<II", payload) == (0, 0)
