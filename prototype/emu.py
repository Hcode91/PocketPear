#!/usr/bin/env python3
"""iOS userland emulator prototype.

Runs an iOS app's own ARM code together with Apple's real dyld and system frameworks
(from a firmware root filesystem the user supplies) under a CPU emulator. Only the
kernel is imitated: BSD system calls, Mach traps and the commpage.

Usage: emu.py <rootfs> <app bundle dir> [max instructions]
"""
import bisect
import os
import struct
import sys
import time

from unicorn import (Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_INTR, UC_HOOK_MEM_UNMAPPED,
                     UC_PROT_ALL, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC, UC_HOOK_CODE)
from unicorn.arm_const import *
from sched import CLOCK

PAGE = 0x1000
STACK_TOP = 0x2f000000
STACK_SIZE = 0x100000 * 8
COMMPAGE = 0xffff1000      # iOS 6 ARM commpage base
COMMPAGE_IOS10 = 0xffff4000   # where 32-bit iOS 9 and later keep it

def align_down(x): return x & ~(PAGE - 1)
def align_up(x): return (x + PAGE - 1) & ~(PAGE - 1)


# Just enough of a 32-bit Mach-O file (the app's executable, dyld) to load it: its segments, entry
# point and the dynamic linker it names.
class UnsupportedGame(Exception):
    """A game PocketPear can't run at all; the message is for the player."""


ONLY_64_BIT = ("This game only has 64-bit iPhone code. PocketPear emulates 32-bit iPhones (up to the iPhone 5), so it can't run games made only for 64-bit iPhones.")


def check_runnable(head):
    """Raises UnsupportedGame when an executable (its first bytes are enough) has no 32-bit ARM code."""
    magic = struct.unpack_from('<I', head, 0)[0]
    if magic in (0xfeedfacf, 0xcffaedfe):
        raise UnsupportedGame(ONLY_64_BIT)
    if magic == 0xbebafeca:
        n = struct.unpack_from('>I', head, 4)[0]
        if not any(struct.unpack_from('>I', head, 8 + 20 * i)[0] == 12 for i in range(min(n, 16))):
            raise UnsupportedGame(ONLY_64_BIT)


class MachO:
    def __init__(self, data):
        check_runnable(data[:4096])
        self.slice_offset = 0
        if struct.unpack_from('<I', data, 0)[0] == 0xbebafeca:
            # A fat (universal) file: the kernel runs the slice that suits the CPU best. The
            # emulated phone is an iPhone 5 (armv7s); 64-bit slices can't run on it.
            n = struct.unpack_from('>I', data, 4)[0]
            archs = [struct.unpack_from('>5I', data, 8 + 20 * i) for i in range(n)]
            rank = {11: 0, 9: 1, 6: 2}     # CPU subtype: armv7s, armv7, armv6
            arm = [a for a in archs if a[0] == 12]
            assert arm, 'no 32-bit ARM code in this file'
            cpu, sub, off, size, _ = min(arm, key=lambda a: rank.get(a[1], 3))
            self.slice_offset = off
            data = data[off:off + size]
            print(f'[emu] universal executable: using its {({11: "armv7s", 9: "armv7", 6: "armv6"}).get(sub, sub)} code')
        self.data = data
        magic, self.cputype, self.cpusub, self.filetype, ncmds, _, self.flags = struct.unpack_from('<7I', data, 0)
        assert magic == 0xfeedface, hex(magic)
        self.segments, self.entry, self.dylinker = [], None, None
        o = 28
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('<II', data, o)
            if cmd == 1:
                name = data[o + 8:o + 24].split(b'\0')[0].decode()
                va, vs, fo, fs, maxp, initp = struct.unpack_from('<6I', data, o + 24)
                self.segments.append((name, va, vs, fo, fs, initp))
            elif cmd == 5:
                self.entry = struct.unpack_from('<I', data, o + 16 + 15 * 4)[0]
            elif cmd == 0xe:
                off = struct.unpack_from('<I', data, o + 8)[0]
                self.dylinker = data[o + off:o + size].split(b'\0')[0].decode()
            o += size


WATCH_ADDR = int(os.environ['WATCH'], 16) if os.environ.get('WATCH') else None
CONTAINER = '/var/mobile/Applications/00000000-0000-0000-0000-000000000001'


def _random_file():
    # A fixed stream of random bytes, so runs repeat; PP_REALTIME uses the host's.
    if os.environ.get('PP_REALTIME'):
        return '/dev/urandom'
    import tempfile
    p = os.path.join(tempfile.gettempdir(), 'pocketpear-random.bin')
    if not os.path.exists(p):
        import random
        open(p, 'wb').write(random.Random(1).randbytes(1 << 20))
    return p


DEVICES = {'/dev/urandom': _random_file, '/dev/random': _random_file, '/dev/null': lambda: '/dev/null',
           '/dev/zero': lambda: '/dev/zero'}


