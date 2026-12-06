"""AudioToolbox's audio queues (AudioQueueNewOutput and friends).

On a device they are a client of mediaserverd's AudioQueueServer, which is not here, so
AudioQueueNewOutput fails and games that do not check (SvR 2010's mixer goes straight on to
AudioQueueAllocateBuffer and reads the buffer it did not get) crash. These stand-ins keep the
queue's bookkeeping in guest memory exactly as the API describes, so the game's audio code runs.
Nothing is played yet, and enqueued buffers are not handed back through the output callback."""
import struct

from unicorn.arm_const import *

BUFFER_HEADER = 28     # AudioQueueBuffer: capacity, data, byte size, user data, pd capacity, pds, pd count

SYSTEM_SOUND_FUNCS = ['AudioServicesCreateSystemSoundID', 'AudioServicesDisposeSystemSoundID',
                      'AudioServicesPlaySystemSound', 'AudioServicesPlayAlertSound',
                      'AudioServicesAddSystemSoundCompletion', 'AudioServicesRemoveSystemSoundCompletion']

SESSION_FUNCS = ['AudioSessionInitialize', 'AudioSessionSetActive', 'AudioSessionSetActiveWithFlags',
                 'AudioSessionSetProperty', 'AudioSessionGetProperty', 'AudioSessionGetPropertySize',
                 'AudioSessionAddPropertyListener', 'AudioSessionRemovePropertyListener',
                 'AudioSessionRemovePropertyListenerWithUserData']

FUNCS = ['AudioQueueNewOutput', 'AudioQueueAllocateBuffer', 'AudioQueueAllocateBufferWithPacketDescriptions',
         'AudioQueueFreeBuffer', 'AudioQueueEnqueueBuffer', 'AudioQueueEnqueueBufferWithParameters',
         'AudioQueueStart', 'AudioQueuePrime', 'AudioQueueStop', 'AudioQueuePause', 'AudioQueueFlush',
         'AudioQueueReset', 'AudioQueueDispose', 'AudioQueueSetParameter', 'AudioQueueGetParameter',
         'AudioQueueSetProperty', 'AudioQueueGetProperty', 'AudioQueueGetPropertySize',
         'AudioQueueAddPropertyListener', 'AudioQueueRemovePropertyListener', 'AudioQueueGetCurrentTime',
         'AudioQueueCreateTimeline', 'AudioQueueDisposeTimeline', 'AudioQueueDeviceGetCurrentTime']


class Queue:
    def __init__(self, fmt, callback, user):
        self.fmt = fmt              # (rate, format id, flags, bytes/packet, frames/packet, bytes/frame, channels, bits, reserved)
        self.callback, self.user = callback, user
        self.running = False
        self.enqueued = []
        self.volume = 1.0


