"""Fake hidapi device harness for the HHKB host tooling tests.

No hardware and no hid package needed: tests inject a FakeHandle into
hhkb_via.ViaDevice and a FakeHid into the find/open helpers.
"""
import types


def via_echo(request, value=0, size=32):
    """A 32-byte IN report echoing a [cmd, channel, id] triple."""
    return bytes([request[0], request[1], request[2], value]) + b"\x00" * (size - 4)


def stream_frame(first_byte=0xA5, size=32):
    """A raw IN report that is not a VIA echo (0xA5 magic)."""
    return bytes([first_byte]) + b"\x00" * (size - 1)


class FakeHandle:
    """Scripted write()/read() stand-in for a hid.device handle."""

    def __init__(self, reads=()):
        self.reads = [item for item in reads]
        self.writes = []
        self.closed = False

    def write(self, data):
        self.writes.append(bytes(data))
        return len(data)

    def read(self, max_length, timeout_ms=0):
        if not self.reads:
            return []
        item = self.reads.pop(0)
        if callable(item):
            item = item()
        return list(item)[:max_length]

    def close(self):
        self.closed = True


class FakeHid:
    """Stand-in for the hid module: enumerate() plus a device factory."""

    def __init__(self, interfaces=(), handle=None):
        self.interfaces = [dict(info) for info in interfaces]
        self.handle = handle if handle is not None else FakeHandle()
        self.opened_paths = []

    def enumerate(self, vendor_id, product_id=None):
        return [dict(info) for info in self.interfaces]

    def device(self):
        return self

    def open_path(self, path):
        self.opened_paths.append(path)

    def set_nonblocking(self, value):
        self.nonblocking = value

    def write(self, data):
        return self.handle.write(data)

    def read(self, max_length, timeout_ms=0):
        return self.handle.read(max_length, timeout_ms)

    def close(self):
        self.handle.close()


def fake_interfaces():
    """Three keyboard interfaces with no usage metadata (libusb backend)."""
    return [
        {"path": b"1-2:1.0", "vendor_id": 0xCAFE, "product_id": 0x4014,
         "usage_page": 0, "usage": 0, "interface_number": 0},
        {"path": b"1-2:1.1", "vendor_id": 0xCAFE, "product_id": 0x4014,
         "usage_page": 0, "usage": 0, "interface_number": 1},
        {"path": b"1-2:1.2", "vendor_id": 0xCAFE, "product_id": 0x4014,
         "usage_page": 0, "usage": 0, "interface_number": 2},
    ]


def make_hid_module(interfaces=(), reads=()):
    """A types.SimpleNamespace with the two entry points hhkb_via uses."""
    handle = FakeHandle(reads)
    fake = FakeHid(interfaces, handle)
    module = types.SimpleNamespace(enumerate=fake.enumerate, device=fake.device)
    return module, fake


class ScriptedVia:
    """Records set() calls and serves get()/get_str() from scripts."""

    def __init__(self, gets=None, fail_on=()):
        self.gets = dict(gets or {})
        self.fail_on = set(fail_on)
        self.sets = []

    def get(self, value_id, timeout_ms=1000):
        return self.gets[value_id]

    def set(self, value_id, value, timeout_ms=1000):
        if value_id in self.fail_on:
            import hhkb_via
            raise hhkb_via.HHKBError(f"lost device at id {value_id}")
        self.sets.append((value_id, value))

    def get_str(self, value_id, timeout_ms=1000):
        return self.gets[value_id]
