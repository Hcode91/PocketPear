"""Symbol names for addresses in the shared cache, dyld and the app, for backtraces."""
import bisect
import struct
from array import array


class Symbols:
    """Kept compact: iOS 10's cache names 2.6 million functions and methods, and as Python
    strings and lists they took about 500 MB, too much for a phone. Names are one byte string
    (base names, without the image), with per-symbol arrays for the address, image and Thumb bit.

    Lookups: syms.get('-[UIView frame] (UIKit)') / syms['...'] / '...' in syms by full name,
    and syms.fn['_CFRelease'] by name alone (any image). Both answer the lowest address, as the
    dicts built with setdefault did. syms.names and syms.addrs still read as sequences."""
    def __init__(self):
        self.addrs = array('I')
        self._off = array('I')         # name start in _blob
        self._img = array('H')         # index into images ('' = no image)
        self._thumbs = bytearray()     # 1 where the symbol is Thumb
        self._blob = bytearray()
        self.images, self._image_ids = [''], {'': 0}
        self.defined = set()      # every name an image defines, aliases (N_INDR) included
        self.names = NameList(self)
        self.thumb = ThumbSet(self)
        self.fn = BaseNames(self)
        self._by_hash = None

    def _add(self, addr, name, image_name, thumb):
        i = self._image_ids.get(image_name)
        if i is None:
            i = self._image_ids[image_name] = len(self.images)
            self.images.append(image_name)
        self.addrs.append(addr)
        self._off.append(len(self._blob))
        self._blob += name.encode('utf-8', 'replace') + b'\0'
        self._img.append(i)
        self._thumbs.append(1 if thumb else 0)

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
                    self._add(value + slide, name, image_name, desc & 0x8)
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
                            self._add(imp & ~1, f'{"+" if meta else "-"}[{name} {sel}]', image_name, imp & 1)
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
        self.addrs = array('I', [self.addrs[i] for i in order])
        self._off = array('I', [self._off[i] for i in order])
        self._img = array('H', [self._img[i] for i in order])
        self._thumbs = bytearray(self._thumbs[i] for i in order)
        del order
        # name hashes, sorted, for lookups by name: (hash << 32 | index) in one array
        keys = array('q')
        blob, off = self._blob, self._off
        for i in range(len(off)):
            o = off[i]
            keys.append(((hash(bytes(blob[o:blob.index(0, o)])) & 0x7fffffff) << 32) | i)
        self._by_hash = array('q', sorted(keys))

    def _base(self, i):
        o = self._off[i]
        return self._blob[o:self._blob.index(0, o)].decode('utf-8', 'replace')

    def full(self, i):
        img = self.images[self._img[i]]
        return self._base(i) + (f' ({img})' if img else '')

    def _indices(self, base):
        """Indices (lowest address first) of the symbols whose name without the image is base."""
        key = base.encode('utf-8', 'replace')
        h = hash(key) & 0x7fffffff
        t = self._by_hash
        j = bisect.bisect_left(t, h << 32)
        out = []
        while j < len(t) and t[j] >> 32 == h:
            i = t[j] & 0xffffffff
            o = self._off[i]
            if self._blob[o:o + len(key) + 1] == key + b'\0':
                out.append(i)
            j += 1
        out.sort()
        return out

    def get(self, full, default=None):
        base, img = full, ''
        if full.endswith(')') and ' (' in full:
            b, _, i = full[:-1].rpartition(' (')
            if i in self._image_ids:
                base, img = b, i
        want = self._image_ids.get(img)
        for i in self._indices(base):
            if self._img[i] == want:
                return self.addrs[i]
        return default

    def __getitem__(self, full):
        a = self.get(full)
        if a is None:
            raise KeyError(full)
        return a

    def __contains__(self, full):
        return self.get(full) is not None

    def in_image(self, image):
        """(name without the image, address) for each symbol of one image, lowest address first."""
        k = self._image_ids.get(image)
        if k is None:
            return
        img = self._img
        for i in range(len(img)):
            if img[i] == k:
                yield self._base(i), self.addrs[i]

    def name(self, addr):
        addr &= ~1
        i = bisect.bisect_right(self.addrs, addr) - 1
        if i < 0:
            return f'{addr:#x}'
        return f'{self.full(i)}+{addr - self.addrs[i]:#x}'


class NameList:
    """syms.names: the full names ('name (image)') in address order, read on demand."""
    def __init__(self, syms):
        self.s = syms

    def __len__(self):
        return len(self.s.addrs)

    def __getitem__(self, i):
        return self.s.full(i)

    def __iter__(self):
        for i in range(len(self.s.addrs)):
            yield self.s.full(i)


class ThumbSet:
    """syms.thumb: 'addr in syms.thumb' is true when a symbol at addr is Thumb code."""
    def __init__(self, syms):
        self.s = syms

    def __contains__(self, addr):
        s = self.s
        i = bisect.bisect_left(s.addrs, addr)
        while i < len(s.addrs) and s.addrs[i] == addr:
            if s._thumbs[i]:
                return True
            i += 1
        return False


class BaseNames:
    """syms.fn: name without the image -> lowest address with that name in any image."""
    def __init__(self, syms):
        self.s = syms

    def get(self, base, default=None):
        ix = self.s._indices(base)
        return self.s.addrs[ix[0]] if ix else default

    def __getitem__(self, base):
        a = self.get(base)
        if a is None:
            raise KeyError(base)
        return a

    def __contains__(self, base):
        return self.get(base) is not None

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
            e = data.find(b"\0", p)
            edge = bytes(data[p:e]).decode('utf-8', 'replace')
            child, p = uleb(e + 1)
            stack.append((child, prefix + edge))
    return out
