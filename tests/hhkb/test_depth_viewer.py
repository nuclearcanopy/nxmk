"""Offline tests for the HHKB depth viewer; no device and no tty."""
import tempfile
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/hhkb/depth_viewer"))

from stream_decode import decode_frame, Sample, Tracker
from render import bar_rows, decay_peak, render_to_string
from replay import encode_frame, load_replay, synthetic_demo
from viewer import make_state, parse_poll


def frame(travel, col=5, row=0, pressed=True, magic=0xA5, seq=7):
    raw = encode_frame(col, row, 3000 - travel, travel, pressed=pressed, seq=seq)
    return bytes([magic]) + raw[1:]


class DecodeTest(unittest.TestCase):
    def test_valid_frame(self):
        sample = decode_frame(frame(420, col=3, row=1, seq=9))
        self.assertIsNotNone(sample)
        self.assertTrue(sample.magic_ok)
        self.assertTrue(sample.pressed)
        self.assertEqual((sample.col, sample.row), (3, 1))
        self.assertEqual(sample.travel_pm, 420)
        self.assertEqual(sample.act_pm, 350)
        self.assertEqual(sample.seq, 9)

    def test_bad_magic(self):
        self.assertIsNone(decode_frame(frame(100, magic=0x5A)))

    def test_short_frame(self):
        self.assertIsNone(decode_frame(frame(100)[:11]))

    def test_travel_clamp(self):
        data = bytearray(frame(100))
        data[7:9] = (5000).to_bytes(2, "little")
        self.assertEqual(decode_frame(bytes(data)).travel_pm, 1000)


class TrackerTest(unittest.TestCase):
    def test_new_press_takes_over(self):
        tracker = Tracker()
        tracker.update(decode_frame(frame(300, col=1, row=1)))
        self.assertEqual(tracker.active, (1, 1))
        tracker.update(decode_frame(frame(500, col=2, row=2)))
        self.assertEqual(tracker.active, (1, 1))
        tracker.update(decode_frame(frame(0, col=1, row=1, pressed=False)))
        self.assertEqual(tracker.active, (1, 1))
        tracker.update(decode_frame(frame(200, col=2, row=2)))
        self.assertEqual(tracker.active, (2, 2))

    def test_release_then_idle_keeps_last(self):
        tracker = Tracker()
        tracker.update(decode_frame(frame(400, col=4, row=0)))
        tracker.update(decode_frame(frame(0, col=4, row=0, pressed=False)))
        for _ in range(5):
            tracker.update(decode_frame(frame(0, col=4, row=0, pressed=False)))
        self.assertEqual(tracker.active, (4, 0))
        self.assertEqual(tracker.sample.travel_pm, 0)

    def test_other_key_ignored_while_held(self):
        tracker = Tracker()
        tracker.update(decode_frame(frame(400, col=5, row=0)))
        tracker.update(decode_frame(frame(600, col=6, row=0)))
        self.assertEqual(tracker.active, (5, 0))
        self.assertEqual(tracker.sample.travel_pm, 400)


class BarMathTest(unittest.TestCase):
    def test_filled_rows(self):
        self.assertEqual(bar_rows(0, 24), 0)
        self.assertEqual(bar_rows(500, 24), 12)
        self.assertEqual(bar_rows(1000, 24), 24)

    def test_peak_decay(self):
        self.assertEqual(decay_peak(600, 100), 580)
        self.assertEqual(decay_peak(600, 590), 590)
        self.assertEqual(decay_peak(10, 0), 0)


class ReplayTest(unittest.TestCase):
    def test_jsonl_and_plain_hex(self):
        good = frame(300).hex()
        with tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False) as handle:
            handle.write('{"t": 10, "frame": "%s"}\n' % good)
            handle.write(good + "\n")
            handle.write("not hex\n")
            path = handle.name
        try:
            samples = list(load_replay(path))
        finally:
            Path(path).unlink()
        self.assertEqual(len(samples), 2)
        self.assertEqual(samples[0].travel_pm, 300)

    def test_synthetic_demo_produces_samples(self):
        demo = synthetic_demo()
        samples = [next(demo) for _ in range(40)]
        self.assertTrue(all(s is not None for s in samples))
        self.assertTrue(any(s.travel_pm > 0 for s in samples))


class RenderTest(unittest.TestCase):
    def test_full_render(self):
        out = render_to_string(
            {"label": "F", "travel_pm": 420, "act_pm": 350, "peak_pm": 420},
            height=12,
        )
        self.assertIn("HHKB analog depth viewer", out)
        self.assertIn("Key: F", out)
        self.assertIn("42%", out)
        self.assertIn("1.68 mm", out)
        self.assertEqual(out.count("\u2588"), bar_rows(420, 12) * 5)

    def test_render_resets_colour_each_line(self):
        out = render_to_string({"label": "A", "travel_pm": 900, "act_pm": 350, "peak_pm": 900})
        for line in out.splitlines():
            self.assertTrue(line.endswith("\x1b[0m"))


class PollParseTest(unittest.TestCase):
    def test_mm_and_percent_formats(self):
        mm = parse_poll("C5 R0 (Pressed)", "Travel: 1.680 mm")
        self.assertEqual(mm.travel_pm, 420)
        pct = parse_poll("C5 R0 (Released)", "Travel: 42.0%")
        self.assertEqual(pct.travel_pm, 420)
        self.assertFalse(pct.pressed)
        self.assertIsNone(parse_poll("garbage", "Travel: 1.680 mm"))

    def test_released_label_without_press(self):
        # id 20 reports the key with its state; the label must not wait for a press.
        sample = parse_poll("C11 R3 (Released)", "Travel: 0.0%")
        self.assertIsNotNone(sample)
        self.assertFalse(sample.pressed)
        self.assertEqual((sample.col, sample.row), (11, 3))
        self.assertEqual(make_state(sample, 0, 0)["label"], "J")

    def test_percent_to_pm_conversion(self):
        # id 22 percent is a share of the 4 mm range: travel_pm = percent * 10.
        self.assertEqual(parse_poll("C5 R0 (Pressed)", "Travel: 5.6%").travel_pm, 56)
        self.assertEqual(parse_poll("C5 R0 (Pressed)", "Travel: 100%").travel_pm, 1000)
        self.assertEqual(parse_poll("C5 R0 (Pressed)", "Travel: 0%").travel_pm, 0)
        self.assertEqual(parse_poll("C5 R0 (Pressed)", "Travel: 5.67%").travel_pm, 57)

    def test_act_pm_from_via_units(self):
        # id 1 actuation is in VIA units: value 14 = 1.4 mm = 350 pm.
        sample = parse_poll("C5 R0 (Pressed)", "Travel: 5.6%", act_pm=14 * 25)
        self.assertEqual(sample.act_pm, 350)
        self.assertEqual(make_state(sample, 56, 56)["act_pm"], 350)

    def test_tracker_adopts_released_key(self):
        tracker = Tracker()
        tracker.update(parse_poll("C11 R3 (Released)", "Travel: 0.0%"))
        self.assertEqual(tracker.active, (11, 3))
        self.assertFalse(tracker.sample.pressed)


if __name__ == "__main__":
    unittest.main()
