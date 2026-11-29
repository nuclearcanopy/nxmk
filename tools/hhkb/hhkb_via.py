#!/usr/bin/env python3
"""VIA raw HID and debug console access for the nxmk HHKB (0xCAFE:0x4014).

Library module, not a script. Import it from the tools in this directory.
Framing facts (this host, hidapi libusb backend):

- hidapi reports usage_page 0 for every interface, so select by
  interface_number: 1 = VIA raw HID, 2 = console/debug HID. Opening a
  device needs root (libusb backend).
- VIA request: 64-byte OUT report [0x07 SET / 0x08 GET, channel 0, id,
  value], written with a leading 0x00 report-id byte.
- VIA response: 32-byte IN report, value at byte 3, strings at bytes
  3..30 (NUL padded). A rejected command answers 0xFF in byte 0.
- Console: 32-byte zero-padded ASCII reports, at most one report per
  USB report-complete callback, so long lines span reports and drain
  slowly. Never assume a line arrives whole.

hid is imported lazily so every module here imports (and tests) on a
machine with no keyboard and no hidapi.
"""

from __future__ import annotations

import re
import time

DMK_VID = 0xCAFE
DMK_PID = 0x4014
VIA_USAGE_PAGE = 0xFF60
VIA_USAGE = 0x61

VIA_INTERFACE = 1
CONSOLE_INTERFACE = 2

OUT_REPORT_SIZE = 64
IN_REPORT_SIZE = 32
CMD_SET = 0x07
CMD_GET = 0x08
CHANNEL = 0

# VIA value ids used by the flash tooling (channel 0).
ID_ACTUATION = 1
ID_SCAN_RATE = 13
ID_TOPRE_FEED = 19
ID_KEY = 20
ID_RAW = 21
ID_TRAVEL = 22
ID_VIA_DIAG = 23
ID_RATE_DIAG = 24
ID_CAL_DIAG = 25
ID_VERSION = 28
ID_USB_DIAG = 62
ID_EEPROM_DIAG = 67
ID_ARM_RESET = 37
ID_BANK1_EXECUTE = 64

DIAG_FLAG_IDS = (ID_TOPRE_FEED, ID_VIA_DIAG, ID_RATE_DIAG,
                 ID_CAL_DIAG, ID_USB_DIAG, ID_EEPROM_DIAG)


class HHKBError(RuntimeError):
    """Base error for the HHKB host tooling."""


class DeviceNotFound(HHKBError):
    """No matching HHKB HID interface is present."""


class ViaRejected(HHKBError):
    """The firmware rejected a VIA value command."""


def hid_backend_name(hid_module=None):
    """Which hidapi backend is in use: 'hidraw', 'libusb' or 'injected'."""
    module = _hid(hid_module)
    if hid_module is not None:
        return "injected"
    return "hidraw" if getattr(module, "__name__", "") == "hidraw" else "libusb"


def _hid(hid_module=None):
    """The hidapi module, preferring the backend that does not need root.

    The hidapi package ships two extensions: `hidraw`, built against
    libhidapi-hidraw, which reaches the keyboard through the logind ACL
    on /dev/hidrawN as the seat user; and `hid`, built against
    libhidapi-libusb, which needs /dev/bus/usb and therefore root. Both
    expose the same API, so prefer hidraw and keep hid as the fallback
    for hosts that only ship it.

    One behavioural difference to know: the libusb backend reports
    usage_page 0 for every interface on this host, which is why the
    tools select by interface_number. The hidraw backend reports real
    usage pages, and interface_number stays correct on both.
    """
    if hid_module is not None:
        return hid_module
    try:
        import hidraw
        return hidraw
    except ImportError:
        pass
    try:
        import hid
    except ImportError as error:
        raise HHKBError(
            "the 'hidapi' package is required; run under the pinned interpreter:\n"
            "  PY=$(nix shell --impure --expr 'let pkgs = import (builtins.getFlake "
            "\"nixpkgs\") {}; in pkgs.python3.withPackages (p: [ p.hidapi ])' -c which python3)"
        ) from error
    return hid


def list_interfaces(hid_module=None):
    """All HID interfaces of the keyboard, as hid.enumerate dicts."""
    return _hid(hid_module).enumerate(DMK_VID, DMK_PID)


CONSOLE_USAGE_PAGE = 0xFF31
CONSOLE_USAGE = 0x74

# interface_number -> (usage_page, usage) from usb_descriptors.c.
_INTERFACE_USAGE = {
    VIA_INTERFACE: (VIA_USAGE_PAGE, VIA_USAGE),
    CONSOLE_INTERFACE: (CONSOLE_USAGE_PAGE, CONSOLE_USAGE),
}


def find_interface(interface_number, hid_module=None):
    """Find one keyboard interface by interface_number.

    The usage_page/usage match wins when the backend reports it; the
    libusb backend on this host reports 0 for every interface, so fall
    back to interface_number.
    """
    want_page, want_usage = _INTERFACE_USAGE[interface_number]
    interfaces = list_interfaces(hid_module)
    for info in interfaces:
        if info.get("usage_page") == want_page and info.get("usage") == want_usage:
            return info
    for info in interfaces:
        if info.get("usage_page", 0) == 0 and info.get("interface_number") == interface_number:
            return info
    raise DeviceNotFound(
        f"HHKB (0x{DMK_VID:04X}:0x{DMK_PID:04X}) interface_number {interface_number} "
        f"not found; is the keyboard plugged in and running nxmk? "
        f"Opening needs root (libusb backend)."
    )


def find_via_interface(hid_module=None):
    """The VIA raw HID interface (interface_number 1)."""
    return find_interface(VIA_INTERFACE, hid_module)


