#!/usr/bin/env python3
"""Build and name a Hybrid ANSI .hfb from a built STM32 .bin; no manual naming.

Runs keyboards/hhkb_pro/tools/patch_hybrid_hfb.py's assembly, names the result
nxmk-<tag>-<sha8>.hfb (sha8 = first 8 hex digits of the bin sha256), and
prints the bin sha256, image sha256 and image size so the flash command
can pin the image with --expect-sha256. The printout ends with the exact
flash_and_verify.py command to run next.

The factory template HHKB800_FW_A048.hfb is not in this repo; pass it
with --stock or set HHKB_STOCK_HFB. --stm32-only builds the experimental
container with a blank (rejected) nRF image and needs no template.

Usage:
  python3 keyboards/hhkb_pro/tools/make_image.py build/nxmk_hhkb_stm32l072.bin \
      --stock HHKB800_FW_A048.hfb --tag cal-sag
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from patch_hybrid_hfb import make_stm32_only, patch

HYBRID_HFB_SIZE = 282672


def sanitize_tag(tag):
    """Lowercase [a-z0-9-] tag for the file name."""
    clean = re.sub(r"[^a-z0-9-]+", "-", tag.lower()).strip("-")
    if not clean:
        raise ValueError(f"tag {tag!r} has no usable characters")
    return clean


def image_name(tag, bin_sha256):
    """nxmk-<tag>-<sha8>.hfb; the sha identifies the exact .bin build."""
    return f"nxmk-{sanitize_tag(tag)}-{bin_sha256[:8]}.hfb"


def build_image(application, stock=None, stm32_only=False):
    """Assemble the container; same checks as patch_hybrid_hfb.py."""
    if stm32_only:
        return make_stm32_only(application, layout="ansi")
    if stock is None:
        raise ValueError("no factory template: pass --stock or set HHKB_STOCK_HFB")
    return patch(stock, application)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("application", type=Path,
                        help="built STM32 .bin (the Bank 2 application)")
    parser.add_argument("--stock", type=Path, default=None,
                        help="factory HHKB800_FW_A048.hfb template "
                             "(default: $HHKB_STOCK_HFB)")
    parser.add_argument("--stm32-only", action="store_true",
                        help="experimental container with a blank nRF image")
    parser.add_argument("--tag", default=None,
                        help="name tag (default: the .bin file stem)")
    parser.add_argument("--out-dir", type=Path, default=Path("."),
                        help="output directory (default: .)")
    args = parser.parse_args()

    if not args.application.is_file():
        parser.error(f"no such .bin: {args.application}")
    stock_path = args.stock or (
        Path(os.environ["HHKB_STOCK_HFB"]) if os.environ.get("HHKB_STOCK_HFB") else None)
    if stock_path is None and not args.stm32_only:
        parser.error("pass --stock or set HHKB_STOCK_HFB (or use --stm32-only)")

    application = args.application.read_bytes()
    bin_sha256 = hashlib.sha256(application).hexdigest()
    tag = args.tag or args.application.stem
    try:
        image = build_image(
            application,
            stock=stock_path.read_bytes() if stock_path else None,
            stm32_only=args.stm32_only,
        )
    except (OSError, ValueError) as error:
        parser.exit(1, f"cannot build image: {error}\n")

    out_path = args.out_dir / image_name(tag, bin_sha256)
    if out_path.exists():
        parser.exit(1, f"refusing to overwrite {out_path}\n")
    args.out_dir.mkdir(parents=True, exist_ok=True)
    with out_path.open("xb") as stream:
        stream.write(image)

    image_sha256 = hashlib.sha256(image).hexdigest()
    print(f"bin:         {args.application}")
    print(f"bin sha256:  {bin_sha256}")
    print(f"image:       {out_path}")
    print(f"image sha256: {image_sha256}")
    print(f"image size:  {len(image)} bytes")
    print("next:")
    print(f"  sudo -A \"$PY\" keyboards/hhkb_pro/tools/flash_and_verify.py {out_path} "
          f"--expect-sha256 {image_sha256} --expect-version <version-substring>")
    return 0


if __name__ == "__main__":
    sys.exit(main())
