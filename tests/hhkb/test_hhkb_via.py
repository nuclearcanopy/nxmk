"""Offline tests for tools/hhkb/hhkb_via.py: framing, selection, console lines.

Runs with no keyboard and no hidapi package attached.
"""
import sys
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/hhkb'))
import hhkb_via
from .hhkb_fake_hid import (
    FakeHandle,
    FakeHid,
    ScriptedVia,
    fake_interfaces,
    make_hid_module,
    stream_frame,
    via_echo,
)


class ViaFramingTest(unittest.TestCase):
    def test_get_framing_and_echo(self):
        handle = FakeHandle([via_echo([0x08, 0x00, 28], value=7)])
        via = hhkb_via.ViaDevice(handle)
        self.assertEqual(via.get(28), 7)
        write = handle.writes[0]
        self.assertEqual(len(write), 65)  # report id byte + 64-byte OUT report
        self.assertEqual(write[0:5], b"\x00\x08\x00\x1c\x00")
        self.assertEqual(write[5:], b"\x00" * 60)

    def test_set_framing(self):
        handle = FakeHandle([via_echo([0x07, 0x00, 40], value=1)])
        via = hhkb_via.ViaDevice(handle)
        via.set(40, 1)
        write = handle.writes[0]
        self.assertEqual(write[0:5], b"\x00\x07\x00\x28\x01")
        self.assertEqual(len(write), 65)

    def test_get_str_reads_bytes_3_to_30(self):
        response = bytes([0x08, 0x00, 28]) + b"nxmk-1.2.3" + b"\x00" * 19
        handle = FakeHandle([response])
        via = hhkb_via.ViaDevice(handle)
        self.assertEqual(via.get_str(28), "nxmk-1.2.3")

    def test_get_str_stops_at_nul(self):
        response = bytes([0x08, 0x00, 28]) + b"abc\x00def" + b"\x00" * 20
        handle = FakeHandle([response])
        self.assertEqual(hhkb_via.ViaDevice(handle).get_str(28), "abc")

    def test_set_str_writes_bytes_3_to_30(self):
        handle = FakeHandle([])
        hhkb_via.ViaDevice(handle).set_str(28, "hello")
        write = handle.writes[0]
        self.assertEqual(len(write), 65)
        self.assertEqual(write[0:4], b"\x00\x07\x00\x1c")
        self.assertEqual(write[4:9], b"hello")
        self.assertEqual(write[9:], b"\x00" * 56)

    def test_set_str_truncates_at_28_bytes(self):
        handle = FakeHandle([])
        hhkb_via.ViaDevice(handle).set_str(28, "x" * 100)
        self.assertEqual(len(handle.writes[0]), 65)
        self.assertEqual(handle.writes[0][4:], b"x" * 28 + b"\x00" * 33)

    def test_stream_frames_are_skipped(self):
        handle = FakeHandle([stream_frame(), stream_frame(),
                            via_echo([0x08, 0x00, 24], value=1)])
        via = hhkb_via.ViaDevice(handle)
        self.assertEqual(via.get(24), 1)
        self.assertEqual(len(handle.reads), 0)

    def test_rejected_command_raises(self):
        handle = FakeHandle([b"\xff" + b"\x00" * 31])
        with self.assertRaises(hhkb_via.ViaRejected):
            hhkb_via.ViaDevice(handle).set(64, 1)

    def test_echo_mismatch_raises(self):
        handle = FakeHandle([via_echo([0x08, 0x00, 25])])
        with self.assertRaisesRegex(hhkb_via.HHKBError, "echo mismatch"):
            hhkb_via.ViaDevice(handle).get(24)

    def test_timeout_raises(self):
        handle = FakeHandle([])
        with self.assertRaisesRegex(hhkb_via.HHKBError, "timeout"):
            hhkb_via.ViaDevice(handle).get(28)

    def test_short_write_raises(self):
        class ShortHandle:
            def write(self, data):
                return 2

        with self.assertRaisesRegex(hhkb_via.HHKBError, "short HID write"):
            hhkb_via.ViaDevice(ShortHandle()).get(28)


