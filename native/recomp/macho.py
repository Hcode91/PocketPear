"""Reads a 32-bit ARM Mach-O executable: segments, sections, symbols, and what each import
slot (symbol stub, lazy and non-lazy pointer) is bound to."""
import struct

LC_SEGMENT, LC_SYMTAB, LC_DYSYMTAB = 1, 2, 0xb
INDIRECT_SYMBOL_LOCAL, INDIRECT_SYMBOL_ABS = 0x80000000, 0x40000000


class Section:
    def __init__(self, seg, name, addr, size, offset, flags, r1, r2):
        self.seg, self.name, self.addr, self.size, self.offset = seg, name, addr, size, offset
        self.flags, self.reserved1, self.reserved2 = flags, r1, r2

    @property
    def type(self):
        return self.flags & 0xff


class MachO:
    def __init__(self, data):
        self.slice_offset = 0
        if struct.unpack_from('<I', data, 0)[0] == 0xbebafeca:
            # fat: the armv6 slice when there is one (the decoder covers armv6 code; an armv7 slice
            # uses movw/movt and other v7 forms), else the last slice. The runtime loads the same one.
            n = struct.unpack_from('>I', data, 4)[0]
            arch = [struct.unpack_from('>5I', data, 8 + 20 * i) for i in range(n)]
            pick = next((x for x in arch if x[0] == 12 and x[1] == 6), arch[-1])
            off, size = pick[2], pick[3]
            self.slice_offset = off
            data = data[off:off + size]
        self.data = data
        assert struct.unpack_from('<I', data, 0)[0] == 0xfeedface, 'not a 32-bit Mach-O'
        self.segments, self.sections, self.all_sections = [], {}, []
        self.symtab = self.dysymtab = self.dyld_info = None
        self.bind_addends = []      # binds with an addend (C++ typeinfo vtables): not bound yet
        o = 28
        for _ in range(struct.unpack_from('<I', data, 16)[0]):
            cmd, size = struct.unpack_from('<II', data, o)
            if cmd == LC_SEGMENT:
                name = data[o + 8:o + 24].split(b'\0')[0].decode()
                va, vs, fo, fs = struct.unpack_from('<4I', data, o + 24)
                self.segments.append((name, va, vs, fo, fs))
                for j in range(struct.unpack_from('<I', data, o + 48)[0]):
                    so = o + 56 + 68 * j
                    sname = data[so:so + 16].split(b'\0')[0].decode()
                    addr, sz, off, _a, _r, _n, flags, r1, r2 = struct.unpack_from('<9I', data, so + 32)
                    sec = Section(name, sname, addr, sz, off, flags, r1, r2)
                    self.all_sections.append(sec)
                    self.sections.setdefault(sname, sec) if name == '__TEXT' else self.sections.__setitem__(sname, sec) if sname not in self.sections or name != '__TEXT' else None
            elif cmd == LC_SYMTAB:
                self.symtab = struct.unpack_from('<4I', data, o + 8)
            elif cmd == LC_DYSYMTAB:
                self.dysymtab = struct.unpack_from('<18I', data, o + 8)
            elif cmd in (0x22, 0x80000022):                  # LC_DYLD_INFO(_ONLY)
                self.dyld_info = struct.unpack_from('<10I', data, o + 8)
            o += size
        self._read_symbols()

    def _read_symbols(self):
        symoff, nsyms, stroff, _ = self.symtab
        self.symbols = []           # (name, value, type, sect, desc)
        for i in range(nsyms):
            sx, typ, sect, desc, val = struct.unpack_from('<IBBhI', self.data, symoff + 12 * i)
            end = self.data.find(b'\0', stroff + sx)
            self.symbols.append((self.data[stroff + sx:end].decode('latin1'), val, typ, sect, desc & 0xffff))

    def file_offset(self, addr):
        for name, va, vs, fo, fs in self.segments:
            if va <= addr < va + fs:
                return fo + addr - va
        return None

    def u32(self, addr):
        off = self.file_offset(addr)
        return None if off is None else struct.unpack_from('<I', self.data, off)[0]

    def u16(self, addr):
        off = self.file_offset(addr)
        return None if off is None or off + 2 > len(self.data) else struct.unpack_from('<H', self.data, off)[0]

    def own_definitions(self):
        """{name: address} of the external symbols the image defines itself; a Thumb function's address
        has bit 0 set, as dyld binds it."""
        out = {}
        for name, val, typ, sect, desc in self.symbols:
            if not typ & 0xe0 and typ & 0xe == 0xe and typ & 1:
                out.setdefault(name, val | (1 if desc & 8 else 0))
        return out

    def thumb_functions(self):
        """Entries in __text the symbol table marks as Thumb (N_ARM_THUMB_DEF)."""
        text = self.sections['__text']
        return {val & ~1 for name, val, typ, sect, desc in self.symbols
                if not typ & 0xe0 and typ & 0xe == 0xe and desc & 8 and text.addr <= val < text.addr + text.size}

    def cstr(self, addr):
        off = self.file_offset(addr)
        if off is None:
            return None
        return self.data[off:self.data.find(b'\0', off)].decode('latin1')

    def imports(self):
        """{slot address: (kind, symbol name)} for symbol stubs ('stub') and lazy / non-lazy
        pointers ('ptr')."""
        out = {}
        indoff = self.dysymtab[12]
        for s in self.sections.values():
            if s.type == 0x8 and s.reserved2:                 # S_SYMBOL_STUBS
                kind, step = 'stub', s.reserved2
            elif s.type in (0x6, 0x7):                        # non-lazy / lazy pointers
                kind, step = 'ptr', 4
            else:
                continue
            for i in range(s.size // step):
                idx = struct.unpack_from('<I', self.data, indoff + 4 * (s.reserved1 + i))[0]
                if idx & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS):
                    continue
                out[s.addr + i * step] = (kind, self.symbols[idx][0])
        # Binaries for iOS 3.1 and later list their other symbol references (class pointers in the
        # Objective-C data, constants) in dyld's bind table instead of as relocations.
        if self.dyld_info:
            for name, addr, addend in self.binds(self.dyld_info[2], self.dyld_info[3]):
                if addr not in out and addend == 0:
                    out[addr] = ('ptr', name)
                elif addend:
                    self.bind_addends.append((addr, name, addend))
        return out

    def binds(self, start, size):
        """(symbol, address, addend) for every entry of a dyld bind table (not the lazy one)."""
        def uleb(p):
            v = s = 0
            while True:
                b = d[p]; p += 1
                v |= (b & 0x7f) << s; s += 7
                if not b & 0x80:
                    return v, p

        def sleb(p):
            v = s = 0
            while True:
                b = d[p]; p += 1
                v |= (b & 0x7f) << s; s += 7
                if not b & 0x80:
                    return (v - (1 << s) if b & 0x40 else v), p
        d, out, p, end = self.data, [], start, start + size
        bases = [va for name, va, vs, fo, fs in self.segments]
        sym, seg, off, addend = None, 0, 0, 0

        def at():
            return (bases[seg] + off) & 0xffffffff if seg < len(bases) else None
        while p < end:
            b = d[p]; p += 1
            op, imm = b & 0xf0, b & 0x0f
            if op == 0x00:
                break
            elif op in (0x10, 0x30, 0x50):
                pass
            elif op == 0x20:
                _, p = uleb(p)
            elif op == 0x40:
                e = d.index(b'\0', p)
                sym = d[p:e].decode('latin1'); p = e + 1
            elif op == 0x60:
                addend, p = sleb(p)
            elif op == 0x70:
                seg = imm; off, p = uleb(p)
            elif op == 0x80:
                v, p = uleb(p); off = (off + v) & 0xffffffff
            elif op == 0x90:
                out.append((sym, at(), addend)); off += 4
            elif op == 0xa0:
                out.append((sym, at(), addend)); v, p = uleb(p); off = (off + 4 + v) & 0xffffffff
            elif op == 0xb0:
                out.append((sym, at(), addend)); off += 4 + imm * 4
            elif op == 0xc0:
                n, p = uleb(p); skip, p = uleb(p)
                for _ in range(n):
                    out.append((sym, at(), addend)); off += 4 + skip
            else:
                raise ValueError(f'bind opcode {b:#x}')
        return [x for x in out if x[1] is not None]

    def functions(self):
        """{address: name} of the functions in __text (from the symbol table)."""
        text = self.sections['__text']
        out = {}
        for name, val, typ, sect, desc in self.symbols:
            if typ & 0xe0:          # stabs
                continue
            if typ & 0xe == 0xe and text.addr <= val < text.addr + text.size:
                out.setdefault(val, name)
        return out