# One run of one app. Holds the CPU (cpu.py), guest memory, the kernel (kernel.py) and everything
# installed over Apple's frameworks (GL, UIKit drawing, movies, audio, keychain...). setup() loads
# the app the way the kernel does on a device (its executable, dyld and the shared cache) and run()
# runs it until it exits. Guest paths are mapped to host ones here: the app's bundle, its data
# container (Documents, Library, tmp) and the firmware's root file system.
class Emulator:
    def __init__(self, rootfs, app_dir):
        self.rootfs = os.path.realpath(rootfs)
        self.app_dir = os.path.realpath(app_dir)    # a symlinked bundle would show the host path to lstat
        self.app_guest = CONTAINER + '/' + os.path.basename(self.app_dir)
        # The firmware's iOS version (6 for 6.1.4, 10 for 10.3.4): a few kernel interfaces differ.
        import plistlib as _pl
        try:
            ver = _pl.load(open(os.path.join(self.rootfs, 'System/Library/CoreServices/SystemVersion.plist'), 'rb'))['ProductVersion']
        except Exception:
            ver = '6.1.4'
        self.ios_version = tuple(int(x) for x in ver.split('.') if x.isdigit())
        self.ios = self.ios_version[0]
        print(f'[emu] firmware iOS {ver}')
        # The app's data container: Documents, Library and tmp live on the host, per app.
        name = os.path.basename(self.app_dir).rsplit('.', 1)[0]
        import plistlib
        try:
            info = plistlib.load(open(os.path.join(self.app_dir, 'Info.plist'), 'rb'))
        except Exception:
            info = {}
        self.bundle_id = info.get('CFBundleIdentifier')
        self.info = info
        # An iPhone 5 runs apps made before it (no 568-point launch image) letterboxed, on a
        # 320x480-point screen; their code may assume that size (a game that presents only once
        # its drawing has covered the screen, say).
        launch = [str(i.get('UILaunchImageSize', '')) for i in info.get('UILaunchImages') or []]
        self.tall = os.path.exists(os.path.join(self.app_dir, 'Default-568h@2x.png')) or any('568' in l for l in launch)
        self.screen_points = (320, 568 if self.tall else 480)
        self.screen_scale = 2
        # An app made only for the iPad (UIDeviceFamily 2 without 1) is laid out for a 1024x768
        # screen and picks its iPad nibs and artwork by the device it finds; on an iPhone's
        # screen it shows a corner of its picture. Such an app runs as on an iPad 2.
        family = info.get('UIDeviceFamily') or [1]
        family = {int(f) for f in (family if isinstance(family, list) else [family]) if str(f).strip().isdigit()}
        self.ipad = 2 in family and 1 not in family
        if self.ipad:
            self.tall = False
            self.screen_points = (768, 1024)
            self.screen_scale = 1
        self.container = os.path.join(os.environ.get('PP_DATA', os.path.expanduser('~/.pocketpear')), name)
        for d in ('Documents', 'Library/Preferences', 'Library/Caches', 'tmp'):
            os.makedirs(os.path.join(self.container, d), exist_ok=True)
        from cpu import make_cpu
        self.uc = make_cpu()
        self.mapped = []                      # (start, end) host bookkeeping for mmap
        self.next_mmap = 0x40000000           # anonymous mmap region search start
        self.stack_top = 0x19000000 if self.ios >= 9 else STACK_TOP   # see setup()
        self.trace_sys = bool(os.environ.get('TRACE_SYS'))
        self.trace = os.environ.get('TRACE')
        from kernel import Kernel
        self.kernel = Kernel(self)

    # -------------------------------------------------------------- memory
    # self.mapped is kept sorted by start and never overlaps, so a search walks the gaps
    def is_free(self, start, size):
        end = start + size
        i = bisect.bisect_right(self.mapped, (start, 1 << 64)) - 1
        if i >= 0 and self.mapped[i][1] > start:
            return False
        return i + 1 >= len(self.mapped) or self.mapped[i + 1][0] >= end

    # Maps guest memory at a page-aligned range, skipping parts already mapped. self.mapped is the
    # sorted list of mapped ranges.
    def map(self, start, size, prot=UC_PROT_ALL):
        start, size = align_down(start), align_up(size + (start & (PAGE - 1)))
        end = start + size
        # map the parts of [start, end) that are not mapped yet
        holes, a = [], start
        i = max(0, bisect.bisect_right(self.mapped, (start, 1 << 64)) - 1)
        while a < end and i < len(self.mapped):
            s, e = self.mapped[i]
            if e <= a:
                i += 1; continue
            if s >= end:
                break
            if s > a:
                holes.append((a, s))
            a = max(a, e)
            i += 1
        if a < end:
            holes.append((a, end))
        for a, b in holes:
            self.uc.mem_map(a, b - a, prot)
            bisect.insort(self.mapped, (a, b))

    # Unmaps guest memory, splitting any mapped range that is only partly covered.
    def unmap(self, start, size):
        start, end = align_down(start), align_up(start + size)
        if os.environ.get('WATCH') and start <= int(os.environ['WATCH'], 16) < end:
            print(f'[watch] unmap {start:#x}-{end:#x} lr={self.syms.name(self.uc.reg_read(UC_ARM_REG_LR))}')
            self.backtrace(8)
        new = []
        for s, e in self.mapped:
            if e <= start or s >= end:
                new.append((s, e)); continue
            lo, hi = max(s, start), min(e, end)
            self.uc.mem_unmap(lo, hi - lo)
            if s < lo: new.append((s, lo))
            if hi < e: new.append((hi, e))
        self.mapped = sorted(new)

    # The first free guest address range of this size, at or after hint (by default the mmap search
    # start), on 64 KB steps.
    def find_free(self, size, hint=None):
        size = align_up(size)
        base = align_up(hint) if hint else self.next_mmap
        step = PAGE * 16                              # candidates stay on 64 KB steps from base
        a = base
        i = max(0, bisect.bisect_right(self.mapped, (a, 1 << 64)) - 1)
        while a + size < 0xf0000000:
            while i < len(self.mapped) and self.mapped[i][1] <= a:
                i += 1
            if i >= len(self.mapped) or self.mapped[i][0] >= a + size:
                return a
            e = self.mapped[i][1]
            a = base + -(-(e - base) // step) * step      # first step at or past this region
        raise MemoryError('out of guest address space')

    def read(self, a, n): return bytes(self.uc.mem_read(a, n))
    def write(self, a, b):
        w = WATCH_ADDR
        if w is not None and a <= w + 7 and w < a + len(b):
            print(f'[watch] host write {a:#x}+{len(b):#x} lr={self.uc.reg_read(UC_ARM_REG_LR):#x} pc={self.uc.reg_read(UC_ARM_REG_PC):#x}')
            if hasattr(self, "syms"): self.backtrace(10)
        self.uc.mem_write(a, bytes(b))
    def r32(self, a): return struct.unpack('<I', self.read(a, 4))[0]
    def w32(self, a, v): self.write(a, struct.pack('<I', v & 0xffffffff))
    # Reads a NUL-terminated UTF-8 string from guest memory.
    def cstr(self, a, limit=4096):
        out = bytearray()
        while len(out) < limit:
            at = a + len(out)
            chunk = self.read(at, min(64, 0x1000 - (at & 0xfff)))   # never past the page: the next may be unmapped
            i = chunk.find(b'\0')
            if i >= 0:
                out += chunk[:i]; break
            out += chunk
        return out.decode('utf-8', 'replace')

    # -------------------------------------------------------------- paths
    def host_path_raw(self, guest):
        """The host path of a guest path without following its symlinks (for lstat and readlink)."""
        if guest.startswith('/private/var/mobile/Applications/'):
            guest = guest[len('/private'):]
        if guest.startswith(self.app_guest) or guest.startswith(CONTAINER) or guest in DEVICES:
            return self.host_path(guest)
        return self.rootfs + guest

    # The host path of a guest path: the app bundle, the app's data container, a few devices
    # (/dev/random...) and otherwise the firmware's root file system, with its symbolic links
    # followed (results cached).
    def host_path(self, guest):
        if guest.startswith('/private/var/mobile/Applications/'):
            guest = guest[len('/private'):]      # /var is a link to /private/var on the device
        if guest.startswith(self.app_guest):
            return self.app_dir + guest[len(self.app_guest):]
        if guest.startswith(CONTAINER):
            return self.container + guest[len(CONTAINER):]
        if guest in DEVICES:
            return DEVICES[guest]()
        # The root file system's links never change, so a resolved path is kept: games stat
        # and open the same few system paths many times a second.
        cache = self.__dict__.setdefault('_root_paths', {})
        host = cache.get(guest)
        if host is None:
            host = self._resolve_root(guest)
            if len(cache) < 50000:
                cache[guest] = host
        return host

    # Resolves a path inside the firmware's root file system, following its absolute symbolic links
    # within the root rather than on the host.
    def _resolve_root(self, guest):
        p = guest
        for _ in range(16):   # resolve absolute symlinks inside the root ourselves
            host = self.rootfs + p
            parts = p.strip('/').split('/')
            changed = False
            for i in range(len(parts)):
                hp = self.rootfs + '/' + '/'.join(parts[:i + 1])
                if os.path.islink(hp):
                    target = os.readlink(hp)
                    if target.startswith('/'):
                        p = target + ('/' + '/'.join(parts[i + 1:]) if i + 1 < len(parts) else '')
                    else:
                        base = '/' + '/'.join(parts[:i])
                        p = os.path.normpath(os.path.join(base, target) + ('/' + '/'.join(parts[i + 1:]) if i + 1 < len(parts) else ''))
                    changed = True
                    break
            if not changed:
                return host
        return self.rootfs + p

    # -------------------------------------------------------------- loading
    def load_segments(self, macho, slide=0):
        for name, va, vs, fo, fs, initp in macho.segments:
            if vs == 0 or name == '__PAGEZERO':
                continue
            self.map(va + slide, vs)
            if fs:
                self.write(va + slide, macho.data[fo:fo + fs])

    # The displays, as iOS 10's render server describes them to QuartzCore (services/carender.py).
    def display_plist(self):
        return [{'kCADisplayName': 'LCD', 'kCADisplayDeviceName': 'primary', 'kCADisplayId': 1}]

    # Loads the app as the iOS kernel would: maps its executable and dyld, maps the dyld shared
    # cache (Apple's frameworks), installs the Python stand-ins for the frameworks that need a
    # missing service (GL, UIKit drawing, movies, audio, keychain...), and lays out the first
    # thread's stack with argv, the environment and the apple strings, ready for dyld's entry
    # point.
    def setup(self, argv, env):
        exe_host = os.path.join(self.app_dir, argv[0].split('/')[-1])
        exe = MachO(open(exe_host, 'rb').read())
        self.load_segments(exe)
        if self.ios >= 10:
            import oldcode
            oldcode.fix_direct_dealloc(self, exe)
        dyld = MachO(open(self.host_path(exe.dylinker), 'rb').read())
        # iOS 6's dyld asks for 0x2fe00000; later ones (iOS 9 and up) are linked at 0 and the kernel
        # slides them, so they don't sit on the app's own pages. They rebase themselves from where
        # they find their own header.
        dyld_text = next(va for n, va, vs, fo, fs, ip in dyld.segments if n == '__TEXT')
        # iOS 10's shared cache covers 0x1a000000-0x3cab0000, over where iOS 6 keeps dyld and the
        # main stack, so both go just below it there.
        self.dyld_slide = 0x19e00000 if dyld_text == 0 else 0
        self.load_segments(dyld, self.dyld_slide)
        exe_mh = next(va for n, va, vs, fo, fs, ip in exe.segments if n == '__TEXT')

        # The shared cache is mapped up front, as the kernel's shared region is; dyld asks for
        # it with shared_region_check_np and uses it in place.
        cache_path = self.host_path('/System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7s')
        # mapped copy-on-write rather than read: the iOS 10 cache is 705 MB, and only the pages
        # the slide fixups below touch get private copies (phones have little memory to spare)
        import mmap
        with open(cache_path, 'rb') as f:
            cache = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_COPY)
        # iOS 10's cache keeps its data pointers chained through slide info; fix them up first,
        # as the kernel does when it maps the cache (cacheslide.py).
        import cacheslide
        fixed = cacheslide.apply(cache)
        if fixed:
            print(f'[emu] shared cache: {fixed} pointers fixed up (slide info v2)')
        mo, mc = struct.unpack_from('<II', cache, 16)
        for i in range(mc):
            addr, size, fileoff, maxp, initp = struct.unpack_from('<QQQII', cache, mo + 32 * i)
            self.map(addr, size)
            for o in range(0, size, 1 << 24):          # in pieces: no second whole copy
                self.write(addr + o, cache[fileoff + o:fileoff + min(size, o + (1 << 24))])
            if i == 0:
                self.shared_cache_base = addr
        print(f'[emu] shared cache mapped at {self.shared_cache_base:#x}')
        from sym import Symbols
        self.syms = Symbols()
        self.syms.add_cache(cache)
        del cache
        system_defined = set(self.syms.defined)
        self.syms.add_macho(exe.data, image_name='app')
        self.syms.add_macho(dyld.data, self.dyld_slide, image_name='dyld')
        self.syms.finish()
        by_name = {}
        for image in ('libsystem_c.dylib', 'libsystem_pthread.dylib'):     # iOS 10: pthreads
            for n, a in self.syms.in_image(image):
                by_name.setdefault(n, a)
        from hle import Pthreads, Stubs
        self.hle = Pthreads(self)
        self.stubs = Stubs(self)
        if not os.environ.get('PP_NO_HLE'):
            self.hle.install(by_name)
        gl_syms = {}
        for n, a in self.syms.in_image('OpenGLES'):
            gl_syms.setdefault(n, a)
        from gles import GLES
        self.gles = GLES(self)
        self.gles.install(self.stubs, gl_syms)
        self.preset_screen()
        from displaylink import DisplayLinks
        self.objc_msgsend = self.syms['_objc_msgSend (libobjc.A.dylib)']
        self.displaylinks = DisplayLinks(self)
        if not os.environ.get('PP_NO_DISPLAYLINK'):
            self.displaylinks.install(self.stubs)
        from uicompose import Compositor
        self.ui = Compositor(self)
        if not os.environ.get('PP_NO_UI'):
            self.ui.install(self.stubs)
        from frontboard import FrontBoard
        self.frontboard = FrontBoard(self)
        if self.ios >= 9:
            self.frontboard.install(self.stubs)
        from hidtouch import HidTouches
        self.hidtouch = HidTouches(self)
        if self.ios >= 10:
            self.hidtouch.install(self.stubs)
        from accel import Accelerometer
        self.accel = Accelerometer(self)
        self.accel.install(self.stubs)
        from textinput import TextInput
        self.textinput = TextInput(self)
        self.textinput.install(self.stubs)
        from movie import Movies
        self.movies = Movies(self)
        if not os.environ.get('PP_NO_MOVIE'):
            self.movies.install(self.stubs)
        from ios7 import Ios7
        self.ios7 = Ios7(self)
        if not os.environ.get('PP_NO_IOS7'):
            self.ios7.install(self.stubs)
        from fixedanswers import FixedAnswers
        self.fixed_answers = FixedAnswers(self)
        if not os.environ.get('PP_NO_FIXED_ANSWERS'):
            self.fixed_answers.install(self.stubs)
        from imports import MissingImports
        self.missing_imports = MissingImports(self)
        self.missing_imports.install(exe, system_defined)
        from oldheap import OldHeap
        self.old_heap = OldHeap(self)
        self.old_heap.install(exe, self.stubs)
        from audio import AudioQueues
        self.audio = AudioQueues(self)
        self.audio.install(self.stubs)
        from openal import OpenAL
        self.openal = OpenAL(self)
        if not os.environ.get('PP_NO_OPENAL'):
            self.openal.install(self.stubs)
        from keychain import Keychain
        self.keychain = Keychain(self)
        if not os.environ.get('PP_NO_KEYCHAIN'):
            self.keychain.install(self.stubs)
        print(f'[emu] {len(self.syms.addrs)} symbols')

        # commpage (iOS 6 at 0xffff1000; iOS 9 and later at 0xffff4000, with the kernel's page
        # shift at +0x37 and the user page shift at +0x24)
        commpage = COMMPAGE_IOS10 if self.ios >= 9 else COMMPAGE
        self.commpage = commpage
        self.map(commpage, PAGE, UC_PROT_READ)
        cp = bytearray(PAGE)
        cp[0:16] = b'commpage 32-bit\0'
        struct.pack_into('<H', cp, 0x1e, 3)          # version
        # cpu capabilities: 64-byte cache lines, fast TLS, NEON; the CPU count lives in bits 16-23
        struct.pack_into('<I', cp, 0x20, 0x8 | 0x20 | 0x100 | (2 << 16))
        struct.pack_into('<H', cp, 0x26, 64)         # cache line size
        cp[0x34] = cp[0x35] = cp[0x36] = 2           # active, physical and logical CPUs
        struct.pack_into('<Q', cp, 0x38, 1 << 30)    # memory size (1 GB, as an iPhone 5)
        if self.ios >= 9:
            struct.pack_into('<H', cp, 0x1e, 13)     # version
            cp[0x24] = cp[0x25] = 12                 # user page shift (32- and 64-bit): 4 KB pages
            cp[0x37] = 12                            # kernel page shift
        self.write(commpage, cp)

        # stack: mach_header, argc, argv, 0, envp, 0, apple, 0, strings
        stack_top = self.stack_top
        self.map(stack_top - STACK_SIZE, STACK_SIZE, UC_PROT_READ | UC_PROT_WRITE)
        strings_area = stack_top - 0x4000
        cursor = strings_area
        def put(s):
            nonlocal cursor
            b = s.encode() + b'\0'
            self.write(cursor, b)
            a = cursor
            cursor += len(b)
            return a
        argv_p = [put(a) for a in argv]
        env_p = [put(e) for e in env]
        apple_p = [put(argv[0])]           # iOS 6: apple[0] is the executable's path
        words = [exe_mh, len(argv)] + argv_p + [0] + env_p + [0] + apple_p + [0]
        sp = (strings_area - 4 * len(words) - 64) & ~0xf
        for i, w in enumerate(words):
            self.w32(sp + 4 * i, w)

        self.uc.reg_write(UC_ARM_REG_SP, sp)
        # enable VFP/NEON
        self.uc.reg_write(UC_ARM_REG_C1_C0_2, self.uc.reg_read(UC_ARM_REG_C1_C0_2) | (0xf << 20))
        self.uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.entry = dyld.entry + self.dyld_slide
        self.uc.hook_add(UC_HOOK_INTR, self.kernel.on_interrupt)
        self.uc.hook_add(UC_HOOK_MEM_UNMAPPED, self.on_unmapped)
        from unicorn import UC_HOOK_MEM_READ
        self.commpage_reads = set()
        def on_cp(uc, access, address, size, value, data):
            off = address - commpage
            if off not in self.commpage_reads:
                self.commpage_reads.add(off)
                print(f'[commpage] read +{off:#x} ({size}) from {self.syms.name(uc.reg_read(UC_ARM_REG_PC))}')
        self.uc.hook_add(UC_HOOK_MEM_READ, on_cp, begin=commpage, end=commpage + PAGE - 1)
        if os.environ.get('WATCH'):
            from unicorn import UC_HOOK_MEM_WRITE
            wa = int(os.environ['WATCH'], 16)
            def on_w(uc, access, address, size, value, data):
                t = getattr(getattr(self, 'sched', None), 'cur', None)
                print(f'[watch] t{t.tid if t else 0} write {address:#x} size {size} value {value:#x} pc={self.syms.name(uc.reg_read(UC_ARM_REG_PC))} lr={self.syms.name(uc.reg_read(UC_ARM_REG_LR))}')
            self.uc.hook_add(UC_HOOK_MEM_WRITE, lambda uc, ac, ad, sz, v, d: on_w(uc, ac, ad, sz, v, d) if ad + sz > wa and ad < wa + 8 else None, begin=wa - 64, end=wa + 7)
        if os.environ.get('TRACK_CF'):
            sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
            import trackcf
            trackcf.install(self)
        for b in filter(None, os.environ.get('BREAK', '').split(',')):
            a = int(b, 16)
            self.uc.hook_add(UC_HOOK_CODE, self.on_break, begin=a, end=a)
        print(f'[emu] exe {exe_host} at {exe_mh:#x}, dyld entry {self.entry:#x}, sp {sp:#x}')

    def next_external(self):
        """The next thing due from outside the guest: a display link tick or a scripted touch."""
        ds = [d for d in (self.displaylinks.next_due(), self.ui.next_due(), self.kernel.touches.next_due(),
                            self.frontboard.next_due(), self.hidtouch.next_due(),
                            self.accel.next_due(), self.textinput.next_due()) if d is not None]
        return min(ds) if ds else None

    def launch_landscape(self):
        """Whether the app starts in landscape (as frontboard.launch_orientation picks it)."""
        info = getattr(self, 'info', {}) or {}
        o = str(info.get('UIInterfaceOrientation', ''))
        if o:
            return 'Landscape' in o
        supported = [str(v) for v in info.get('UISupportedInterfaceOrientations') or []]
        return bool(supported) and not any(v.endswith('Portrait') for v in supported)

    def preset_screen(self):
        """GraphicsServices caches the main screen's pixel size, scale and orientation, filling
        them from MobileGestalt capabilities on first use. Fill the cache with an iPhone 5's
        (640x1136 pixels at 2x, portrait, or 640x960 for an app run letterboxed) so UIScreen, and
        every game that sizes its view from it, sees the right screen. The addresses are the iOS 6.1.4 (10B350) GraphicsServices' own."""
        pixels, scale = 0x3A31D450, 0x3A31EE6C
        try:
            if self.syms.name(0x34c97c88).startswith('_GSMainScreenPixelSize'):
                s = self.screen_scale
                pw, ph = self.screen_points[0] * s, self.screen_points[1] * s
                self.write(pixels, struct.pack('<ii', pw, ph))
                self.write(scale, struct.pack('<fi', float(s), 0))
                print(f'[emu] main screen {pw}x{ph} at {s}x' + (' (an iPad app, run as on an iPad 2)' if self.ipad
                      else '' if self.tall else ' (letterboxed, as an older app)'))
        except Exception as e:
            print('[emu] could not preset the screen size:', e)
        # UIScreen takes its metrics from CADisplay, which has no display list without a
        # render server. Keep its _bounds (ivar at +8) and _scale (+24) at the iPhone 5's
        # whenever they are read; -[UIScreen bounds] and friends only read those ivars.
        names = self.syms
        rect_methods = {names.get(m + ' (UIKit)') for m in (
            '-[UIScreen bounds]', '-[UIScreen _boundsInPixels]', '-[UIScreen _realDisplayBounds]',
            '-[UIScreen applicationFrame]', '-[UIScreen _applicationFrameForInterfaceOrientation:]')}

        # From iOS 8, an app built with the iOS 8 SDK or later sees the screen in its interface
        # orientation: a landscape game's [UIScreen mainScreen].bounds is 568x320. Older apps
        # (and every app on iOS 6) still see it portrait and rotate for themselves.
        w, h = self.screen_points
        try:
            sdk = int(str(self.info.get('DTSDKName', '')).replace('iphoneos', '').split('.')[0] or 0)
        except ValueError:
            sdk = 0
        if self.ios >= 8 and sdk >= 8 and self.launch_landscape():
            w, h = h, w
            self.screen_rotated = True        # touches go in landscape points too (backboard.Touches)
            print(f'[emu] screen bounds {w}x{h}: a landscape app built for iOS {sdk}')

        # Where UIScreen keeps _bounds and _scale. iOS 6 has them together (+8 and +24); iOS 10
        # keeps _scale at +76, and +24 there is another ivar, so writing the scale at +24 left
        # every app on iOS 10 at scale 1 (Battlefield: Bad Company 2 then takes its non-Retina
        # path, whose text never loads) and overwrote that other ivar. The offsets are read from
        # UIKit's own getters, which load them from the ivar offset variables.
        bounds_off = self.ivar_offset('-[UIScreen bounds] (UIKit)', 8)
        scale_off = self.ivar_offset('-[UIScreen _scale] (UIKit)', 24)
        print(f'[emu] UIScreen _bounds at +{bounds_off}, _scale at +{scale_off}')

        def fix(uc, address, size, data):
            # methods returning a CGRect take the result pointer in r0 and self in r1
            obj = uc.reg_read(UC_ARM_REG_R1 if address in rect_methods else UC_ARM_REG_R0)
            if obj:
                self.write(obj + bounds_off, struct.pack('<ffff', 0.0, 0.0, float(w), float(h)))
                self.write(obj + scale_off, struct.pack('<f', float(self.screen_scale)))
        # CAEAGLLayer's renderbuffer is its bounds times its contentsScale, which stays 1 unless
        # the app raises it (an app made before Retina never does).
        def on_scale(uc, address, size, data):
            self.gles.layer_scale[uc.reg_read(UC_ARM_REG_R0)] = struct.unpack('<f', struct.pack('<I', uc.reg_read(UC_ARM_REG_R2)))[0]
        a = names.get('-[CALayer setContentsScale:] (QuartzCore)')
        if a is not None:
            self.uc.hook_add(UC_HOOK_CODE, on_scale, begin=a, end=a)
        for m in ('-[UIScreen bounds]', '-[UIScreen scale]', '-[UIScreen _scale]', '-[UIScreen _boundsInPixels]',
                  '-[UIScreen _realDisplayBounds]', '-[UIScreen applicationFrame]',
                  '-[UIScreen _applicationFrameForInterfaceOrientation:]', '-[UIScreen currentMode]'):
            a = names.get(m + ' (UIKit)')
            if a is not None:
                self.uc.hook_add(UC_HOOK_CODE, fix, begin=a, end=a)

        # iOS 10 works out the application frame from the display (an iPhone 5's 568 points),
        # not from _bounds, so a letterboxed app was given a 320x568 frame on a 320x480 screen
        # and drew for the wrong height. The frame it returns is cut to the screen's bounds.
        if self.ios >= 7 and not self.tall and not self.ipad:
            pending, hooked = {}, set()

            def clip(uc, address, size, data):
                out = pending.pop((address, uc.reg_read(UC_ARM_REG_SP)), None)
                if out is None:
                    return
                x, y, fw, fh = struct.unpack('<4f', self.read(out, 16))
                fw, fh = min(fw, float(w) - x), min(fh, float(h) - y)
                self.write(out + 8, struct.pack('<ff', fw, fh))

            def on_frame(uc, address, size, data):
                lr = uc.reg_read(UC_ARM_REG_LR)
                ret = lr & ~1
                pending[(ret, uc.reg_read(UC_ARM_REG_SP))] = uc.reg_read(UC_ARM_REG_R0)
                if ret not in hooked:
                    hooked.add(ret)
                    uc.hook_add(UC_HOOK_CODE, clip, begin=ret, end=ret)
            for m in ('-[UIScreen applicationFrame]', '-[UIScreen _applicationFrameForInterfaceOrientation:]'):
                a = names.get(m + ' (UIKit)')
                if a is not None:
                    self.uc.hook_add(UC_HOOK_CODE, on_frame, begin=a, end=a)

    def ivar_offset(self, method, default):
        """The ivar offset an Objective-C getter reads, from its first instructions: Thumb-2
        `movw rX, #lo; movt rX, #hi; add rX, pc; ldr rX, [rX]` loads the ivar offset variable.
        Returns default when the getter is missing or starts some other way."""
        a = self.syms.get(method)
        if a is None or a not in self.syms.thumb:
            return default
        try:
            h = struct.unpack('<6H', self.read(a & ~1, 12))
            def imm16(hw1, hw2):
                return ((hw1 & 0xf) << 12) | (((hw1 >> 10) & 1) << 11) | (((hw2 >> 12) & 7) << 8) | (hw2 & 0xff)
            # movw T3 (11110i100100imm4), movt T1 (11110i101100imm4), add rd, pc (0x4478 | rd)
            if (h[0] & 0xfbf0) != 0xf240 or (h[2] & 0xfbf0) != 0xf2c0 or (h[4] & 0xff78) != 0x4478:
                return default
            rd = (h[1] >> 8) & 0xf
            if (h[3] >> 8) & 0xf != rd or (h[4] & 7) | ((h[4] >> 4) & 8) != rd:
                return default
            var = ((a & ~1) + 8 + 4 + (imm16(h[0], h[1]) | (imm16(h[2], h[3]) << 16))) & 0xffffffff
            off = struct.unpack('<I', self.read(var, 4))[0]
            return off if 0 < off < 0x400 else default
        except Exception:
            return default

    def on_unmapped(self, uc, access, address, size, value, data):
        pc = uc.reg_read(UC_ARM_REG_PC)
        print(f'[emu] unmapped access type {access} at {address:#x} (size {size}) pc={self.syms.name(pc)} lr={self.syms.name(uc.reg_read(UC_ARM_REG_LR))}')
        self.backtrace()
        return False

    # Debug aid: a breakpoint set with BREAK=<symbol>; prints the registers, and with BREAK_BT,
    # BREAK_DUMP and friends a backtrace or memory dumps.
    def on_break(self, uc, address, size, data):
        r = [uc.reg_read(UC_ARM_REG_R0 + i) for i in range(13)]
        print(f'[break] {self.syms.name(address)} ' + ' '.join(f'r{i}={v:#x}' for i, v in enumerate(r[:8])) + f' lr={self.syms.name(uc.reg_read(UC_ARM_REG_LR))}')
        if os.environ.get('BREAK_TRACE'):
            self.trace_sys = True
        if os.environ.get('BREAK_BT'):
            self._btn = getattr(self, '_btn', 0) + 1
            if self._btn % int(os.environ['BREAK_BT']) == 0:
                self.backtrace(16)
        for d in filter(None, os.environ.get('BREAK_DUMP', '').split(',')):
            a, _, n = d.partition(':')
            a, n = int(a, 16), int(n or 4)
            print(f'        [{a:#x}]', [hex(self.r32(a + 4 * i)) for i in range(n)])
        if os.environ.get('BREAK_CFSTR'):
            for i in range(3):
                print(f'        r{i}: {self.cfstring(r[i])!r}')
        if os.environ.get('BREAK_OBJ'):
            self._bhits = getattr(self, '_bhits', 0) + 1
            if self._bhits > int(os.environ['BREAK_OBJ']):
                return
            try:
                isa = self.r32(r[0])
                print(f'        r0 isa {isa:#x} = {self.syms.name(isa)}; words', [hex(self.r32(r[0] + 4 * i)) for i in range(4)])
            except Exception as e:
                print('        r0?', e)
        if os.environ.get('BREAK_VA'):
            try:
                va = r[2]
                print('        va:', [hex(self.r32(va + 4 * i)) for i in range(4)], self.read(self.r32(va), 64).split(b'\0')[0])
            except Exception as e:
                print('        va?', e)
        for v in r[:4]:
            try:
                b = self.read(v, 96)
                if b[:1].isascii() and b[:1] >= b' ' and b'\0' in b:
                    print('        string:', b.split(b'\0')[0])
            except Exception:
                pass

    def cfstring(self, a):
        """Best-effort text of a constant CFString (isa, info, bytes, length)."""
        try:
            if a == 0:
                return None
            isa, info, p, n = struct.unpack('<4I', self.read(a, 16))
            if n < 4096 and p:
                return self.read(p, n).decode('utf-8', 'replace')
        except Exception:
            pass
        return f'<{a:#x}>'

    def stack_strings(self, span=0x400):
        """Printable strings near the stack pointer: crash messages are often built there."""
        import re
        sp = self.uc.reg_read(UC_ARM_REG_SP)
        try:
            blob = self.read(sp, span)
        except Exception:
            return
        for m in re.finditer(rb'[\x20-\x7e]{12,}', blob):
            print(f'[emu] stack +{m.start():#x}: {m.group().decode()}')

    # Prints the instruction at the current pc (disassembled when capstone is installed), for crash
    # reports.
    def describe_pc(self):
        pc = self.uc.reg_read(UC_ARM_REG_PC)
        thumb = bool(self.uc.reg_read(UC_ARM_REG_CPSR) & 0x20)
        try:
            from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
        except ImportError:                     # the Android build has no disassembler
            try:
                print(f'[emu] at {self.syms.name(pc)} ({"Thumb" if thumb else "ARM"}): {self.read(pc, 8).hex(" ")}')
            except Exception:
                pass
            return
        md = Cs(CS_ARCH_ARM, CS_MODE_THUMB if thumb else CS_MODE_ARM)
        try:
            code = self.read(pc, 16)
        except Exception:
            return
        print(f'[emu] at {self.syms.name(pc)} ({"thumb" if thumb else "arm"}): ' + code[:4].hex())
        for i in list(md.disasm(code, pc))[:3]:
            print(f'      {i.address:#x} {i.mnemonic} {i.op_str}')

    # Prints the guest's call stack by following the frame-pointer chain (r7 on iOS), with symbol
    # names.
    def backtrace(self, limit=24):
        fp = self.uc.reg_read(UC_ARM_REG_R7)
        frames = [self.uc.reg_read(UC_ARM_REG_PC), self.uc.reg_read(UC_ARM_REG_LR)]
        for _ in range(1000000):
            try:
                nfp, lr = self.r32(fp), self.r32(fp + 4)
            except Exception:
                break
            if not lr:
                break
            frames.append(lr)
            if nfp <= fp:
                break
            fp = nfp
        print(f'[emu] backtrace ({len(frames)} frames):')
        if len(frames) > 1000:      # compress runs of one return address
            runs = []
            for a in frames:
                if runs and runs[-1][0] == a:
                    runs[-1][1] += 1
                else:
                    runs.append([a, 1])
            if len(runs) < 200:
                for a, n in runs:
                    print('   ', f'{a:#x}', self.syms.name(a), f'x{n}' if n > 1 else '')
                return
        tail = int(os.environ.get('BT_TAIL', 16))
        shown = frames if len(frames) <= limit + tail else frames[:limit] + [None] + frames[-tail:]
        for a in shown:
            print('   ', '...' if a is None else f'{a:#010x} {self.syms.name(a)}')

    # Runs the app: the scheduler (sched.py) switches between guest threads, each running for a
    # slice of instructions on the CPU, until the app exits, crashes or max_insns is reached.
    # Prints a heartbeat (guest time, calls, frames) every few seconds.
    def run(self, max_insns=0, slice_insns=int(os.environ.get("PP_SLICE", 0))):
        from sched import Scheduler, Thread
        self.sched = Scheduler(self)
        self.uc.reg_write(UC_ARM_REG_PC, self.entry & ~1)
        main = Thread(self.uc.context_save(), 'main', self.kernel.thread_port)
        self.sched.add(main)
        t0 = time.time()
        last_beat = t0
        executed = 0
        import collections
        guest_samples = collections.Counter() if os.environ.get('PP_GUEST_SAMPLE') else None
        self.quit = False
        set_tid = getattr(self.uc, 'set_tid', lambda tid: None)
        executed_fn = getattr(self.uc, 'executed', None)
        INSN_RATE = float(os.environ.get('PP_INSN_RATE', 1e9))     # 0 turns the charge off
        if not INSN_RATE or not executed_fn or executed_fn() is None:
            executed_fn = None
        last_insns = [executed_fn() if executed_fn else 0]

        def charge():
            # also on every time query: a thread that never waits (a frame loop whose limiter
            # did not wait) must still see time pass while it runs
            if executed_fn is not None:
                n = executed_fn()
                CLOCK.tick((n - last_insns[0]) / INSN_RATE)
                last_insns[0] = n
        CLOCK.charge = charge
        WATCHDOG = float(os.environ.get('PP_WATCHDOG', 20))
        TIMESLICE = float(os.environ.get('PP_TIMESLICE', 0.05))     # seconds; 0 = run until a system call
        while self.kernel.exited is None and not self.quit:
            self.displaylinks.deliver()
            self.ui.deliver()
            self.frontboard.deliver()
            self.hidtouch.deliver()
            self.accel.deliver()
            self.textinput.deliver()
            self.kernel.touches.deliver(CLOCK.now())
            t, state = self.sched.pick()
            if t is None and state == 'external':
                continue
            if t is None:
                print('[emu] every thread is blocked for ever:')
                for th in self.sched.threads:
                    print('     ', th)
                    if th.why.startswith('mach_msg receive on '):
                        try:
                            pp = self.kernel.pr.get(int(th.why.rsplit(' ', 1)[1], 16))
                            if pp is not None and pp.kind == 'set':
                                print('        set members:', ', '.join(
                                    f'{m:#x}({len(getattr(self.kernel.pr.get(m), "queue", []))})' for m in sorted(pp.members)))
                        except (ValueError, AttributeError):
                            pass
                    if th.ctx is not None and not th.dead:
                        self.uc.context_restore(th.ctx)
                        self.backtrace(12)
                break
            self.sched.cur = t
            set_tid(t.tid)
            self.sched.wake_state(t, state)
            if t.ready is not None or t.dead:      # its completion blocked it again
                t.ctx = self.uc.context_save()
                continue
            pc = self.uc.reg_read(UC_ARM_REG_PC)
            thumb = (self.uc.reg_read(UC_ARM_REG_CPSR) >> 5) & 1
            try:
                started = time.time()
                # A thread that runs without a system call is preempted after a time slice, as
                # iOS does, so a thread that polls a flag another thread sets (Unreal's loader
                # waiting for its file reads) cannot hold up the others for the whole watchdog
                # time (Infinity Blade II loaded for minutes, 20 s at a time).
                slice_s = TIMESLICE if TIMESLICE > 0 else WATCHDOG
                self.uc.emu_start(pc | thumb, 0xffffffff, count=slice_insns,
                                  timeout=0 if slice_insns else int(slice_s * 1e6))
                ran = time.time() - started
                still = not slice_insns and t.ready is None and not t.dead and self.kernel.exited is None
                if still and ran >= slice_s * 0.95:
                    t.cpu_run = getattr(t, 'cpu_run', 0.0) + ran
                else:
                    t.cpu_run = 0.0
                if still and t.cpu_run >= WATCHDOG * 0.95:
                    t.cpu_run = 0.0
                    # Usually a long computation (Bioshock loading a level), not a hang: say where
                    # it is, give the other threads a turn and carry on. PP_WATCHDOG_STOP=1 stops.
                    self.long_runs = getattr(self, 'long_runs', 0) + 1
                    if self.long_runs <= 3 or os.environ.get('PP_WATCHDOG_STOP'):
                        print(f'[emu] thread {t.tid} ({t.name}) ran {WATCHDOG:.0f}s without a system call that waits'
                              + (':' if os.environ.get('PP_WATCHDOG_STOP') else '; carrying on. It was at:'))
                        self.describe_pc()
                        self.backtrace(12)
                    if os.environ.get('PP_WATCHDOG_STOP'):
                        for th in self.sched.threads:
                            print('     ', th)
                        break
            except UcError as e:
                regs = {n: self.uc.reg_read(r) for n, r in [('pc', UC_ARM_REG_PC), ('lr', UC_ARM_REG_LR), ('sp', UC_ARM_REG_SP),
                        ('r0', UC_ARM_REG_R0), ('r1', UC_ARM_REG_R1), ('r2', UC_ARM_REG_R2), ('r3', UC_ARM_REG_R3), ('r12', UC_ARM_REG_R12)]}
                print(f'[emu] thread {t.tid} ({t.name}) stopped:', e, ' '.join(f'{k}={v:#x}' for k, v in regs.items()))
                self.describe_pc()
                self.stack_strings()
                self.backtrace()
                break
            t.ctx = self.uc.context_save()
            t.pc = self.uc.reg_read(UC_ARM_REG_PC)
            if guest_samples is not None:
                guest_samples[(t.tid, t.pc)] += 1
            if time.time() - last_beat > float(os.environ.get('PP_HEARTBEAT', 15)):
                last_beat = time.time()
                pass
                g = getattr(self, 'gles', None)
                if guest_samples:
                    # PP_GUEST_SAMPLE: where guest time went (the pc at the end of each slice)
                    by = collections.Counter()
                    for (tid, pc), c in guest_samples.items():
                        by[(tid, self.syms.name(pc).split('+')[0])] += c
                    n = sum(by.values())
                    print(f'[emu] guest time by thread and function ({n} slices):')
                    for (tid, fn), c in by.most_common(15):
                        print(f'    {c * 100 / n:5.1f}%  thread {tid}  {fn}')
                    guest_samples.clear()
                for a in filter(None, os.environ.get('PP_PEEK', '').split(',')):
                    try:
                        v = self.r32(int(a, 16))
                        print(f'[emu] peek {a}: {v:#x} ({struct.unpack("<f", struct.pack("<I", v))[0]:g})')
                    except Exception as e:
                        print(f'[emu] peek {a}: {e}')
                if self.kernel.call_counts:
                    print('[emu] calls since the last heartbeat: ' + ', '.join(
                        f'{n} {c}' for n, c in self.kernel.call_counts.most_common(25)))
                    self.kernel.call_counts.clear()
                print(f'[emu] heartbeat: guest time {CLOCK.now():.2f}s, {self.kernel.calls} calls'
                      + (f', {g.frame} frames presented, {g.draws} draws since the last' if g is not None else ''))
                # A game that has gone quiet (its clock runs on, but it makes few calls) is
                # usually waiting for something that never comes: show where each thread waits,
                # a few times. Loading is not quiet: the clock barely moves while files are read.
                quiet = (self.kernel.calls - getattr(self, 'beat_calls', 0) < 20000
                         and CLOCK.now() - getattr(self, 'beat_time', 0.0) > 5)
                self.beat_calls, self.beat_time = self.kernel.calls, CLOCK.now()
                bt = int(os.environ.get('PP_BT_THREADS', 0))
                if not bt and quiet and getattr(self, 'quiet_dumps', 0) < 3:
                    self.quiet_dumps = getattr(self, 'quiet_dumps', 0) + 1
                    bt = 10
                    print('[emu] the game has gone quiet; where each thread waits:')
                for th in self.sched.threads:
                    if not th.dead:
                        print(f'      {th} at {self.syms.name(getattr(th, "pc", 0))}')
                        if bt and th.ctx is not None and th is not t:
                            self.uc.context_restore(th.ctx)
                            self.backtrace(bt)
                if bt:
                    self.uc.context_restore(t.ctx)
            pass
            # guest time: a little for every slice, and the instructions it ran at the rate of
            # the phone the game was made for. A frame that cost no guest time would read as
            # no time passing at all: Splinter Cell's frame limiter waits only when the frame
            # took a millisecond or more, so it ran three times too fast.
            charge()
            CLOCK.tick(0.0005)
            CLOCK.keep_pace()
            executed += slice_insns
            if max_insns and executed >= max_insns:
                print('[emu] instruction limit reached')
                for th in self.sched.threads:
                    print('     ', th)
                    if th.why.startswith('mach_msg receive on '):
                        try:
                            pp = self.kernel.pr.get(int(th.why.rsplit(' ', 1)[1], 16))
                            if pp is not None and pp.kind == 'set':
                                print('        set members:', ', '.join(
                                    f'{m:#x}({len(getattr(self.kernel.pr.get(m), "queue", []))})' for m in sorted(pp.members)))
                        except (ValueError, AttributeError):
                            pass
                    if th.ctx is not None and not th.dead:
                        self.uc.context_restore(th.ctx)
                        self.backtrace(12)
                break
        print(f'[emu] ran {time.time() - t0:.1f}s, exit={self.kernel.exited}, threads={len(self.sched.threads)} live')


def start(rootfs, app):
    """Load an app bundle over a root filesystem and set up its main thread; run() runs it."""
    emu = Emulator(rootfs, app)
    import plistlib
    try:
        exe_name = plistlib.load(open(os.path.join(app, 'Info.plist'), 'rb'))['CFBundleExecutable']
    except Exception:
        exe_name = os.path.basename(app.rstrip('/')).rsplit('.', 1)[0]
    emu.setup([emu.app_guest + '/' + exe_name], ['HOME=' + CONTAINER, 'CFFIXED_USER_HOME=' + CONTAINER, 'TMPDIR=' + CONTAINER + '/tmp/', 'IPHONE_SHARED_RESOURCES_DIRECTORY=/var/mobile', 'USER=mobile', 'LOGNAME=mobile', 'SHELL=/bin/sh', 'DYLD_PRINT_LIBRARIES=1' if os.environ.get('DYLD_LIBS') else 'X=1'])
    return emu


if __name__ == '__main__':
    emu = start(sys.argv[1], sys.argv[2])
    if os.environ.get('PP_SAMPLE'):
        import sampler
        sampler.start(float(os.environ['PP_SAMPLE']))
    emu.run(int(sys.argv[3]) if len(sys.argv) > 3 else 0)
