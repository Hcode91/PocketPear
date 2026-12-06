"""Slide info v2 of a dyld shared cache (iOS 10): the fixups the kernel applies to the cache's
writable data mapping when it maps it.

From iOS 10 on, each pointer in that mapping is stored as an offset from the cache's base with a
"delta" to the next pointer in the same page packed into its top bits (delta_mask), so the
pointers form a chain per page. Until the chain is walked and each value is rewritten as
value_add + offset, every pointer there is wrong (dyld crashed writing to 0x3d71c088). iOS 6
caches use slide info v1, whose pointers are already absolute, so nothing is done for them.
"""
import struct


def header_slide_info(cache):
    """(slide info bytes, data mapping (address, size, file offset)) or None if not v2."""
    mo, mc = struct.unpack_from('<II', cache, 16)
    so, ss = struct.unpack_from('<QQ', cache, 0x38)
    if not so or not ss or mc < 2:
        return None
    info = bytes(cache[so:so + ss])
    if struct.unpack_from('<I', info, 0)[0] != 2:
        return None
    addr, size, fileoff = struct.unpack_from('<QQQ', cache, mo + 32)     # mapping 1: the data
    return info, (addr, size, fileoff)


def apply(cache):
    """Rewrites the data mapping's pointers in cache (a bytearray of the whole file) in place.
    Returns how many pointers were fixed, 0 when the cache has no v2 slide info."""
    found = header_slide_info(cache)
    if not found:
        return 0
    info, (addr, size, fileoff) = found
    (_, page_size, starts_off, starts_count, extras_off, extras_count,
     delta_mask, value_add) = struct.unpack_from('<6IQQ', info, 0)
    delta_shift = (delta_mask & -delta_mask).bit_length() - 1 - 2     # deltas count 4-byte units
    value_mask = ~delta_mask & 0xffffffff
    starts = struct.unpack_from(f'<{starts_count}H', info, starts_off)
    extras = struct.unpack_from(f'<{extras_count}H', info, extras_off) if extras_count else ()
    words = memoryview(cache).cast('B')[fileoff:fileoff + size].cast('I')
    fixed = 0

    def chain(page, off):
        nonlocal fixed
        i = (page * page_size + off) >> 2
        while True:
            raw = words[i]
            delta = (raw & delta_mask) >> delta_shift
            value = raw & value_mask
            if value:
                value = (value + value_add) & 0xffffffff
            words[i] = value
            fixed += 1
            if not delta:
                return
            i += delta >> 2

    NO_REBASE, EXTRA, END = 0x4000, 0x8000, 0x8000
    for page, start in enumerate(starts):
        if start == NO_REBASE:
            continue
        if start & EXTRA:
            j = start & 0x3fff
            while True:
                e = extras[j]
                chain(page, (e & 0x3fff) * 4)
                if e & END:
                    break
                j += 1
        else:
            chain(page, start * 4)
    words.release()
    return fixed
