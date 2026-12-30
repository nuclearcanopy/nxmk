"""Offline tests for keyboards/hhkb_pro/tools/flash_and_verify.py and make_image.py."""
import contextlib
import hashlib
import io
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'keyboards/hhkb_pro/tools'))
import flash_and_verify
import make_image
from patch_hybrid_hfb import make_stm32_only

GOOD_APP = b"\x00\x50\x00\x20\x09\x00\x01\x08" + bytes(4)  # valid Bank 2 vectors


def good_image():
    return make_stm32_only(GOOD_APP, layout='ansi')


def write_image(tmp, data, name="nxmk-test.hfb"):
    path = Path(tmp) / name
    path.write_bytes(data)
    return path


class PreflightTest(unittest.TestCase):
    def setUp(self):
        self.data = good_image()

    def test_good_image_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, self.data)
            report = flash_and_verify.preflight_image(path)
        self.assertEqual(report["size"], 282672)
        self.assertEqual(report["sha256"], hashlib.sha256(self.data).hexdigest())

    def test_missing_file(self):
        with self.assertRaisesRegex(flash_and_verify.PreflightError, "image not found"):
            flash_and_verify.preflight_image("/nonexistent/x.hfb")

    def test_sha256_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, self.data)
            with self.assertRaisesRegex(flash_and_verify.PreflightError, "sha256 mismatch"):
                flash_and_verify.preflight_image(path, expect_sha256="00" * 32)

    def test_wrong_size(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, self.data[:-1])
            with self.assertRaisesRegex(flash_and_verify.PreflightError,
                                       "not a Hybrid ANSI update"):
                flash_and_verify.preflight_image(path)

    def test_wrong_model_family(self):
        bad = bytearray(self.data)
        bad[-16:-10] = b"XXXXXX"
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, bytes(bad))
            with self.assertRaisesRegex(flash_and_verify.PreflightError,
                                       "container model"):
                flash_and_verify.preflight_image(path)

    def test_bad_reset_vector_is_rejected_like_patch_hybrid_hfb(self):
        bad = bytearray(self.data)
        bad[8:12] = b"\x00\x00\x00\x00"
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, bytes(bad))
            with self.assertRaisesRegex(flash_and_verify.PreflightError,
                                       "vector table check failed"):
                flash_and_verify.preflight_image(path)

    def test_corrupt_payload_fails_the_crc(self):
        bad = bytearray(self.data)
        bad[200] ^= 1
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, bytes(bad))
            with self.assertRaisesRegex(flash_and_verify.PreflightError, "CRC"):
                flash_and_verify.preflight_image(path)

    def test_version_matches(self):
        self.assertTrue(flash_and_verify.version_matches("nxmk-2026.11.28-abc", "2026.11.28"))
        self.assertFalse(flash_and_verify.version_matches("nxmk-2026.11.28-abc", "2026.12"))


class PlanTest(unittest.TestCase):
    def args(self, **overrides):
        # sudo=True keeps these assertions independent of whether the
        # host happens to have hidapi's root-free hidraw backend.
        base = dict(image="build/x.hfb", timeout=30.0, no_sudo=False, sudo=True)
        base.update(overrides)
        return types.SimpleNamespace(**base)

    def test_plan_wraps_every_hid_step_in_sudo(self):
        steps = flash_and_verify.plan(self.args(), "/usr/bin/python3")
        self.assertEqual(len(steps), 5)
        for label, argv, display in steps:
            self.assertEqual(argv[:2], ["sudo", "-A"])
            self.assertTrue(display.startswith("sudo -A "))
        labels = [label for label, _, _ in steps]
        self.assertIn("arm Bank 1", " ".join(labels))

    def test_flasher_invocation_is_the_existing_script(self):
        # --skip-verify: the flasher's own 15 s post-flash check fails while
        # the re-enumerated VIA interface is not yet claimable, reporting a
        # failed flash after a successful transfer. The following step
        # verifies the version with a longer retry instead.
        _, argv, display = flash_and_verify.plan(self.args(), "/usr/bin/python3")[3]
        self.assertEqual(argv, ["sudo", "-A", "/usr/bin/python3",
                                "keyboards/hhkb_pro/tools/hhkb_flasher.py", "build/x.hfb",
                                "--skip-verify"])
        self.assertIn("keyboards/hhkb_pro/tools/hhkb_flasher.py build/x.hfb --skip-verify", display)

    def test_hidraw_backend_drops_sudo_and_shims_the_flasher(self):
        """With the root-free backend, no step is privileged and only the
        upstream flasher gets the import redirect."""
        original = flash_and_verify.hidraw_available
        flash_and_verify.hidraw_available = lambda: True
        try:
            steps = flash_and_verify.plan(
                self.args(sudo=False), "/py")
        finally:
            flash_and_verify.hidraw_available = original
        for label, argv, display in steps:
            self.assertNotIn("sudo", argv, f"{label} should not need root")
            self.assertFalse(display.startswith("sudo"), label)
        flasher = [s for s in steps if "hhkb_flasher.py" in s[2]]
        self.assertEqual(len(flasher), 1)
        self.assertIn("hidraw_backend", flasher[0][2])
        others = [s for s in steps if "hhkb_flasher.py" not in s[2]]
        for label, _, display in others:
            self.assertNotIn("hidraw_backend", display,
                             f"{label} uses hhkb_via directly, no shim needed")

    def test_sudo_flag_forces_the_privileged_path(self):
        original = flash_and_verify.hidraw_available
        flash_and_verify.hidraw_available = lambda: True
        try:
            steps = flash_and_verify.plan(self.args(sudo=True), "/py")
        finally:
            flash_and_verify.hidraw_available = original
        for label, argv, _ in steps:
            self.assertEqual(argv[:2], ["sudo", "-A"], label)

    def test_version_step_follows_the_flash_and_can_retry_long(self):
        steps = flash_and_verify.plan(self.args(timeout=60.0), "/py")
        label, argv, _ = steps[4]
        self.assertIn("read version", label)
        self.assertIn("--read-version", argv)
        self.assertIn("60.0", argv)

    def test_no_sudo_when_requested(self):
        _, argv, display = flash_and_verify.plan(self.args(no_sudo=True), "/py")[0]
        self.assertEqual(argv[0], "/py")
        self.assertFalse(display.startswith("sudo"))

    def test_placeholder_when_python_unknown(self):
        for label, argv, display in flash_and_verify.plan(self.args(), None):
            self.assertIsNone(argv)
            self.assertIn('"$PY"', display)

    def test_next_commands(self):
        self.assertIn("console_capture.py --seconds 240",
                      flash_and_verify.next_command("capture"))
        self.assertIn("console_capture.py", flash_and_verify.next_command(None))


