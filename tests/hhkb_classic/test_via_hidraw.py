"""The sudo-free hidraw client: mapping, framing and echo detection."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

from .hhkb_helpers import ROOT

sys.path.insert(0, str(ROOT / "keyboards/hhkb_pro/tools"))
import via_hidraw


class HidrawMappingTest(unittest.TestCase):
    def _fake_sysfs(self, root, entries):
        """entries: {hidraw name: (hid_id, usb interface suffix)}"""
        for name, (hid_id, suffix) in entries.items():
            device = Path(root) / name / "device"
            parent = Path(root) / "usb" / suffix
            parent.mkdir(parents=True, exist_ok=True)
            device.parent.mkdir(parents=True, exist_ok=True)
            # device -> usb/<suffix>/hidN so that device/.. is the interface
            target = parent / "hid0"
            target.mkdir(exist_ok=True)
            (target / "uevent").write_text(f"HID_ID={hid_id}\n")
            os.symlink(target, device)

    def test_selects_by_interface_number_and_ignores_other_devices(self):
        with tempfile.TemporaryDirectory() as tmp:
            self._fake_sysfs(tmp, {
                "hidraw0": ("0003:0000CAFE:00004014", "1-4:1.0"),
                "hidraw1": ("0003:0000CAFE:00004014", "1-4:1.2"),
                "hidraw2": ("0003:0000CAFE:00004014", "1-4:1.1"),
                "hidraw3": ("0003:0000CAFE:00004014", "1-4:1.3"),
                "hidraw9": ("0003:00001234:00005678", "1-9:1.0"),
            })
            nodes = via_hidraw.hidraw_nodes(tmp)
        # Interface order is what the descriptors define, so the VIA
        # interface is not the lowest-numbered hidraw node.
        self.assertEqual(nodes[via_hidraw.ITF_VIA], "/dev/hidraw2")
        self.assertEqual(nodes[via_hidraw.ITF_CONSOLE], "/dev/hidraw1")
        self.assertEqual(nodes[0], "/dev/hidraw0")
        self.assertEqual(nodes[3], "/dev/hidraw3")
        self.assertNotIn(9, nodes)  # a different device must not appear

    def test_missing_interface_is_a_clear_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            self._fake_sysfs(tmp, {
                "hidraw0": ("0003:0000CAFE:00004014", "1-4:1.0"),
            })
            nodes = via_hidraw.hidraw_nodes(tmp)
        with self.assertRaises(RuntimeError) as caught:
            via_hidraw.ViaHidraw(nodes=nodes)
        self.assertIn("not found", str(caught.exception))


class DrainTest(unittest.TestCase):
    def test_stale_answers_are_discarded_before_a_request(self):
        """A queued answer for the same id must not be read as fresh."""
        to_host, from_device = os.pipe()
        os.set_blocking(to_host, False)

        class Fake(via_hidraw.ViaHidraw):
            def __init__(self):
                self.fd = to_host

        client = Fake()
        stale = bytes([via_hidraw.CMD_GET, 0, 68, 99]).ljust(32, b"\x00")
        os.write(from_device, stale)       # a previous answer, value 99
        try:
            client._drain()
            ready, _, _ = __import__("select").select([to_host], [], [], 0)
            self.assertEqual(ready, [], "drain left a stale report queued")
        finally:
            os.close(to_host)
            os.close(from_device)


class FramingTest(unittest.TestCase):
    """Drive the client against a pipe pair standing in for hidraw."""

    def _client(self, responder):
        to_device, from_host = os.pipe()
        to_host, from_device = os.pipe()

        class Fake(via_hidraw.ViaHidraw):
            def __init__(self):
                self.fd = to_host  # reads come from here

            def _write(self, data):
                os.write(from_host, data)

        client = Fake()
        # Patch os.write for this client's fd so requests reach the responder.
        original_write = os.write

        def write(fd, data):
            if fd == client.fd:
                request = data[1:]  # strip the hidraw report number
                os.write(from_device, responder(request))
                return len(data)
            return original_write(fd, data)

        return client, write, (to_device, from_host, to_host, from_device)

    def test_get_strips_report_number_and_matches_the_echoed_header(self):
        seen = {}

        def responder(request):
            seen["request"] = request
            # Firmware echoes the request, then overwrites the payload.
            response = bytearray(request)
            response[3] = 7
            return bytes(response)

        client, write, fds = self._client(responder)
        try:
            via_hidraw.os.write = write
            self.assertEqual(client.get(65), 7)
        finally:
            via_hidraw.os.write = os.write
            for fd in fds:
                try:
                    os.close(fd)
                except OSError:
                    pass
        self.assertEqual(seen["request"][0], via_hidraw.CMD_GET)
        self.assertEqual(seen["request"][1], 0)        # channel 0
        self.assertEqual(seen["request"][2], 65)
        self.assertEqual(len(seen["request"]), via_hidraw.REPORT_SIZE)

    def test_handled_detects_an_unimplemented_id_from_the_echo(self):
        def echo_only(request):
            return bytes(request)      # unimplemented: pure echo

        def real_value(request):
            response = bytearray(request)
            response[3] = 0            # implemented, and the value is 0
            return bytes(response)

        for responder, expected in ((echo_only, False), (real_value, True)):
            client, write, fds = self._client(responder)
            try:
                via_hidraw.os.write = write
                self.assertEqual(client.handled(68), expected)
            finally:
                via_hidraw.os.write = os.write
                for fd in fds:
                    try:
                        os.close(fd)
                    except OSError:
                        pass


if __name__ == "__main__":
    unittest.main()
