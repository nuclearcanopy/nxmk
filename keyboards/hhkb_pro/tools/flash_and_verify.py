#!/usr/bin/env python3
"""One command per flash window: preflight, arm Bank 1, flash, verify, next step.

Flow (every HID step runs under sudo -A with a hidapi-enabled python):

1. preflight the .hfb locally: exists, optional sha256, Hybrid size and
   model, Bank 2 vector table (as patch_hybrid_hfb.py checks), CRCs.
   Nothing touches the keyboard before this passes.
2. check the keyboard is present and read the current version (id 28).
3. arm Bank 1: VIA 37=1 then 64=1 on interface_number 1 (the keyboard
   restarts into the stock PFU Bank 1 firmware).
4. wait for the PFU interface (04FE) and run keyboards/hhkb_pro/tools/hhkb_flasher.py.
5. wait for the DMK interface (CAFE:4014) to come back and read id 28;
   compare against --expect-version when given (mandatory to trust a
   flash: the flasher itself only verifies enumeration).
6. print the exact next command (console capture) and run it when
   --then is given.

--dry-run prints the whole command plan and executes nothing.

Needs root for HID access (hidapi libusb backend). See keyboards/hhkb_pro/tools/README.md.
"""

from __future__ import annotations

import argparse
import hashlib
import shlex
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
HIDRAW_SHIM = HERE / "hidraw_backend"
sys.path.insert(0, str(HERE))
import hhkb_via
from patch_hybrid_hfb import BANK_SIZE, compute_crc16_mcrf4xx

HYBRID_HFB_SIZE = 282672
HYBRID_MODEL = b"AHUX01"
STM32_END = 4 + BANK_SIZE
PFU_VID = 0x04FE
PFU_INTERFACE = 2

NIX_PY_EXPR = ('let pkgs = import (builtins.getFlake "nixpkgs") {}; '
               'in pkgs.python3.withPackages (p: [ p.hidapi ])')
NIX_PY_CMD = ('PY=$(nix shell --impure --expr ' + shlex.quote(NIX_PY_EXPR) +
              ' -c which python3)')


class PreflightError(RuntimeError):
    """The image is not a flashable Hybrid ANSI update."""


