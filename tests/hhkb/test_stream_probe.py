"""Offline tests for tools/hhkb/stream_probe.py: frames, gaps, depth bar."""
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/hhkb'))
import stream_probe


def sample(pressed=False, col=3, row=2, raw=1234, travel_pm=500, act_pm=120, seq=200):
    return stream_probe.Sample(
        ver=1, pressed=pressed, col=col, row=row, raw=raw,
        travel_pm=travel_pm, act_pm=act_pm, seq=seq)


class FrameDecodeTest(unittest.TestCase):
    def test_round_trip(self):
        original = sample(pressed=True)
        self.assertEqual(stream_probe.decode_frame(
            stream_probe.encode_frame(original)), original)

    def test_bad_magic_and_short_buffers(self):
        self.assertIsNone(stream_probe.decode_frame(None))
        self.assertIsNone(stream_probe.decode_frame(b""))
        self.assertIsNone(stream_probe.decode_frame(b"\x08" + b"\x00" * 31))
        good = stream_probe.encode_frame(sample())
        self.assertIsNone(stream_probe.decode_frame(good[:11]))

    def test_travel_is_clamped_to_per_mille(self):
        frame = stream_probe.encode_frame(sample(travel_pm=1500))
        self.assertEqual(stream_probe.decode_frame(frame).travel_pm, 1000)

    def test_seq_wraps_at_255(self):
        frame = stream_probe.encode_frame(sample(seq=255))
        self.assertEqual(stream_probe.decode_frame(frame).seq, 255)
        frame = stream_probe.encode_frame(sample(seq=0))
        self.assertEqual(stream_probe.decode_frame(frame).seq, 0)


class GapStatsTest(unittest.TestCase):
    def synthetic(self):
        # 2.5 ms spacing with one synthetic 21 ms stall in the middle.
        stats = stream_probe.GapStats()
        for mono, wall in [(0.000, 100.0), (0.0025, 100.0025), (0.005, 100.005),
                           (0.026, 100.026), (0.0285, 100.0285)]:
            stats.add(mono, wall)
        return stats

    def test_gap_statistics(self):
        summary = self.synthetic().summary()
        self.assertEqual(summary["frames"], 5)
        self.assertEqual(summary["gaps"], 4)
        self.assertAlmostEqual(summary["mean_ms"], 7.125)
        self.assertAlmostEqual(summary["median_ms"], 2.5)  # nearest rank
        self.assertAlmostEqual(summary["p99_ms"], 21.0)    # nearest rank catches the stall
        self.assertAlmostEqual(summary["max_gap_ms"], 21.0)
        self.assertEqual(summary["max_gap_at"], 100.005)  # gap starts after frame 3

    def test_threshold_counts(self):
        above = self.synthetic().summary()["above"]
        self.assertEqual(above, {3.0: 1, 5.0: 1, 10.0: 1, 20.0: 1})

    def test_histogram_buckets(self):
        hist = dict(self.synthetic().summary()["histogram"])
        self.assertEqual(hist["2-3 ms"], 3)
        self.assertEqual(hist["20-50 ms"], 1)
        self.assertEqual(hist["0-1 ms"], 0)
        self.assertEqual(hist["100+ ms"], 0)

    def test_empty_stats(self):
        summary = stream_probe.GapStats().summary()
        self.assertEqual(summary["frames"], 0)
        self.assertIsNone(summary["mean_ms"])
        self.assertIsNone(summary["max_gap_at"])

    def test_format_summary_text(self):
        text = self.synthetic().format_summary(["frame log: frames.csv"])
        self.assertIn("frames: 5 (4 intervals)", text)
        self.assertIn("p99=21.000 ms", text)
        self.assertIn("max gap: 21.000 ms starting at", text)
        self.assertIn(">20 ms: 1", text)
        self.assertIn("frame log: frames.csv", text)
        self.assertIn("20-50 ms", text)

    def test_thresholds_are_strictly_above(self):
        stats = stream_probe.GapStats()
        stats.add(0.0, 0.0)
        stats.add(0.003, 0.003)  # exactly 3 ms is not above 3 ms
        summary = stats.summary()
        self.assertEqual(summary["above"][3.0], 0)


class DepthBarTest(unittest.TestCase):
    def test_render_plain(self):
        text = stream_probe.render_depth_bar(sample(col=3, row=2, travel_pm=500))
        self.assertNotIn("\x1b", text)
        self.assertIn("R2C3", text)
        self.assertIn("50%", text)
        self.assertIn("#" * 12 + "-" * 12, text)
        self.assertIn("raw=1234", text)
        self.assertIn("act= 120", text)
        self.assertIn("up seq=200", text)

    def test_render_pressed_and_bounds(self):
        self.assertIn("pressed", stream_probe.render_depth_bar(sample(pressed=True)))
        self.assertIn("  0%", stream_probe.render_depth_bar(sample(travel_pm=0)))
        self.assertIn("100%", stream_probe.render_depth_bar(sample(travel_pm=5000)))
        self.assertIn("100%", stream_probe.render_depth_bar(sample(travel_pm=1000)))

    def test_plain_mode_prints_on_change_only(self):
        out = io.StringIO()
        bar = stream_probe.DepthBar(plain=True, stream=out)
        bar.update(sample(travel_pm=500, raw=1))
        bar.update(sample(travel_pm=500, raw=2))  # same depth: silent
        bar.update(sample(travel_pm=510, raw=3))  # +1%: one more line
        bar.update(sample(travel_pm=510, raw=4, pressed=True))  # state change
        self.assertEqual(out.getvalue().count("\n"), 3)
        self.assertNotIn("\x1b", out.getvalue())

    def test_ansi_mode_redraws_and_closes(self):
        out = io.StringIO()
        bar = stream_probe.DepthBar(plain=False, stream=out)
        bar.update(sample())
        self.assertTrue(out.getvalue().startswith("\r\033[K"))
        self.assertIn("\x1b[2m", out.getvalue())  # dim for a released key
        bar.close()
        self.assertTrue(out.getvalue().endswith("\n"))

    def test_ansi_mode_colors_pressed(self):
        out = io.StringIO()
        bar = stream_probe.DepthBar(plain=False, stream=out)
        bar.update(sample(pressed=True))
        self.assertIn("\x1b[32m", out.getvalue())


class NoDeviceTest(unittest.TestCase):
    def test_run_reports_a_missing_keyboard(self):
        import contextlib
        import io
        import types
        from unittest.mock import patch
        args = types.SimpleNamespace(seconds=5.0, plain=False, no_bar=True, out=None)
        stderr = io.StringIO()
        with patch.object(stream_probe.hhkb_via, "open_via",
                          side_effect=stream_probe.hhkb_via.DeviceNotFound("HHKB not found")), \
             contextlib.redirect_stderr(stderr):
            self.assertEqual(stream_probe.run(args), 1)
        self.assertIn("HHKB not found", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
