"""realloc as an iPhone OS 3/4 game saw it, on the iOS 10 frameworks.

Some games made for the first iPhones keep pointers into a buffer after realloc has moved it
elsewhere. On iPhone OS 3/4 (and on iOS 6) the old block's memory stayed as it was for a long
time, so the stale pointers still read the right bytes and the bug never showed. iOS 10's
allocator hands that memory out again almost at once, so the game reads whatever went there next.

Battlefield: Bad Company 2 is the example: its GUI text ("TOUCH THE SCREEN", every menu label)
is looked up through hash string entries in a resource buffer that realloc has moved; on iOS 10
the labels come out as random characters, or text layout asks for a gigabyte and the game stops.

For an app built only for armv6 (made before iOS 4.3, never run on a newer allocator) on iOS 7 or
later, the game's own realloc calls are answered here: a block that has to grow is copied to a new
one and the old one is kept for a while (up to OLD_BLOCKS_LIMIT bytes of them, oldest freed
first) instead of being freed at once. A block that is made smaller or still fits stays where it
is. Only the game's calls change (its lazy pointer to realloc); the frameworks keep the system's.
PP_NO_OLD_HEAP=1 turns it off.
"""
import collections
import os
import struct

from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1

from guestcall import InlineCalls
from imports import parse_binds

OLD_BLOCKS_LIMIT = 64 << 20

ARMV6 = 6


def lazy_pointers(exe, name):
    """The addresses of the executable's lazy pointers to the imported function name: from its
    dyld info, or (an app built before iOS 4.3 has none) from the indirect symbol table that
    __la_symbol_ptr sections index into."""
    d = exe.data
    segs = [s[1] for s in exe.segments]
    info = symtab = dysymtab = None
    lazy_sections = []
    o = 28
    for _ in range(struct.unpack_from('<I', d, 16)[0]):
        cmd, size = struct.unpack_from('<II', d, o)
        if cmd in (0x22, 0x80000022):
            info = struct.unpack_from('<10I', d, o + 8)
        elif cmd == 0x2:                                    # LC_SYMTAB
            symtab = struct.unpack_from('<4I', d, o + 8)
        elif cmd == 0xb:                                    # LC_DYSYMTAB
            dysymtab = struct.unpack_from('<18I', d, o + 8)
        elif cmd == 1:                                      # LC_SEGMENT
            for i in range(struct.unpack_from('<I', d, o + 48)[0]):
                so = o + 56 + 68 * i
                addr, sz = struct.unpack_from('<2I', d, so + 32)
                flags, reserved1 = struct.unpack_from('<2I', d, so + 56)
                if flags & 0xff == 0x7:                     # S_LAZY_SYMBOL_POINTERS
                    lazy_sections.append((addr, sz, reserved1))
        o += size
    if info and info[7]:
        return [addr for sym, _, addr in parse_binds(d, info[6], info[7], segs, True) if sym == name]
    if not (symtab and dysymtab):
        return []
    symoff, nsyms, stroff, _ = symtab
    indirect_off = dysymtab[12]
    out = []
    for addr, sz, first in lazy_sections:
        for i in range(sz // 4):
            sym = struct.unpack_from('<I', d, indirect_off + 4 * (first + i))[0]
            if sym & 0xc0000000 or sym >= nsyms:            # INDIRECT_SYMBOL_LOCAL / _ABS
                continue
            strx = struct.unpack_from('<I', d, symoff + 12 * sym)[0]
            end = d.index(b'\0', stroff + strx)
            if d[stroff + strx:end].decode('latin-1') == name:
                out.append(addr + 4 * i)
    return out


class OldHeap:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.kept = collections.deque()       # (address, size), oldest first
        self.kept_bytes = 0
        self.moved = 0

    def wanted(self, exe):
        return (getattr(self.emu, 'ios', 6) >= 7 and exe.cpusub == ARMV6
                and not os.environ.get('PP_NO_OLD_HEAP'))

    def install(self, exe, stubs):
        if not self.wanted(exe):
            return
        get = self.emu.syms.get
        self.malloc = get('_malloc (libsystem_malloc.dylib)')
        self.free = get('_free (libsystem_malloc.dylib)')
        self.size_of = get('_malloc_size (libsystem_malloc.dylib)')
        self.realloc = get('_realloc (libsystem_malloc.dylib)')
        self.move = next((a for a in (get('__platform_memmove (libsystem_platform.dylib)'),
                                      get('_memmove (libsystem_c.dylib)')) if a is not None), None)
        if None in (self.malloc, self.free, self.size_of, self.realloc, self.move):
            return
        slots = lazy_pointers(exe, '_realloc')
        if not slots:
            return
        self.calls = InlineCalls(self.emu, stubs)
        page = self.emu.find_free(0x1000)
        self.emu.map(page, 0x1000)
        stubs.replace(page, self.on_realloc, False)
        for a in slots:
            self.emu.w32(a, page)
        print(f'[oldheap] the game\'s realloc keeps moved blocks for a while (an armv6 app on iOS {self.emu.ios})')

    def on_realloc(self):
        p = self.uc.reg_read(UC_ARM_REG_R0)
        n = self.uc.reg_read(UC_ARM_REG_R1)
        self.calls.run(self.grow(p, n))

    def grow(self, p, n):
        if p == 0 or n == 0:
            r, _ = yield (self.realloc, [p, n])
            return r
        old, _ = yield (self.size_of, [p])
        if old == 0:                       # not a malloc block: the system's realloc decides
            r, _ = yield (self.realloc, [p, n])
            return r
        if n <= old:
            return p
        new, _ = yield (self.malloc, [n])
        if new == 0:
            return 0
        yield (self.move, [new, p, old])
        self.kept.append((p, old))
        self.kept_bytes += old
        self.moved += 1
        while self.kept_bytes > OLD_BLOCKS_LIMIT and self.kept:
            q, s = self.kept.popleft()
            self.kept_bytes -= s
            yield (self.free, [q])
        return new
