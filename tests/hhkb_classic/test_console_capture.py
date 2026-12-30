"""Offline tests for keyboards/hhkb_pro/tools/console_capture.py: prefix summary and capture."""
import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'keyboards/hhkb_pro/tools'))
import console_capture
import hhkb_via
from .hhkb_fake_hid import ScriptedVia

T0 = 1700000000.0


def line(wall, mono, text):
    return console_capture.Line(wall, mono, text)


class FakeClock:
    def __init__(self):
        self.t = 0.0

    def wall(self):
        return T0 + self.t

    def mono(self):
        return self.t

    def advance(self, dt):
        self.t += dt


class PrefixTest(unittest.TestCase):
    def test_prefix_of(self):
        self.assertEqual(console_capture.prefix_of("[VIA] 1 2 3"), "[VIA]")
        self.assertEqual(console_capture.prefix_of("[SCAN] actual=500 [LAT] x"), "[SCAN]")
        self.assertEqual(console_capture.prefix_of("no brackets here"), "<none>")
        self.assertEqual(console_capture.prefix_of("[CAL] missing: R1C2"), "[CAL]")

    def test_summary_counts_first_last_and_intervals(self):
        summary = console_capture.PrefixSummary()
        summary.add(line(T0 + 1.0, 1.0, "[VIA] a"))
        summary.add(line(T0 + 2.0, 2.0, "[VIA] b"))
        summary.add(line(T0 + 4.0, 4.0, "[VIA] c"))
        summary.add(line(T0 + 1.5, 1.5, "[LAT] x"))
        summary.add(line(T0 + 2.5, 2.5, "plain"))
        entries = dict((prefix, (count, first, last, intervals))
                       for prefix, count, first, last, intervals in summary.entries())
        count, first, last, intervals = entries["[VIA]"]
        self.assertEqual(count, 3)
        self.assertEqual(first, T0 + 1.0)
        self.assertEqual(last, T0 + 4.0)
        self.assertEqual(intervals, [1000.0, 2000.0])
        self.assertEqual(entries["[LAT]"][0], 1)
        self.assertEqual(entries["[LAT]"][3], [])  # single arrival: no intervals
        self.assertEqual(entries["<none>"][0], 1)

    def test_interval_stats(self):
        stats = console_capture.PrefixSummary._stats
        self.assertEqual(stats([]), "no intervals")
        text = stats([1.0, 2.0, 3.0, 4.0])
        self.assertIn("n=4", text)
        self.assertIn("mean=2.5", text)
        self.assertIn("median=2.5", text)
        self.assertIn("max=4.0", text)
        self.assertIn("min=1.0", text)

    def test_format_rows(self):
        summary = console_capture.PrefixSummary()
        summary.add(line(T0 + 1.0, 1.0, "[SCAN] s1"))
        summary.add(line(T0 + 2.0, 2.0, "[SCAN] s2"))
        summary.add(line(T0 + 3.0, 3.0, "unprefixed"))
        text = summary.format(T0, T0 + 240.0, 240.0, "capture.log")
        self.assertIn("lines: 3 (1 without a [prefix]); raw log: capture.log", text)
        self.assertIn("[SCAN]", text)
        self.assertIn("<none>", text)
        self.assertIn("mean=1000.0", text)


class CollectTest(unittest.TestCase):
    def _collect(self, items, seconds=5.0, on_line=None):
        clock = FakeClock()
        queue = list(items)

        def read_report(timeout_ms):
            clock.advance(1.0)
            if queue:
                wall, mono, report = queue.pop(0)
                return wall, mono, report
            return None

        return console_capture.collect(read_report, seconds, clock, on_line), clock

    def test_collect_timestamps_and_partial(self):
        (lines, partial), clock = self._collect([
            (T0 + 0.0, 0.0, b"[VIA] one\r\n[VI"),
            (T0 + 1.0, 1.0, b"A] two\r\nthree"),
        ])
        self.assertEqual([(l.wall, l.text) for l in lines],
                         [(T0, "[VIA] one"), (T0 + 1.0, "[VIA] two")])
        self.assertEqual(partial, "three")

    def test_collect_runs_for_the_full_duration(self):
        (lines, partial), clock = self._collect([])
        self.assertEqual(clock.t, 5.0)
        self.assertEqual(lines, [])
        self.assertIsNone(partial)

    def test_on_line_callback(self):
        seen = []
        self._collect([(T0, 0.0, b"[LAT] x\r\n")], on_line=seen.append)
        self.assertEqual([l.text for l in seen], ["[LAT] x"])


class RawLogTest(unittest.TestCase):
    def test_raw_log_format(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "cap.log"
            console_capture.write_raw_log(path, [
                line(T0 + 12.345678, 0.0, "[VIA] hi"),
                line(T0 + 13.0, 1.0, "plain"),
            ])
            text = path.read_text()
        self.assertEqual(text.splitlines()[0], f"{T0 + 12.345678:.6f} [VIA] hi")
        self.assertTrue(text.splitlines()[1].endswith(" plain"))


class FlagSessionTest(unittest.TestCase):
    def test_enable_saves_and_restore_puts_back(self):
        via = ScriptedVia(gets={23: 0, 24: 0, 19: 1})
        session = console_capture.FlagSession(via, [23, 24, 19])
        session.enable()
        self.assertEqual(via.sets, [(23, 1), (24, 1), (19, 1)])
        session.restore()
        self.assertEqual(via.sets[-3:], [(19, 1), (24, 0), (23, 0)])

    def test_restore_warns_but_continues_after_device_loss(self):
        class FlakyVia(ScriptedVia):
            def set(self, value_id, value, timeout_ms=1000):
                if value == 0:
                    raise hhkb_via.HHKBError("unplugged")
                super().set(value_id, value)

        via = FlakyVia(gets={23: 0, 24: 0})
        session = console_capture.FlagSession(via, [23, 24])
        session.enable()
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            session.restore()  # must not raise
        self.assertIn("could not restore id", stderr.getvalue())


class NoDeviceTest(unittest.TestCase):
    def test_run_reports_a_missing_keyboard(self):
        import types
        from unittest.mock import patch
        args = types.SimpleNamespace(seconds=5.0, out="cap.log", summary=None,
                                     flags=None, no_default_flags=False,
                                     no_restore=False)
        stderr = io.StringIO()
        with patch.object(hhkb_via, "open_via",
                          side_effect=hhkb_via.DeviceNotFound("HHKB not found")), \
             contextlib.redirect_stderr(stderr):
            self.assertEqual(console_capture.run(args), 1)
        self.assertIn("HHKB not found", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
