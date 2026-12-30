#!/usr/bin/env python3
"""VIA and console access over /dev/hidraw, with no hidapi and no root.

Why this exists: `hhkb_via.py` uses hidapi, which on this host is built
against libusb and therefore needs /dev/bus/usb, i.e. root. Every
measurement then costs an askpass prompt, and separate sudo calls
re-prompt and race the USB re-enumeration. The kernel hidraw nodes
already carry a logind ACL granting the seat user rw, so talking to
them directly removes root from the whole read-only measurement path.

Use `hhkb_via.py` for flashing (the PFU protocol path is upstream's and
stays as it is). Use this for settings and diagnostics.

    python3 keyboards/hhkb_pro/tools/via_hidraw.py                 # show device state
    python3 keyboards/hhkb_pro/tools/via_hidraw.py --console 10    # 10 s of console

Tests: tests/hhkb_classic/test_via_hidraw.py covers the interface
mapping, the request framing and the echo discriminator against a fake
hidraw node. The protocol itself is covered by the firmware tests.
"""

from __future__ import annotations

import argparse
import glob
import os
import select
import sys
import time

VID_PID = ("CAFE", "4014")
ITF_VIA = 1
ITF_CONSOLE = 2
REPORT_SIZE = 32
CMD_GET = 0x08
CMD_SET = 0x07


def hidraw_nodes(sysfs="/sys/class/hidraw"):
    """Map {usb interface number: /dev/hidrawN} for this keyboard.

    Selects by USB interface number, not by usage page: the libusb
    backend reports usage_page 0 for every interface on this host, and
    the interface order is what the descriptors define.
    """
    nodes = {}
    for path in sorted(glob.glob(f"{sysfs}/hidraw*")):
        name = os.path.basename(path)
        try:
            with open(f"{path}/device/uevent") as handle:
                uevent = handle.read().upper()
        except OSError:
            continue
        if not all(token in uevent for token in VID_PID):
            continue
        try:
            parent = os.path.basename(os.path.realpath(f"{path}/device/.."))
            nodes[int(parent.rsplit(".", 1)[1])] = f"/dev/{name}"
        except (OSError, ValueError, IndexError):
            continue
    return nodes


class ViaHidraw:
    """VIA channel-0 value commands over one hidraw node."""

    def __init__(self, node=None, nodes=None):
        table = nodes if nodes is not None else hidraw_nodes()
        if node is None:
            if ITF_VIA not in table:
                raise RuntimeError(
                    f"VIA interface {ITF_VIA} not found among {table}; "
                    "is the keyboard connected and running DMK firmware?"
                )
            node = table[ITF_VIA]
        self.fd = os.open(node, os.O_RDWR | os.O_NONBLOCK)

    def close(self):
        os.close(self.fd)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _drain(self):
        """Discard queued input reports before a request.

        The firmware answers an earlier request into the same queue, and
        a stale answer for the SAME id is indistinguishable from a fresh
        one. Without this, a value written moments ago can read back as
        its previous value, which silently corrupts a sweep.
        """
        while True:
            ready, _, _ = select.select([self.fd], [], [], 0)
            if not ready:
                return
            try:
                os.read(self.fd, REPORT_SIZE)
            except (BlockingIOError, OSError):
                return

    def _exchange(self, command, value_id, value=0, timeout=1.0):
        request = bytes([command, 0, value_id, value & 0xFF]).ljust(REPORT_SIZE, b"\x00")
        self._drain()
        # hidraw expects the report number first; this device has none, so 0.
        os.write(self.fd, b"\x00" + request)
        deadline = time.time() + timeout
        while True:
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError(f"no VIA answer for id {value_id}")
            ready, _, _ = select.select([self.fd], [], [], remaining)
            if not ready:
                continue
            response = os.read(self.fd, REPORT_SIZE)
            if len(response) >= 3 and response[0] == command and response[2] == value_id:
                return response

    def get(self, value_id):
        return self._exchange(CMD_GET, value_id)[3]

    def set(self, value_id, value):
        self._exchange(CMD_SET, value_id, value)

    def get_str(self, value_id):
        payload = self._exchange(CMD_GET, value_id)[3:31]
        return payload.split(b"\x00", 1)[0].decode("utf-8", "replace")

    def handled(self, value_id, probe=0x5A):
        """True when the firmware actually implements this id.

        An unimplemented id falls through to vial_process_packet, which
        has already copied the request into the response, so a GET
        carrying a probe byte comes back unchanged. That echo is
        indistinguishable from a real value of 0 unless probed.
        """
        return self._exchange(CMD_GET, value_id, probe)[3] != probe


class ConsoleHidraw:
    """Line-assembling reader for the debug console interface."""

    def __init__(self, node=None, nodes=None):
        table = nodes if nodes is not None else hidraw_nodes()
        if node is None:
            if ITF_CONSOLE not in table:
                raise RuntimeError(f"console interface {ITF_CONSOLE} not found among {table}")
            node = table[ITF_CONSOLE]
        self.fd = os.open(node, os.O_RDONLY | os.O_NONBLOCK)
        self.buffer = bytearray()

    def close(self):
        os.close(self.fd)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def lines(self, seconds):
        """Drain for a window and return complete lines, oldest first."""
        deadline = time.time() + seconds
        out = []
        while time.time() < deadline:
            ready, _, _ = select.select([self.fd], [], [], 0.2)
            if not ready:
                continue
            try:
                report = os.read(self.fd, REPORT_SIZE)
            except BlockingIOError:
                continue
            self.buffer += report.split(b"\x00", 1)[0]
            while True:
                index = self.buffer.find(b"\n")
                if index < 0:
                    break
                text = bytes(self.buffer[:index]).decode("utf-8", "replace").strip()
                del self.buffer[: index + 1]
                if text:
                    out.append(text)
        return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--console", type=float, metavar="SECONDS",
                        help="stream the debug console for this long")
    args = parser.parse_args(argv)

    nodes = hidraw_nodes()
    print("interfaces:", nodes)
    with ViaHidraw(nodes=nodes) as via:
        print("version:", via.get_str(28))
        print("scan rate id13:", via.get(13),
              "| telemetry id19:", via.get(19),
              "| rate diag id24:", via.get(24))
        if args.console:
            via.set(24, 1)
            with ConsoleHidraw(nodes=nodes) as console:
                for line in console.lines(args.console):
                    print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
