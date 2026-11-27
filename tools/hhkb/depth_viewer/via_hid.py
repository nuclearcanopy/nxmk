"""Minimal VIA raw HID transport for the HHKB (0xCAFE:0x4014)."""
from __future__ import annotations

import hid

from stream_decode import MAGIC, decode_frame

DMK_VID = 0xCAFE
DMK_PID = 0x4014
VIA_USAGE_PAGE = 0xFF60
VIA_USAGE = 0x61

REPORT_SIZE = 64
IN_REPORT_SIZE = 32
CMD_SET = 0x07
CMD_GET = 0x08
CHANNEL = 0x00


def find_via_device(devices=None):
    """Return the VIA interface of the keyboard, or None."""
    if devices is None:
        devices = hid.enumerate(DMK_VID, DMK_PID)
    for d in devices:
        if d.get("usage_page") == VIA_USAGE_PAGE and d.get("usage") == VIA_USAGE:
            return d
    # The hidapi libusb backend reports usage_page 0 for every interface.
    # The VIA/raw HID interface is interface 1 (hidraw1 on this host).
    for d in devices:
        if d.get("usage_page", 0) == 0 and d.get("interface_number") == 1:
            return d
    return None


def open_via():
    """Open the VIA interface and return a hid device handle."""
    info = find_via_device()
    if info is None:
        raise RuntimeError("HHKB VIA raw HID interface (CAFE:4014) not found")
    handle = hid.device()
    handle.open_path(info["path"])
    handle.set_nonblocking(False)
    return handle


def read_dispatch(handle, timeout_ms=1000):
    """Read one IN report: byte 0 0xA5 is a depth stream frame (Sample),
    anything else is a VIA response echo (bytes)."""
    data = bytes(handle.read(IN_REPORT_SIZE, timeout_ms))
    if data and data[0] == MAGIC:
        return decode_frame(data)
    return data


def _exchange(handle, command, value_id, value=0, timeout_ms=1000):
    request = bytes([command, CHANNEL, value_id, value])
    packet = request + b"\x00" * (REPORT_SIZE - len(request))
    written = handle.write(b"\x00" + packet)
    if written not in (len(packet), len(packet) + 1):
        raise RuntimeError(f"short HID write: {written} bytes")
    response = read_dispatch(handle, timeout_ms)
    while not isinstance(response, (bytes, bytearray)):
        # A depth stream frame (or a corrupt one) shares the IN endpoint;
        # skip it, the VIA echo is still owed.
        response = read_dispatch(handle, timeout_ms)
    if len(response) < 4:
        raise RuntimeError(f"short HID read: {len(response)} bytes")
    if response[0:3] != request[0:3]:
        raise RuntimeError(
            f"HID echo mismatch: sent {request[0:3].hex()} got {response[0:3].hex()}"
        )
    return response


def get(handle, value_id, timeout_ms=1000):
    """GET a byte value from VIA channel 0."""
    return _exchange(handle, CMD_GET, value_id, 0, timeout_ms)[3]


def get_str(handle, value_id, timeout_ms=1000):
    """GET a C string (bytes 3..30 of the response)."""
    response = _exchange(handle, CMD_GET, value_id, 0, timeout_ms)
    raw = response[3:31]
    return raw.split(b"\x00", 1)[0].decode("utf-8", "replace")


def set(handle, value_id, value, timeout_ms=1000):
    """SET a byte value on VIA channel 0."""
    _exchange(handle, CMD_SET, value_id, value & 0xFF, timeout_ms)