class RunFlowTest(unittest.TestCase):
    def dry_args(self, image, **overrides):
        base = dict(image=str(image), expect_sha256=None, expect_version=None,
                    then=None, python="/usr/bin/python3", timeout=30.0,
                    no_sudo=False, dry_run=True)
        base.update(overrides)
        return types.SimpleNamespace(**base)

    def test_dry_run_prints_plan_without_executing(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, good_image())
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                rc = flash_and_verify.run(self.dry_args(path))
        out = stdout.getvalue()
        self.assertEqual(rc, 0)
        self.assertIn("preflight OK", out)
        self.assertIn("dry run", out)
        self.assertIn("keyboards/hhkb_pro/tools/hhkb_flasher.py", out)
        self.assertIn("37=1", out)
        self.assertIn("next:", out)

    def test_preflight_failure_aborts_before_anything(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = write_image(tmp, b"junk")
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr):
                rc = flash_and_verify.run(self.dry_args(path))
        self.assertEqual(rc, 2)
        self.assertIn("PREFLIGHT FAILED", stderr.getvalue())
        self.assertIn("nothing was armed or flashed", stderr.getvalue())

    def test_version_mismatch_fails_loudly(self):
        self.assertFalse(flash_and_verify.version_matches("nxmk-old", "nxmk-new"))


class MakeImageTest(unittest.TestCase):
    def test_image_naming(self):
        sha = "0123456789abcdef"
        self.assertEqual(make_image.image_name("cal-sag", sha), "nxmk-cal-sag-01234567.hfb")
        self.assertEqual(make_image.image_name("Cal Sag!", sha), "nxmk-cal-sag-01234567.hfb")

    def test_bad_tag(self):
        with self.assertRaises(ValueError):
            make_image.sanitize_tag("!!!")

    def test_build_requires_stock_unless_stm32_only(self):
        with self.assertRaisesRegex(ValueError, "factory template"):
            make_image.build_image(GOOD_APP)
        image = make_image.build_image(GOOD_APP, stm32_only=True)
        self.assertEqual(len(image), 282672)

    def test_main_builds_names_and_prints_hashes(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            bin_path = tmp / "nxmk_hhkb_stm32l072.bin"
            bin_path.write_bytes(GOOD_APP)
            stdout = io.StringIO()
            argv = ["make_image.py", str(bin_path), "--stm32-only",
                    "--tag", "Cal Sag", "--out-dir", str(tmp)]
            with patch.object(sys, "argv", argv), contextlib.redirect_stdout(stdout):
                self.assertEqual(make_image.main(), 0)
            sha8 = hashlib.sha256(GOOD_APP).hexdigest()[:8]
            out_path = tmp / f"nxmk-cal-sag-{sha8}.hfb"
            self.assertTrue(out_path.is_file())
            out = stdout.getvalue()
            self.assertIn("bin sha256:  " + hashlib.sha256(GOOD_APP).hexdigest(), out)
            self.assertIn("image sha256: ", out)
            self.assertIn("image size:  282672 bytes", out)
            self.assertIn("flash_and_verify.py", out)
            self.assertIn("--expect-sha256", out)

    def test_main_refuses_to_overwrite(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            bin_path = tmp / "app.bin"
            bin_path.write_bytes(GOOD_APP)
            argv = ["make_image.py", str(bin_path), "--stm32-only", "--out-dir", str(tmp)]
            with patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()):
                make_image.main()
            with patch.object(sys, "argv", argv), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as ctx:
                    make_image.main()
            self.assertEqual(ctx.exception.code, 1)


if __name__ == "__main__":
    unittest.main()