def find_console_interface(hid_module=None):
    """The debug console HID interface (interface_number 2)."""
    return find_interface(CONSOLE_INTERFACE, hid_module)


def open_interface(info, hid_module=None):
    """Open one interface dict and return a blocking hid.device handle."""
    handle = _hid(hid_module).device()
    try:
        handle.open_path(info["path"])
    except (IOError, OSError, ValueError) as error:
        raise HHKBError(
            f"cannot open HID interface {info.get('interface_number')}: {error} "
            f"(needs root, libusb backend)"
        ) from error
    handle.set_nonblocking(False)
    return handle


def open_via(hid_module=None):
    """Open the VIA raw HID interface."""
    return open_interface(find_via_interface(hid_module), hid_module)


def open_console(hid_module=None):
    """Open the debug console HID interface."""
    return open_interface(find_console_interface(hid_module), hid_module)


class ViaDevice:
    """VIA channel-0 value commands over one open raw HID handle.

    Accepts any object with write(bytes) and read(max, timeout_ms), so
    tests can inject a scripted fake instead of a real hid device.
    """

    def __init__(self, handle):
        self.handle = handle

    def close(self):
        try:
            self.handle.close()
        except Exception:
            pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _exchange(self, command, value_id, value=0, timeout_ms=1000):
        request = bytes([command, CHANNEL, value_id, value & 0xFF])
        packet = request + b"\x00" * (OUT_REPORT_SIZE - len(request))
        written = self.handle.write(b"\x00" + packet)
        if written not in (len(packet), len(packet) + 1):
            raise HHKBError(f"short HID write: {written} bytes")
        response = bytes(self.handle.read(IN_REPORT_SIZE, timeout_ms))
        if not response:
            raise HHKBError(
                f"timeout waiting for VIA echo of id {value_id} ({timeout_ms} ms)"
            )
        if response[0] == 0xFF:
            raise ViaRejected(f"firmware rejected VIA command for id {value_id}")
        if response[0:3] != request[0:3]:
            raise HHKBError(
                f"VIA echo mismatch: sent {request[0:3].hex()} got {response[0:3].hex()}"
            )
        return response

    def get(self, value_id, timeout_ms=1000):
        """GET one byte value from VIA channel 0."""
        return self._exchange(CMD_GET, value_id, 0, timeout_ms)[3]

    def set(self, value_id, value, timeout_ms=1000):
        """SET one byte value on VIA channel 0."""
        self._exchange(CMD_SET, value_id, value, timeout_ms)

    def get_str(self, value_id, timeout_ms=1000):
        """GET a C string (response bytes 3..30, NUL padded)."""
        response = self._exchange(CMD_GET, value_id, 0, timeout_ms)
        raw = response[3:31].split(b"\x00", 1)[0]
        return raw.decode("utf-8", "replace")

    def set_str(self, value_id, text, timeout_ms=1000):
        """SET a string (request bytes 3..30, NUL padded)."""
        raw = text.encode("utf-8")[:28]
        request = bytes([CMD_SET, CHANNEL, value_id]) + raw
        packet = request + b"\x00" * (OUT_REPORT_SIZE - len(request))
        written = self.handle.write(b"\x00" + packet)
        if written not in (len(packet), len(packet) + 1):
            raise HHKBError(f"short HID write: {written} bytes")


class ConsoleReader:
    """Timestamped reads from an open console HID handle.

    Accepts any handle with read(max, timeout_ms), like ViaDevice.
    """

    def __init__(self, handle, clock=None):
        self.handle = handle
        self.clock = clock if clock is not None else SYSTEM_CLOCK

    def read_report(self, timeout_ms=250):
        """One 32-byte console report as (wall, mono, report), or None."""
        report = self.handle.read(IN_REPORT_SIZE, timeout_ms)
        if not report:
            return None
        return self.clock.wall(), self.clock.mono(), bytes(report)


class Clock:
    """Wall clock for logs plus monotonic clock for intervals."""

    def wall(self):
        return time.time()

    def mono(self):
        return time.monotonic()


SYSTEM_CLOCK = Clock()


class LineAssembler:
    """Turn zero-padded console reports into timestamped text lines.

    feed() must be called with every report in arrival order; a report's
    payload is its bytes up to the first NUL. Lines may span any number
    of reports. Completed lines carry the timestamp of the report that
    completed them, which is what arrival intervals are measured from.
    """

    def __init__(self):
        self._buffer = bytearray()

    def feed(self, timestamp, report):
        """Consume one report; return [(timestamp, text)] for finished lines."""
        chunk = bytes(report).split(b"\x00", 1)[0]
        self._buffer.extend(chunk)
        done = []
        while True:
            match = re.search(b"[\r\n]+", self._buffer)
            if match is None:
                break
            raw = bytes(self._buffer[:match.start()])
            del self._buffer[:match.end()]
            done.append((timestamp, raw.decode("utf-8", "replace")))
        return done

    def flush(self):
        """Return the trailing partial line (timestamp None), or None."""
        if not self._buffer:
            return None
        text = bytes(self._buffer).decode("utf-8", "replace")
        self._buffer.clear()
        return text


def arm_bank1(via):
    """Arm (37=1) then execute the stock Bank 1 transition (64=1).

    The keyboard restarts into the PFU Bank 1 firmware on 64=1, so the
    echo of that last command may never arrive; a timeout there is not
    an error. Returns the list of steps actually performed.
    """
    via.set(ID_ARM_RESET, 1)
    try:
        via.set(ID_BANK1_EXECUTE, 1)
        return "arm 37=1", "execute 64=1"
    except HHKBError:
        return "arm 37=1", "execute 64=1 (no echo: device reset)"


def read_version(via, timeout_ms=1000):
    """Read the firmware version string (id 28)."""
    return via.get_str(ID_VERSION, timeout_ms)
