"""Fixes for app code that only ever worked on older iOS by luck.

Direct dealloc. Some old non-ARC apps send -dealloc to an object themselves instead of -release
(Resident Evil Degeneration's MainView drawRect: does [[UIImage alloc] initWithCGImage:],
drawInRect:, then [image dealloc]). That frees the object at once. On iOS 6, drawInRect: left
no other reference, so nothing noticed. On iOS 10, drawInRect: retains and autoreleases the
image, so the autorelease pool later releases freed memory and the app crashes in objc_release.

The fix is in the app's own code, before it runs: where the "dealloc" selector is loaded only
for a call through objc_msgSend (not objc_msgSendSuper, which is [super dealloc] and correct),
the load is pointed at the app's "release" selector reference instead. For an object nothing
else holds, release deallocates it exactly as before; for one something else holds, it waits.
"""
import struct


def _first_call(text, o, a, thumb):
    """Target of the first bl/blx within 64 bytes from text[o] (address a), or None. A small
    decoder of its own: the phone app has no disassembler."""
    end = min(len(text) - 4, o + 64)
    while o <= end:
        if not thumb:
            w = struct.unpack_from('<I', text, o)[0]
            imm = (w & 0xffffff) - ((w & 0x800000) << 1)
            if (w & 0x0f000000) == 0x0b000000 and w >> 28 != 0xf:
                return a + 8 + imm * 4
            if (w & 0xfe000000) == 0xfa000000:
                return a + 8 + imm * 4 + ((w >> 23) & 2)
            o, a = o + 4, a + 4
            continue
        h, h2 = struct.unpack_from('<HH', text, o)
        if h >> 11 in (0x1d, 0x1e, 0x1f):
            if (h & 0xf800) == 0xf000 and h2 & 0xc000 == 0xc000:
                sgn = (h >> 10) & 1
                i1 = 1 - (((h2 >> 13) & 1) ^ sgn)
                i2 = 1 - (((h2 >> 11) & 1) ^ sgn)
                imm = (sgn << 24) | (i1 << 23) | (i2 << 22) | ((h & 0x3ff) << 12) | ((h2 & 0x7ff) << 1)
                imm -= (imm & (1 << 24)) << 1
                return a + 4 + imm if h2 & 0x1000 else ((a + 4) & ~3) + imm
            o, a = o + 4, a + 4
        else:
            o, a = o + 2, a + 2
    return None


def _sections(data):
    out, o = {}, 28
    symtab = dysymtab = None
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        cmd, size = struct.unpack_from('<II', data, o)
        if cmd == 1:
            for j in range(struct.unpack_from('<I', data, o + 48)[0]):
                so = o + 56 + 68 * j
                name = data[so:so + 16].split(b'\0')[0].decode()
                addr, sz, off, _a, _r, _n, flags, r1, r2 = struct.unpack_from('<9I', data, so + 32)
                out[name] = (addr, sz, off, flags, r1, r2)
        elif cmd == 2:
            symtab = struct.unpack_from('<4I', data, o + 8)
        elif cmd == 0xb:
            dysymtab = struct.unpack_from('<18I', data, o + 8)
        o += size
    return out, symtab, dysymtab


def _stub_names(data, sects, symtab, dysymtab):
    names = {}
    if not symtab or not dysymtab:
        return names
    symoff, nsyms, stroff, _ = symtab
    indoff = dysymtab[12]
    for addr, sz, off, flags, r1, r2 in sects.values():
        if (flags & 0xff) != 0x8 or not r2:      # S_SYMBOL_STUBS
            continue
        for i in range(sz // r2):
            idx = struct.unpack_from('<I', data, indoff + 4 * (r1 + i))[0]
            if idx & 0xc0000000 or idx >= nsyms:
                continue
            strx = struct.unpack_from('<I', data, symoff + 12 * idx)[0]
            end = data.find(b'\0', stroff + strx)
            names[addr + i * r2] = data[stroff + strx:end].decode('latin1')
    return names


def fix_direct_dealloc(emu, exe):
    data = exe.data
    sects, symtab, dysymtab = _sections(data)
    if '__objc_selrefs' not in sects or '__text' not in sects:
        return

    def word(addr):
        for n, va, vs, fo, fs, ip in exe.segments:
            if va <= addr < va + fs:
                return struct.unpack_from('<I', data, fo + addr - va)[0]
        return None

    def cstr(addr):
        for n, va, vs, fo, fs, ip in exe.segments:
            if va <= addr < va + fs:
                s = fo + addr - va
                return data[s:data.find(b'\0', s, s + 64)]
        return b''

    sa, ss = sects['__objc_selrefs'][:2]
    refs = {a: cstr(word(a) or 0) for a in range(sa, sa + ss, 4)}
    dealloc = {a for a, s in refs.items() if s == b'dealloc'}
    release = next((a for a, s in refs.items() if s == b'release'), None)
    if not dealloc or release is None:
        return
    stubs = _stub_names(data, sects, symtab, dysymtab)
    ta, tsz, toff = sects['__text'][:3]
    text = data[toff:toff + tsz]

    # Every pc-relative load of a literal holding a dealloc selref, with the call it feeds.
    literals = [ta + o for o in range(0, tsz - 3, 4) if struct.unpack_from('<I', text, o)[0] in dealloc]
    fixed = 0
    for lit in literals:
        users = []
        lo = max(ta, lit - 4096)
        for a in range(lo & ~1, lit, 2):
            o = a - ta
            if o + 4 > tsz:
                break
            md = None          # 'arm' or 'thumb': a load of this literal at a
            w = struct.unpack_from('<I', text, o)[0]
            h, h2 = w & 0xffff, w >> 16
            # ARM ldr rt, [pc, #+-imm12]
            if not a & 3 and (w & 0x0f7f0000) == 0x051f0000 and \
                    a + 8 + ((w & 0xfff) if w & (1 << 23) else -(w & 0xfff)) == lit:
                md = 'arm'
            # Thumb ldr rt, [pc, #imm8*4] and ldr.w rt, [pc, #+-imm12]
            elif (h & 0xf800) == 0x4800 and ((a + 4) & ~3) + (h & 0xff) * 4 == lit:
                md = 'thumb'
            elif (h & 0xff7f) == 0xf85f and \
                    ((a + 4) & ~3) + ((h2 & 0xfff) if h & 0x80 else -(h2 & 0xfff)) == lit:
                md = 'thumb'
            if md is None:
                continue
            users.append(stubs.get(_first_call(text, o, a, md == 'thumb')))
        if users and all(t == '_objc_msgSend' for t in users):
            emu.write(lit, struct.pack('<I', release))
            fixed += 1
    if fixed:
        print(f'[oldcode] {fixed} direct -dealloc call(s) in the app now send -release')