class InterfaceSelectionTest(unittest.TestCase):
    def test_selects_by_interface_number_without_usage_metadata(self):
        module, fake = make_hid_module(fake_interfaces())
        self.assertEqual(hhkb_via.find_via_interface(module)["interface_number"], 1)
        self.assertEqual(hhkb_via.find_console_interface(module)["interface_number"], 2)

    def test_usage_metadata_wins_when_present(self):
        interfaces = [
            {"path": b"x", "usage_page": 0, "usage": 0, "interface_number": 1},
            {"path": b"y", "usage_page": 0xFF60, "usage": 0x61, "interface_number": 5},
        ]
        module, _ = make_hid_module(interfaces)
        self.assertEqual(hhkb_via.find_via_interface(module)["path"], b"y")

    def test_console_usage_metadata(self):
        interfaces = [
            {"path": b"x", "usage_page": 0xFF31, "usage": 0x74, "interface_number": 3},
        ]
        module, _ = make_hid_module(interfaces)
        self.assertEqual(hhkb_via.find_console_interface(module)["path"], b"x")

    def test_missing_device_raises_clear_error(self):
        module, _ = make_hid_module([])
        with self.assertRaises(hhkb_via.DeviceNotFound) as ctx:
            hhkb_via.find_via_interface(module)
        self.assertIn("0xCAFE:0x4014", str(ctx.exception))

    def test_open_via_opens_the_selected_path(self):
        module, fake = make_hid_module(fake_interfaces())
        handle = hhkb_via.open_via(module)
        self.assertEqual(fake.opened_paths, [b"1-2:1.1"])
        self.assertFalse(fake.nonblocking)
        self.assertIs(handle, fake)


class LineAssemblerTest(unittest.TestCase):
    def test_lines_across_reports(self):
        assembler = hhkb_via.LineAssembler()
        self.assertEqual(assembler.feed(1.0, b"he"), [])
        self.assertEqual(assembler.feed(1.1, b"llo\r\nworld\r\n[VI"),
                         [(1.1, "hello"), (1.1, "world")])
        self.assertEqual(assembler.feed(1.2, b"A] x\r\n"), [(1.2, "[VIA] x")])
        self.assertIsNone(assembler.flush())

    def test_nul_padding_is_not_text(self):
        assembler = hhkb_via.LineAssembler()
        self.assertEqual(assembler.feed(0.1, b"line1\r\n\x00\x00"), [(0.1, "line1")])
        self.assertEqual(assembler.feed(0.2, b"ab\x00"), [])
        self.assertEqual(assembler.feed(0.3, b"cd\n"), [(0.3, "abcd")])

    def test_bare_lf_and_crlf_both_end_lines(self):
        assembler = hhkb_via.LineAssembler()
        self.assertEqual(assembler.feed(0.1, b"a\nb\r\nc"),
                         [(0.1, "a"), (0.1, "b")])
        self.assertEqual(assembler.flush(), "c")

    def test_partial_line_is_flushed_not_invented(self):
        assembler = hhkb_via.LineAssembler()
        self.assertEqual(assembler.feed(0.1, b"partial"), [])
        self.assertEqual(assembler.flush(), "partial")
        self.assertIsNone(assembler.flush())


class ConsoleReaderTest(unittest.TestCase):
    class FakeClock:
        def __init__(self):
            self.t = 0.0

        def wall(self):
            return 1000.0 + self.t

        def mono(self):
            return self.t

    def test_reports_carry_wall_and_monotonic_timestamps(self):
        clock = self.FakeClock()
        handle = FakeHandle([b"[VIA] hi\r\n" + b"\x00" * 22])
        reader = hhkb_via.ConsoleReader(handle, clock)
        wall, mono, report = reader.read_report(50)
        self.assertEqual((wall, mono), (1000.0, 0.0))
        self.assertEqual(report[:10], b"[VIA] hi\r\n")
        self.assertEqual(len(report), 32)

    def test_timeout_returns_none(self):
        reader = hhkb_via.ConsoleReader(FakeHandle([]), self.FakeClock())
        self.assertIsNone(reader.read_report(50))


class HelperTest(unittest.TestCase):
    def test_arm_bank1_sequence(self):
        via = ScriptedVia()
        steps = hhkb_via.arm_bank1(via)
        self.assertEqual(via.sets, [(37, 1), (64, 1)])
        self.assertIn("64=1", " ".join(steps))

    def test_arm_bank1_tolerates_reset_during_execute(self):
        via = ScriptedVia(fail_on={64})
        steps = hhkb_via.arm_bank1(via)
        self.assertEqual(via.sets, [(37, 1)])
        self.assertTrue(any("no echo" in step for step in steps))

    def test_read_version_uses_id_28(self):
        via = ScriptedVia(gets={28: "nxmk-2026.11.28"})
        self.assertEqual(hhkb_via.read_version(via), "nxmk-2026.11.28")

    def test_stream_probe_and_toggle(self):
        via = ScriptedVia(gets={41: 1})
        self.assertTrue(hhkb_via.stream_supported(via))
        hhkb_via.set_stream_enabled(via, True)
        hhkb_via.set_stream_enabled(via, False)
        self.assertEqual(via.sets, [(40, 1), (40, 0)])

    def test_stream_probe_rejected(self):
        class RejectingVia:
            def get(self, value_id, timeout_ms=1000):
                raise hhkb_via.ViaRejected("no such id")

        self.assertFalse(hhkb_via.stream_supported(RejectingVia()))


if __name__ == "__main__":
    unittest.main()
