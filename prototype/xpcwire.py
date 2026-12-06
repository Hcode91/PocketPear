"""libxpc's wire format, as far as the emulator needs it.

From iOS 8 on, launchd's bootstrap calls (look up, check in) and many daemons speak XPC: a
message carries one serialised object after the Mach header (and any port descriptors), starting
with the magic '!CPX' and version 5. Each object is a 32-bit type followed by its payload,
padded to 4 bytes; ports (mach_send, mach_recv) have no payload and take the message's port
descriptors in order.

decode() turns a payload into Python values (dict, list, int, bytes, str, bool, None, and Port
for rights); encode() does the reverse and returns the bytes with the ports in descriptor order.
"""
import struct

MAGIC, VERSION = 0x58504321, 5          # "!CPX"

T_NULL, T_BOOL, T_INT64, T_UINT64, T_DOUBLE = 0x1000, 0x2000, 0x3000, 0x4000, 0x5000
T_DATE, T_DATA, T_STRING, T_UUID, T_FD = 0x7000, 0x8000, 0x9000, 0xa000, 0xb000
T_SHMEM, T_SEND, T_ARRAY, T_DICT, T_ERROR = 0xc000, 0xd000, 0xe000, 0xf000, 0x10000
T_RECV = 0x15000


class Port:
    """A Mach right in an XPC object: name is the guest's port name, kind 'send' or 'recv'."""
    def __init__(self, name, kind='send'):
        self.name, self.kind = name, kind

    def __repr__(self):
        return f'<{self.kind} {self.name:#x}>'


class UInt(int):
    """An XPC uint64 (plain Python ints encode as int64)."""


def _pad(n):
    return (n + 3) & ~3


def decode(buf, ports=()):
    """The object in an XPC payload (buf starts at the magic). ports: descriptor port names."""
    magic, version = struct.unpack_from('<II', buf, 0)
    if magic != MAGIC:
        raise ValueError(f'not an XPC payload: {magic:#x}')
    queue = list(ports)
    val, _ = _read(buf, 8, queue)
    return val


def _read(b, o, ports):
    t, = struct.unpack_from('<I', b, o); o += 4
    if t == T_NULL:
        return None, o
    if t == T_BOOL:
        return bool(struct.unpack_from('<I', b, o)[0]), o + 4
    if t in (T_INT64, T_DATE):
        return struct.unpack_from('<q', b, o)[0], o + 8
    if t == T_UINT64:
        return UInt(struct.unpack_from('<Q', b, o)[0]), o + 8
    if t == T_DOUBLE:
        return struct.unpack_from('<d', b, o)[0], o + 8
    if t == T_DATA:
        n, = struct.unpack_from('<I', b, o); o += 4
        return bytes(b[o:o + n]), o + _pad(n)
    if t == T_STRING:
        n, = struct.unpack_from('<I', b, o); o += 4
        return bytes(b[o:o + n]).split(b'\0')[0].decode('utf-8', 'replace'), o + _pad(n)
    if t == T_UUID:
        return bytes(b[o:o + 16]), o + 16
    if t in (T_SEND, T_RECV):
        return Port(ports.pop(0) if ports else 0, 'send' if t == T_SEND else 'recv'), o
    if t in (T_FD, T_SHMEM):
        return Port(ports.pop(0) if ports else 0, 'fd' if t == T_FD else 'shmem'), o
    if t == T_ARRAY:
        size, count = struct.unpack_from('<II', b, o); o += 8
        out = []
        for _ in range(count):
            v, o = _read(b, o, ports)
            out.append(v)
        return out, o
    if t in (T_DICT, T_ERROR):
        size, count = struct.unpack_from('<II', b, o); o += 8
        out = {}
        for _ in range(count):
            e = b.index(0, o)
            key = bytes(b[o:e]).decode('utf-8', 'replace')
            o = o + _pad(e - o + 1)
            v, o = _read(b, o, ports)
            out[key] = v
        return out, o
    raise ValueError(f'XPC type {t:#x} not understood')


def encode(value):
    """(payload bytes, [Port...] in descriptor order) for a Python value."""
    ports = []
    body = _write(value, ports)
    return struct.pack('<II', MAGIC, VERSION) + body, ports


def _write(v, ports):
    if v is None:
        return struct.pack('<I', T_NULL)
    if isinstance(v, bool):
        return struct.pack('<II', T_BOOL, int(v))
    if isinstance(v, UInt):
        return struct.pack('<IQ', T_UINT64, v)
    if isinstance(v, int):
        return struct.pack('<Iq', T_INT64, v)
    if isinstance(v, float):
        return struct.pack('<Id', T_DOUBLE, v)
    if isinstance(v, (bytes, bytearray)):
        return struct.pack('<II', T_DATA, len(v)) + bytes(v) + bytes(_pad(len(v)) - len(v))
    if isinstance(v, str):
        s = v.encode() + b'\0'
        return struct.pack('<II', T_STRING, len(s)) + s + bytes(_pad(len(s)) - len(s))
    if isinstance(v, Port):
        ports.append(v)
        return struct.pack('<I', T_RECV if v.kind == 'recv' else T_SEND)
    if isinstance(v, (list, tuple)):
        items = b''.join(_write(x, ports) for x in v)
        return struct.pack('<III', T_ARRAY, len(items) + 4, len(v)) + items
    if isinstance(v, dict):
        items = b''
        for k, x in v.items():
            kb = k.encode() + b'\0'
            items += kb + bytes(_pad(len(kb)) - len(kb)) + _write(x, ports)
        return struct.pack('<III', T_DICT, len(items) + 4, len(v)) + items
    raise TypeError(type(v))
