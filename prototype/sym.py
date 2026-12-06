"""Symbol names for addresses in the shared cache, dyld and the app, for backtraces."""
import bisect
import struct


class Symbols:
    def __init__(self):
        self.addrs, self.names = [], []
        self.thumb = set()        # addresses of functions defined as Thumb (N_ARM_THUMB_DEF)
        self.defined = set()      # every name an image defines, aliases (N_INDR) included

    def add_macho(self, data, slide=0, file_base=0, image_name=''):
        """data is the whole file (or cache); the header is at file offset 0 for a plain
        Mach-O, or at the image's location for a cache image (file_base)."""
        magic, ct, cs, ft, ncmds, _, fl = struct.unpack_from('<7I', data, file_base)
        if magic != 0xfeedface:
            return
        o = file_base + 28
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('<II', data, o)
            if cmd in (0x22, 0x80000022):   # LC_DYLD_INFO: the export trie names what the image
                # exports; iOS 10 re-exports some (memcpy, memset...) only there, not in its symtab
                eoff, esize = struct.unpack_from('<II', data, o + 40)
                if eoff and esize:
                    self.defined.update(export_names(data, eoff, esize))
            if cmd == 2:   # LC_SYMTAB
                symoff, nsyms, stroff, strsize = struct.unpack_from('<4I', data, o + 8)
                for i in range(nsyms):
                    strx, ntype, sect, desc, value = struct.unpack_from('<IBBhI', data, symoff + 12 * i)
                    if ntype & 0xe0 or (ntype & 0x0e) not in (0x0e, 0x0a, 0x02):
                        continue
                    end = data.find(b'\0', stroff + strx)
                    name = data[stroff + strx:end].decode('utf-8', 'replace')
                    self.defined.add(name)
                    if (ntype & 0x0e) != 0x0e or not value:
                        continue
                    self.addrs.append(value + slide)
                    if desc & 0x8:
                        self.thumb.add(value + slide)
                    self.names.append(name + (f' ({image_name})' if image_name else ''))
            o += size

    def add_objc(self, read32, read_cstr, sections, image_name=''):
        """Name Objective-C method implementations: -[Class sel] / +[Class sel]. sections are
        (address, size) of each __objc_classlist; read32/read_cstr read virtual addresses."""
        n = 0
        for addr, size in sections:
            for i in range(size // 4):
                try:
                    cls = read32(addr + 4 * i)
                except Exception:
                    continue
                for meta in (False, True):
                    # Naming is only for logs, so a class this firmware's cache doesn't hold (its
                    # pointer leads outside the cache) is skipped rather than stopping the game.
                    try:
                        c = read32(cls) if meta else cls      # the metaclass is the class's isa
                        ro = read32(c + 16) & ~3
                        name = read_cstr(read32(ro + 16))
                        mlist = read32(ro + 20)
                        if not mlist:
                            continue
                        entsize, count = read32(mlist) & ~3, read32(mlist + 4)
                    except Exception:
                        continue
                    if entsize != 12 or count > 10000:
                        continue
                    for j in range(count):
                        e = mlist + 8 + 12 * j
                        try:
                            sel = read_cstr(read32(e))
                            imp = read32(e + 8)
                        except Exception:
                            continue
                        if imp:
                            self.addrs.append(imp & ~1)
                            if imp & 1:
                                self.thumb.add(imp & ~1)
                            self.names.append(f'{"+" if meta else "-"}[{name} {sel}]' + (f' ({image_name})' if image_name else ''))
                            n += 1
        return n

    @staticmethod
    def sections(data, file_base, want):
        """(addr, size) of the sections named want in a 32-bit Mach-O header at file_base."""
        out = []
        magic, ct, cs, ft, ncmds, _, fl = struct.unpack_from('<7I', data, file_base)
        o = file_base + 28
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('<II', data, o)
            if cmd == 1:   # LC_SEGMENT
                nsects, = struct.unpack_from('<I', data, o + 48)
                for k in range(nsects):
                    so = o + 56 + 68 * k
                    sect = data[so:so + 16].split(b'\0')[0]
                    addr, sz = struct.unpack_from('<II', data, so + 32)
                    if sect == want:
                        out.append((addr, sz))
            o += size
        return out

    # Adds every image in the dyld shared cache (Apple's frameworks), with its symbols and
    # Objective-C methods, at their addresses in the cache.
    def add_cache(self, cache):
        mo, mc, io, ic = struct.unpack_from('<4I', cache, 16)
        maps = [struct.unpack_from('<QQQ', cache, mo + 32 * i) for i in range(mc)]
        def file_off(addr):
            for a, s, f in maps:
                if a <= addr < a + s:
                    return addr - a + f
        for i in range(ic):
            addr, mtime, inode, path_off, _ = struct.unpack_from('<QQQII', cache, io + 32 * i)
            path = cache[path_off:cache.find(b'\0', path_off)].decode()
            off = file_off(addr)
            if off is not None:
                self.add_macho(cache, 0, off, path.rsplit('/', 1)[-1])
                secs = self.sections(cache, off, b'__objc_classlist')
                if secs:
                    def r32(a):
                        fo = file_off(a)
                        if fo is None:
                            raise ValueError(a)
                        return struct.unpack_from('<I', cache, fo)[0]
                    def rstr(a):
                        fo = file_off(a)
                        if fo is None:
                            raise ValueError(a)
                        return cache[fo:cache.find(b'\0', fo)].decode('utf-8', 'replace')
                    try:                    # names for logs only: never stop the game over them
                        self.add_objc(r32, rstr, secs, path.rsplit('/', 1)[-1])
                    except Exception as e:
                        print(f'[sym] skipped Objective-C names in {path}: {e!r}')

    def finish(self):
        order = sorted(range(len(self.addrs)), key=self.addrs.__getitem__)
        self.addrs = [self.addrs[i] for i in order]
        self.names = [self.names[i] for i in order]

    def name(self, addr):
        addr &= ~1
        i = bisect.bisect_right(self.addrs, addr) - 1
        if i < 0:
            return f'{addr:#x}'
        return f'{self.names[i]}+{addr - self.addrs[i]:#x}'

def export_names(data, start, size):
    """Every name in a Mach-O export trie (data[start:start + size])."""
    def uleb(p):
        v = sh = 0
        while True:
            b = data[p]; p += 1
            v |= (b & 0x7f) << sh; sh += 7
            if b < 0x80:
                return v, p
    out, stack = [], [(0, '')]
    seen = set()
    while stack:
        off, prefix = stack.pop()
        if off in seen or off >= size:
            continue
        seen.add(off)
        p = start + off
        term, p = uleb(p)
        if term:
            out.append(prefix)
        p += term
        n = data[p]; p += 1
        for _ in range(n):
            e = data.index(0, p)
            edge = bytes(data[p:e]).decode('utf-8', 'replace')
            child, p = uleb(e + 1)
            stack.append((child, prefix + edge))
    return out
