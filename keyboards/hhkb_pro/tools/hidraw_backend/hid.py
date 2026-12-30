"""Make an unmodified `import hid` use hidapi's hidraw backend.

`keyboards/hhkb_pro/tools/hhkb_flasher.py` is upstream-wins in
docs/context/upstream-merge-keepout.md, so it is never edited here. It
does `import hid`, which resolves to the hidapi extension built against
libhidapi-libusb; that needs /dev/bus/usb and therefore root.

The same hidapi package also ships `hidraw`, built against
libhidapi-hidraw, which reaches the keyboard through the logind ACL on
/dev/hidrawN as the seat user. Both expose the same API. Putting this
directory on a child process's PYTHONPATH redirects `import hid` to
that backend without touching upstream's file.

`flash_and_verify.py` does exactly that when the hidraw backend is
importable, and skips sudo in the same case. Pass --sudo to force the
old privileged path.

If hidraw is unavailable this module re-exports the real `hid`, so the
shim is safe to leave on PYTHONPATH unconditionally.
"""

import importlib
import sys

_backend = None
for _name in ("hidraw", "hid"):
    if _name == "hid":
        # Avoid importing ourselves: drop this directory for the retry.
        _saved = sys.path[:]
        sys.path = [p for p in sys.path if "hidraw_backend" not in p]
        try:
            _backend = importlib.import_module("hid")
        except ImportError:
            _backend = None
        finally:
            sys.path = _saved
    else:
        try:
            _backend = importlib.import_module(_name)
        except ImportError:
            _backend = None
    if _backend is not None:
        break

if _backend is None:
    raise ImportError("neither the 'hidraw' nor the 'hid' hidapi backend is available")

backend_name = getattr(_backend, "__name__", "unknown")

device = _backend.device
enumerate = _backend.enumerate


def __getattr__(name):
    """Forward anything else (error, hidapi helpers) to the backend."""
    return getattr(_backend, name)