class AudioQueues:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.queues = {}
        self.next_id = 0x51000001
        self.arena = self.arena_end = 0

    # Replaces each AudioQueue function in FUNCS, and the system sound functions, with the Python
    # ones below.
    def install(self, stubs):
        names = dict(zip(self.emu.syms.names, self.emu.syms.addrs))
        made = 0
        for f in FUNCS:
            a = names.get('_' + f + ' (AudioToolbox)')
            if a is not None:
                stubs.replace(a, getattr(self, f), a in self.emu.syms.thumb)
                made += 1
        if made:
            print(f'[audio] {made} AudioQueue functions replaced (no sound output yet)')
        # System sounds go through mediaserverd, which is not here: creating one sleeps and
        # retries the connection for seconds (Bioshock creates a dozen before its menu shows).
        # They are accepted and stay silent.
        self.next_sound = 0x1000
        sys_made = 0
        for f in SYSTEM_SOUND_FUNCS:
            a = names.get('_' + f + ' (AudioToolbox)')
            if a is not None:
                stubs.replace(a, getattr(self, f), a in self.emu.syms.thumb)
                sys_made += 1
        if sys_made:
            print(f'[audio] {sys_made} system sound functions replaced (silent)')
        # iOS 10's AudioSession is a client of mediaserverd over XPC, which is not here: every
        # call fails and some throw a CAException out of a run loop callout. The session is
        # answered here instead (iOS 6's fails quietly and is left alone).
        if getattr(self.emu, 'ios', 6) >= 10:
            self.session_props = {}
            sess = 0
            for f in SESSION_FUNCS:
                a = names.get('_' + f + ' (AudioToolbox)')
                if a is not None:
                    stubs.replace(a, getattr(self, f), a in self.emu.syms.thumb)
                    sess += 1
            if sess:
                print(f'[audio] {sess} AudioSession functions replaced')
            self.skip_codec_hardware_probe(names, stubs)

    # AudioCodecs' one-time hardware probe (run under pthread_once the first time AudioToolbox
    # registers codecs, i.e. from alcOpenDevice or the first audio unit) walks IOKit's audio
    # devices and throws a CAException when it finds none, which nothing catches. Here there is
    # no IOKit, so the probe is skipped and leaves the empty device list it would have made.
    # The probe is a private function: found from RegisterExternalAudioCodecs (iOS 10.3.4) and
    # checked by its first bytes.
    def skip_codec_hardware_probe(self, names, stubs):
        reg = names.get('_RegisterExternalAudioCodecs (AudioCodecs)')
        if reg is None:
            return
        probe = (reg & ~1) + 0x1f9d4
        try:
            head = self.emu.read(probe, 12)
        except Exception:
            return
        if head[:8] != bytes.fromhex('f0b503af2de9000d'):
            print(f'[audio] AudioCodecs hardware probe not found at {probe:#x}; left alone')
            return
        # the global the probe fills: movw/movt/add pc at probe+0x1c
        lo = self.movw_imm(probe + 0x1c)
        hi = self.movw_imm(probe + 0x20)
        glob = ((hi << 16) | lo) + probe + 0x24 + 4 & 0xffffffff
        self.codec_list_global = glob
        stubs.replace(probe, self.codec_hardware_probe, True)
        print(f'[audio] AudioCodecs hardware probe at {probe:#x} skipped (device list {glob:#x})')

    def movw_imm(self, a):
        hw1, hw2 = struct.unpack('<HH', self.emu.read(a, 4))
        return ((hw1 & 0xf) << 12) | (((hw1 >> 10) & 1) << 11) | (((hw2 >> 12) & 7) << 8) | (hw2 & 0xff)

    def codec_hardware_probe(self):
        if not self.emu.r32(self.codec_list_global):
            v = self.alloc(16)
            self.emu.write(v, bytes(16))
            self.emu.w32(self.codec_list_global, v)
        self.ret(0)

    # ------------------------------------------------------------------ audio session
    def AudioSessionInitialize(self): self.ret(0)
    def AudioSessionSetActive(self): self.ret(0)
    def AudioSessionSetActiveWithFlags(self): self.ret(0)
    def AudioSessionAddPropertyListener(self): self.ret(0)
    def AudioSessionRemovePropertyListener(self): self.ret(0)
    def AudioSessionRemovePropertyListenerWithUserData(self): self.ret(0)

    def AudioSessionSetProperty(self):
        pid, size, data = self.arg(0), self.arg(1), self.arg(2)
        if data and 0 < size <= 64:
            self.session_props[pid] = self.emu.read(data, size)
        self.ret(0)

    def session_value(self, pid):
        if pid in self.session_props:
            return self.session_props[pid]
        tag = pid.to_bytes(4, 'big')
        if tag in (b'hwsr', b'cshw'):                    # hardware sample rate (Float64)
            return struct.pack('<d', 44100.0)
        if tag == b'chan' or tag == b'choc':             # output channels
            return struct.pack('<I', 2)
        if tag == b'cbuf' or tag == b'iobd':             # buffer duration (Float32)
            return struct.pack('<f', 0.023)
        if tag == b'ovol':                               # output volume (Float32)
            return struct.pack('<f', 1.0)
        if tag == b'cact':                               # category: solo ambient
            return b'solo'[::-1]
        return struct.pack('<I', 0)                      # othr, inav, ... : no / zero

    def AudioSessionGetProperty(self):
        pid, size_p, data = self.arg(0), self.arg(1), self.arg(2)
        v = self.session_value(pid)
        if size_p:
            n = min(self.emu.r32(size_p), len(v)) if self.emu.r32(size_p) else len(v)
            if data:
                self.emu.write(data, v[:n])
            self.emu.w32(size_p, n)
        self.ret(0)

    def AudioSessionGetPropertySize(self):
        pid, out = self.arg(0), self.arg(1)
        if out:
            self.emu.w32(out, len(self.session_value(pid)))
        self.ret(0)

    def AudioServicesCreateSystemSoundID(self):
        _url, out = self.arg(0), self.arg(1)
        self.next_sound += 1
        if out:
            self.emu.w32(out, self.next_sound)
        self.ret(0)

    def AudioServicesDisposeSystemSoundID(self):
        self.ret(0)

    def AudioServicesPlaySystemSound(self):
        self.ret(0)

    def AudioServicesPlayAlertSound(self):
        self.ret(0)

    def AudioServicesAddSystemSoundCompletion(self):
        self.ret(0)

    def AudioServicesRemoveSystemSoundCompletion(self):
        self.ret(0)

    # ------------------------------------------------------------------ plumbing
    def arg(self, n):
        if n < 4:
            return self.uc.reg_read(UC_ARM_REG_R0 + n)
        return self.emu.r32(self.uc.reg_read(UC_ARM_REG_SP) + 4 * (n - 4))

    def ret(self, v=0):
        self.uc.reg_write(UC_ARM_REG_R0, v & 0xffffffff)

    # Guest memory for audio queue buffers (never freed: games allocate their few buffers once).
    def alloc(self, size):
        size = (size + 15) & ~15
        if self.arena + size > self.arena_end:
            n = max(0x40000, (size + 0xfff) & ~0xfff)
            self.arena = self.emu.find_free(n)
            self.emu.map(self.arena, n)
            self.arena_end = self.arena + n
        a = self.arena
        self.arena += size
        return a

    # ------------------------------------------------------------------ queues
    def AudioQueueNewOutput(self):
        fmt_p, callback, user, out = self.arg(0), self.arg(1), self.arg(2), self.arg(6)
        fmt = struct.unpack('<d8I', self.emu.read(fmt_p, 40)) if fmt_p else None
        q = self.next_id
        self.next_id += 1
        self.queues[q] = Queue(fmt, callback, user)
        if out:
            self.emu.w32(out, q)
        if fmt:
            print(f'[audio] output queue {q:#x}: {fmt[0]:.0f} Hz, {fmt[6]} channel(s), {fmt[7]} bits, format {fmt[1]:#x}')
        self.ret(0)

    # Makes an AudioQueueBuffer in guest memory: the header the API describes, then the data and
    # any packet descriptions.
    def new_buffer(self, size, packets, out):
        a = self.alloc(BUFFER_HEADER + size + 16 * packets)
        data = a + BUFFER_HEADER
        pds = data + size if packets else 0
        self.emu.write(a, struct.pack('<7I', size, data, 0, 0, packets, pds, 0))
        if out:
            self.emu.w32(out, a)
        self.ret(0)

    def AudioQueueAllocateBuffer(self):
        self.new_buffer(self.arg(1), 0, self.arg(2))

    def AudioQueueAllocateBufferWithPacketDescriptions(self):
        self.new_buffer(self.arg(1), self.arg(2), self.arg(3))

    def AudioQueueFreeBuffer(self): self.ret(0)

    def AudioQueueEnqueueBuffer(self):
        q = self.queues.get(self.arg(0))
        if q is not None:
            q.enqueued.append(self.arg(1))
            del q.enqueued[:-64]
        self.ret(0)

    AudioQueueEnqueueBufferWithParameters = AudioQueueEnqueueBuffer

    def AudioQueueStart(self):
        q = self.queues.get(self.arg(0))
        if q is not None:
            q.running = True
        self.ret(0)

    def AudioQueuePrime(self):
        if self.arg(2):
            self.emu.w32(self.arg(2), 0)
        self.ret(0)

    def AudioQueueStop(self):
        q = self.queues.get(self.arg(0))
        if q is not None:
            q.running = False
            q.enqueued.clear()
        self.ret(0)

    def AudioQueuePause(self):
        q = self.queues.get(self.arg(0))
        if q is not None:
            q.running = False
        self.ret(0)

    def AudioQueueFlush(self): self.ret(0)

    def AudioQueueReset(self):
        q = self.queues.get(self.arg(0))
        if q is not None:
            q.enqueued.clear()
        self.ret(0)

    def AudioQueueDispose(self):
        self.queues.pop(self.arg(0), None)
        self.ret(0)

    def AudioQueueSetParameter(self):
        q = self.queues.get(self.arg(0))
        if q is not None and self.arg(1) == 1:        # kAudioQueueParam_Volume
            q.volume = struct.unpack('<f', struct.pack('<I', self.arg(2)))[0]
        self.ret(0)

    def AudioQueueGetParameter(self):
        q = self.queues.get(self.arg(0))
        if self.arg(2):
            v = q.volume if q is not None and self.arg(1) == 1 else 1.0
            self.emu.write(self.arg(2), struct.pack('<f', v))
        self.ret(0)

    def AudioQueueSetProperty(self): self.ret(0)

    # AudioQueueGetProperty: whether the queue is running; other properties read as zero.
    def AudioQueueGetProperty(self):
        q = self.queues.get(self.arg(0))
        prop, data, size_p = self.arg(1), self.arg(2), self.arg(3)
        if prop == 0x6171726e and data:              # 'aqrn': kAudioQueueProperty_IsRunning
            self.emu.w32(data, int(bool(q and q.running)))
            if size_p:
                self.emu.w32(size_p, 4)
            self.ret(0)
        elif prop == 0x61716674 and data and q and q.fmt:   # 'aqft': the stream format
            self.emu.write(data, struct.pack('<d8I', *q.fmt))
            if size_p:
                self.emu.w32(size_p, 40)
            self.ret(0)
        else:
            self.ret(0x70726f70)                     # 'prop': kAudioQueueErr_InvalidProperty-ish

    def AudioQueueGetPropertySize(self):
        if self.arg(2):
            self.emu.w32(self.arg(2), 40 if self.arg(1) == 0x61716674 else 4)
        self.ret(0)

    def AudioQueueAddPropertyListener(self): self.ret(0)
    def AudioQueueRemovePropertyListener(self): self.ret(0)

    # AudioQueueGetCurrentTime: a zero time stamp (nothing plays yet).
    def AudioQueueGetCurrentTime(self):
        stamp = self.arg(2)
        if stamp:
            # AudioTimeStamp: sample time (double), host time (u64), rate scalar, word clock, SMPTE, flags
            self.emu.write(stamp, bytes(64))
        if self.arg(3):
            self.emu.w32(self.arg(3), 0)
        self.ret(0)

    def AudioQueueCreateTimeline(self):
        if self.arg(1):
            self.emu.w32(self.arg(1), 0x52000001)
        self.ret(0)

    def AudioQueueDisposeTimeline(self): self.ret(0)

    def AudioQueueDeviceGetCurrentTime(self):
        if self.arg(1):
            self.emu.write(self.arg(1), bytes(64))
        self.ret(0)
