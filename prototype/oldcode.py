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

from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB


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
    arm, thumb = Cs(CS_ARCH_ARM, CS_MODE_ARM), Cs(CS_ARCH_ARM, CS_MODE_THUMB)

    # Every pc-relative load of a literal holding a dealloc selref, with the call it feeds.
    literals = [ta + o for o in range(0, tsz - 3, 4) if struct.unpack_from('<I', text, o)[0] in dealloc]
    fixed = 0
    for lit in literals:
        users = []
        for md, step, pcadd in ((arm, 4, 8), (thumb, 2, 4)):
            lo = max(ta, lit - 4096)
            for a in range(lo, lit, step):
                o = a - ta
                ins = next(md.disasm(text[o:o + 4], a), None)
                if not ins or ins.mnemonic not in ('ldr', 'ldr.w') or '[pc' not in ins.op_str:
                    continue
                imm = 0
                if '#' in ins.op_str:
                    imm = int(ins.op_str.split('#')[-1].rstrip(']'), 0)
                if ((a + pcadd) & ~3) + imm != lit:
                    continue
                target = None
                for nxt in md.disasm(text[o:o + 64], a):
                    if nxt.mnemonic in ('bl', 'blx') and nxt.op_str.startswith('#'):
                        target = stubs.get(int(nxt.op_str[1:], 0))
                        break
                users.append(target)
        if users and all(t == '_objc_msgSend' for t in users):
            emu.write(lit, struct.pack('<I', release))
            fixed += 1
    if fixed:
        print(f'[oldcode] {fixed} direct -dealloc call(s) in the app now send -release')
