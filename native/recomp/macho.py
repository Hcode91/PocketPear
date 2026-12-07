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
        if struct.unpack_from('<I', data, 0)[0] == 0xbebafeca:      # fat: take the last ARM slice
            n = struct.unpack_from('>I', data, 4)[0]
            arch = [struct.unpack_from('>5I', data, 8 + 20 * i) for i in range(n)]
            off, size = arch[-1][2], arch[-1][3]
            data = data[off:off + size]
        self.data = data
        assert struct.unpack_from('<I', data, 0)[0] == 0xfeedface, 'not a 32-bit Mach-O'
        self.segments, self.sections, self.all_sections = [], {}, []
        self.symtab = self.dysymtab = None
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
        return out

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