def preflight_image(path, expect_sha256=None):
    """Validate the .hfb before anything touches the keyboard.

    Returns a report dict; raises PreflightError with a loud message on
    the first problem found.
    """
    path = Path(path)
    if not path.is_file():
        raise PreflightError(f"image not found: {path}")
    data = path.read_bytes()
    report = {
        "path": str(path),
        "size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }
    if expect_sha256 and report["sha256"] != expect_sha256.lower():
        raise PreflightError(
            f"sha256 mismatch: expected {expect_sha256.lower()} "
            f"got {report['sha256']}"
        )
    if len(data) != HYBRID_HFB_SIZE:
        raise PreflightError(
            f"not a Hybrid ANSI update: {len(data)} bytes, "
            f"expected {HYBRID_HFB_SIZE} (build one with make_image.py)"
        )
    model = data[-16:-10]
    if model != HYBRID_MODEL:
        raise PreflightError(
            f"container model {model!r} is not {HYBRID_MODEL!r}: wrong image family"
        )
    report["version_field"] = data[-10:-6].hex()
    try:
        from patch_hybrid_hfb import bank_payload
        bank_payload(data[4:STM32_END])
    except ValueError as error:
        raise PreflightError(f"vector table check failed: {error}") from error
    outer = int.from_bytes(data[:2], "little")
    inner = int.from_bytes(data[2:4], "little")
    if inner != compute_crc16_mcrf4xx(data[4:STM32_END]):
        raise PreflightError("image CRC (firmware bank) is wrong: truncated or corrupt file")
    if outer != compute_crc16_mcrf4xx(data[2:]):
        raise PreflightError("image CRC (container) is wrong: truncated or corrupt file")
    return report


def version_matches(actual, expected):
    """True when the expected substring appears in the version string."""
    return expected in actual


def resolve_python(override=None):
    """The interpreter to use for HID steps: one with hidapi installed.

    Returns None when it cannot be resolved (dry-run prints the nix
    one-liner and uses the $PY placeholder instead).
    """
    if override:
        return override
    try:
        import hid  # noqa: F401
        return sys.executable
    except ImportError:
        pass
    try:
        result = subprocess.run(
            ["bash", "-lc", NIX_PY_CMD + '; printf %s "$PY"'],
            capture_output=True, text=True, timeout=300,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.strip()
    except (OSError, subprocess.TimeoutExpired):
        pass
    return None


def hidraw_available():
    """True when hidapi's root-free hidraw backend can be imported.

    Flashing then needs no privileges: the keyboard's hidraw nodes carry
    a logind ACL for the seat user. The libusb backend, by contrast,
    needs /dev/bus/usb and therefore sudo.
    """
    try:
        import hidraw  # noqa: F401
    except ImportError:
        return False
    return True


def plan(args, python):
    """The full command plan as [(label, argv, display)].

    argv is None when no hidapi python could be resolved (dry run then
    prints the $PY placeholder and executes nothing).
    """
    # Default to the root-free hidraw backend when it exists. --sudo
    # forces the privileged libusb path, --no-sudo forces unprivileged
    # even without the backend (which will then fail loudly rather than
    # silently prompting).
    # An explicit --no-sudo wins over an explicit --sudo: asking for the
    # unprivileged path should never silently escalate.
    if args.no_sudo:
        use_sudo = False
    elif getattr(args, "sudo", False):
        use_sudo = True
    else:
        use_sudo = not hidraw_available()
    script = str(HERE / "flash_and_verify.py")
    py_disp = '"$PY"' if python is None else shlex.quote(python)
    # Upstream's flasher does a plain `import hid`; this redirects it to
    # the same backend without editing that file (it is upstream-wins).
    env_prefix = [] if use_sudo else [f"PYTHONPATH={HIDRAW_SHIM}"]

    def step(label, target, flags):
        argv = [python or "PY", target] + flags
        if use_sudo:
            argv = ["sudo", "-A"] + argv
        elif target.endswith("hhkb_flasher.py"):
            argv = ["env", str(env_prefix[0])] + argv
        display = ("sudo -A " if use_sudo else "") + (
            f"{env_prefix[0]} " if env_prefix and target.endswith("hhkb_flasher.py") else ""
        ) + f"{py_disp} {shlex.quote(target)}"
        if flags:
            display += " " + " ".join(shlex.quote(f) for f in flags)
        return (label, None if python is None else argv, display)

    return [
        step("check keyboard and read current version", script,
             ["--check-device"]),
        step("arm Bank 1 (VIA 37=1 then 64=1)", script, ["--arm-only"]),
        step("wait for PFU Bank 1 firmware", script,
             ["--wait-pfu", "--timeout", str(args.timeout)]),
        # --skip-verify: the flasher's own post-flash check polls for only
        # 15 s and fails while the re-enumerated VIA interface is not yet
        # claimable, which reported FLASH ABORTED on transfers that had
        # actually succeeded. The next step verifies with a longer retry.
        step("flash via the PFU protocol (~165 s)", "keyboards/hhkb_pro/tools/hhkb_flasher.py",
             [str(args.image), "--skip-verify"]),
        step("wait for reboot and read version (id 28)", script,
             ["--read-version", "--timeout", str(args.timeout)]),
    ]


def print_plan(steps, python):
    if python is None:
        print(NIX_PY_CMD)
    for label, _, display in steps:
        print(f"  # {label}\n  {display}")


def run_step(step):
    label, argv, display = step
    print(f"==> {label}\n+ {display}", flush=True)
    result = subprocess.run(argv, capture_output=True, text=True)
    if result.stdout:
        print(result.stdout, end="")
    if result.returncode != 0:
        if result.stderr:
            print(result.stderr, end="", file=sys.stderr)
        raise RuntimeError(f"step failed ({result.returncode}): {label}")
    return result.stdout


def wait_for_pfu(timeout_sec):
    """Poll for the PFU interface (04FE) after the Bank 1 transition."""
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        for info in hhkb_via._hid().enumerate(PFU_VID):
            if info.get("usage_page", 0) == 0 and info.get("interface_number") == PFU_INTERFACE:
                return info
            if info.get("usage_page") == 0xFF00 and info.get("usage") == 0x01:
                return info
        time.sleep(0.25)
    raise RuntimeError(f"PFU Bank 1 firmware (0x{PFU_VID:04X}) did not appear "
                       f"within {timeout_sec:.0f} s")


def read_version_retry(timeout_sec):
    """Poll until the DMK VIA interface answers id 28."""
    deadline = time.monotonic() + timeout_sec
    last_error = None
    while time.monotonic() < deadline:
        try:
            with hhkb_via.ViaDevice(hhkb_via.open_via()) as via:
                return hhkb_via.read_version(via)
        except hhkb_via.HHKBError as error:
            last_error = error
        time.sleep(0.5)
    raise RuntimeError(f"version read (id 28) did not succeed within "
                       f"{timeout_sec:.0f} s: {last_error}")


def internal(args):
    """Self re-invoked steps; every one of them needs root for HID."""
    try:
        if args.check_device:
            with hhkb_via.ViaDevice(hhkb_via.open_via()) as via:
                version = hhkb_via.read_version(via)
            print(f"DEVICE OK version={version}")
            return 0
        if args.arm_only:
            with hhkb_via.ViaDevice(hhkb_via.open_via()) as via:
                steps_done = hhkb_via.arm_bank1(via)
            print("ARMED " + " then ".join(steps_done))
            return 0
        if args.wait_pfu:
            info = wait_for_pfu(args.timeout)
            print(f"PFU OK pid=0x{info['product_id']:04X}")
            return 0
        if args.read_version:
            print(f"VERSION={read_version_retry(args.timeout)}")
            return 0
    except (hhkb_via.HHKBError, RuntimeError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 2


def next_command(then):
    # console_capture goes through hhkb_via, which prefers the root-free
    # hidraw backend, so only suggest sudo when that backend is missing.
    prefix = '"$PY" ' if hidraw_available() else 'sudo -A "$PY" '
    if then == "capture":
        return (prefix + 'keyboards/hhkb_pro/tools/console_capture.py --seconds 240 '
                '--out console-$(date +%Y%m%d-%H%M%S).log '
                '--summary console-$(date +%Y%m%d-%H%M%S).summary.txt')
    return (prefix + 'keyboards/hhkb_pro/tools/console_capture.py --seconds 240 '
            '--out console-$(date +%Y%m%d-%H%M%S).log')


def run(args):
    try:
        report = preflight_image(args.image, args.expect_sha256)
    except PreflightError as error:
        print(f"PREFLIGHT FAILED: {error}", file=sys.stderr)
        print("nothing was armed or flashed.", file=sys.stderr)
        return 2
    print(f"preflight OK: {report['path']} sha256={report['sha256']} "
          f"size={report['size']} version_field={report['version_field']}")

    python = resolve_python(args.python)
    steps = plan(args, python)
    if args.dry_run:
        print("dry run: nothing executed. Command plan:")
        print_plan(steps, python)
        print(f"next: {next_command(args.then)}")
        return 0
    if python is None:
        print("error: no python with hidapi found; set --python or install the "
              "nix shell interpreter (see keyboards/hhkb_pro/tools/README.md)", file=sys.stderr)
        return 2

    try:
        check = run_step(steps[0])
        version_before = check.split("version=", 1)[1].strip() if "version=" in check else "?"
        print(f"current firmware version: {version_before}")
        run_step(steps[1])
        run_step(steps[2])
        run_step(steps[3])
        out = run_step(steps[4])
    except RuntimeError as error:
        print(f"FLASH ABORTED: {error}", file=sys.stderr)
        print("rollback: see keyboards/hhkb_pro/tools/README.md (SW6 recovery or the "
              "armed 37=1 / 64=1 return to stock Bank 1).", file=sys.stderr)
        return 1

    version_after = out.split("VERSION=", 1)[1].strip() if "VERSION=" in out else ""
    print(f"flashed firmware version: {version_after}")
    if args.expect_version:
        if version_matches(version_after, args.expect_version):
            print(f"version verified: {args.expect_version!r} is in {version_after!r}")
        else:
            print(f"VERSION MISMATCH: expected {args.expect_version!r} "
                  f"in {version_after!r}", file=sys.stderr)
            print("do not trust this flash; re-run flash_and_verify.py or roll back.",
                  file=sys.stderr)
            return 3
    else:
        print("WARNING: no --expect-version given; the version was read "
              "({version_after}) but not verified.".format(version_after=version_after))

    command = next_command(args.then)
    print(f"next: {command}")
    if args.then:
        tail = command.replace('sudo -A "$PY"', "sudo -A " + shlex.quote(python), 1)
        print(f"==> starting {args.then}\n+ {tail}", flush=True)
        return subprocess.call(["bash", "-lc", tail])
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", nargs="?", help="the .hfb to flash")
    parser.add_argument("--expect-sha256", default=None,
                        help="fail preflight unless the image sha256 matches")
    parser.add_argument("--expect-version", default=None,
                        help="substring the id 28 version must contain after flashing")
    parser.add_argument("--then", choices=("capture",), default=None,
                        help="also start console_capture afterwards")
    parser.add_argument("--python", default=None,
                        help="python interpreter with hidapi (default: auto)")
    parser.add_argument("--sudo", action="store_true",
                        help="force the privileged libusb path even when the "
                             "root-free hidraw backend is available")
    parser.add_argument("--timeout", type=float, default=60.0,
                        help="re-enumeration timeout per wait step (default 60). "
                             "The VIA interface has been observed to take 20-40 s "
                             "to become claimable after a post-flash reboot.")
    parser.add_argument("--no-sudo", action="store_true",
                        help="run HID steps directly (already root or passwordless)")
    parser.add_argument("--dry-run", action="store_true",
                        help="print the command plan and exit without executing")
    internal_group = parser.add_argument_group("internal steps (run under sudo -A)")
    internal_group.add_argument("--check-device", action="store_true")
    internal_group.add_argument("--arm-only", action="store_true")
    internal_group.add_argument("--wait-pfu", action="store_true")
    internal_group.add_argument("--read-version", action="store_true")
    args = parser.parse_args()

    if args.check_device or args.arm_only or args.wait_pfu or args.read_version:
        sys.exit(internal(args))
    if not args.image:
        parser.error("an .hfb image is required")
    sys.exit(run(args))


if __name__ == "__main__":
    main()
