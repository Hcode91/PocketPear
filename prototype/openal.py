"""OpenAL (the OpenAL framework), answered here.

On a device OpenAL plays through a RemoteIO audio unit, a client of mediaserverd, which is not
here: on iOS 10 alcOpenDevice returns NULL, and games that do not check (1 vs 100's CSfxPlayer
leaves its tables unallocated and reads them on the first StopAll) crash. These stand-ins keep
OpenAL's state as the API describes: devices, contexts, buffers with their format and size,
sources with their properties and queues. Nothing is heard yet, but time passes as if it were:
a source plays for as long as its buffers last at its pitch, then stops, and streaming buffers
come back as processed one by one, so games that wait for a sound or refill a stream carry on.
"""
import struct

from unicorn.arm_const import *

from sched import CLOCK

AL_NO_ERROR, AL_INVALID_NAME, AL_INVALID_ENUM, AL_INVALID_VALUE, AL_INVALID_OPERATION = 0, 0xA001, 0xA002, 0xA003, 0xA004
INITIAL, PLAYING, PAUSED, STOPPED = 0x1011, 0x1012, 0x1013, 0x1014
STATIC, STREAMING, UNDETERMINED = 0x1028, 0x1029, 0x1030
AL_BUFFER, AL_LOOPING, AL_SOURCE_STATE, AL_BUFFERS_QUEUED, AL_BUFFERS_PROCESSED = 0x1009, 0x1007, 0x1010, 0x1015, 0x1016
AL_PITCH, AL_SEC_OFFSET, AL_SAMPLE_OFFSET, AL_BYTE_OFFSET, AL_SOURCE_TYPE = 0x1003, 0x1024, 0x1025, 0x1026, 0x1027
FREQUENCY, BITS, CHANNELS, SIZE = 0x2001, 0x2002, 0x2003, 0x2004
FORMATS = {0x1100: (1, 8), 0x1101: (1, 16), 0x1102: (2, 8), 0x1103: (2, 16)}   # mono/stereo 8/16

SOURCE_DEFAULTS = {0x1001: 360.0, 0x1002: 360.0, 0x1003: 1.0, 0x100A: 1.0, 0x100D: 0.0, 0x100E: 1.0,
                   0x1020: 1.0, 0x1021: 1.0, 0x1022: 0.0, 0x1023: 3.4028234663852886e38, 0x202: 0,
                   0x1004: (0.0, 0.0, 0.0), 0x1005: (0.0, 0.0, 0.0), 0x1006: (0.0, 0.0, 0.0)}
LISTENER_DEFAULTS = {0x100A: 1.0, 0x1004: (0.0, 0.0, 0.0), 0x1006: (0.0, 0.0, 0.0),
                     0x100F: (0.0, 0.0, -1.0, 0.0, 1.0, 0.0)}

ENUMS = {'AL_NONE': 0, 'AL_FALSE': 0, 'AL_TRUE': 1, 'AL_SOURCE_RELATIVE': 0x202, 'AL_CONE_INNER_ANGLE': 0x1001,
         'AL_CONE_OUTER_ANGLE': 0x1002, 'AL_PITCH': 0x1003, 'AL_POSITION': 0x1004, 'AL_DIRECTION': 0x1005,
         'AL_VELOCITY': 0x1006, 'AL_LOOPING': 0x1007, 'AL_BUFFER': 0x1009, 'AL_GAIN': 0x100A, 'AL_MIN_GAIN': 0x100D,
         'AL_MAX_GAIN': 0x100E, 'AL_ORIENTATION': 0x100F, 'AL_SOURCE_STATE': 0x1010, 'AL_INITIAL': INITIAL,
         'AL_PLAYING': PLAYING, 'AL_PAUSED': PAUSED, 'AL_STOPPED': STOPPED, 'AL_BUFFERS_QUEUED': AL_BUFFERS_QUEUED,
         'AL_BUFFERS_PROCESSED': AL_BUFFERS_PROCESSED, 'AL_REFERENCE_DISTANCE': 0x1020, 'AL_ROLLOFF_FACTOR': 0x1021,
         'AL_CONE_OUTER_GAIN': 0x1022, 'AL_MAX_DISTANCE': 0x1023, 'AL_SEC_OFFSET': AL_SEC_OFFSET,
         'AL_SAMPLE_OFFSET': AL_SAMPLE_OFFSET, 'AL_BYTE_OFFSET': AL_BYTE_OFFSET, 'AL_SOURCE_TYPE': AL_SOURCE_TYPE,
         'AL_STATIC': STATIC, 'AL_STREAMING': STREAMING, 'AL_UNDETERMINED': UNDETERMINED,
         'AL_FORMAT_MONO8': 0x1100, 'AL_FORMAT_MONO16': 0x1101, 'AL_FORMAT_STEREO8': 0x1102,
         'AL_FORMAT_STEREO16': 0x1103, 'AL_FREQUENCY': FREQUENCY, 'AL_BITS': BITS, 'AL_CHANNELS': CHANNELS,
         'AL_SIZE': SIZE, 'AL_NO_ERROR': 0, 'AL_INVALID_NAME': AL_INVALID_NAME, 'AL_INVALID_ENUM': AL_INVALID_ENUM,
         'AL_INVALID_VALUE': AL_INVALID_VALUE, 'AL_INVALID_OPERATION': AL_INVALID_OPERATION,
         'AL_OUT_OF_MEMORY': 0xA005, 'AL_VENDOR': 0xB001, 'AL_VERSION': 0xB002, 'AL_RENDERER': 0xB003,
         'AL_EXTENSIONS': 0xB004, 'AL_DOPPLER_FACTOR': 0xC000, 'AL_DOPPLER_VELOCITY': 0xC001,
         'AL_SPEED_OF_SOUND': 0xC003, 'AL_DISTANCE_MODEL': 0xD000, 'AL_INVERSE_DISTANCE': 0xD001,
         'AL_INVERSE_DISTANCE_CLAMPED': 0xD002, 'AL_LINEAR_DISTANCE': 0xD003, 'AL_LINEAR_DISTANCE_CLAMPED': 0xD004,
         'AL_EXPONENT_DISTANCE': 0xD005, 'AL_EXPONENT_DISTANCE_CLAMPED': 0xD006,
         'ALC_FALSE': 0, 'ALC_TRUE': 1, 'ALC_FREQUENCY': 0x1007, 'ALC_REFRESH': 0x1008, 'ALC_SYNC': 0x1009,
         'ALC_MONO_SOURCES': 0x1010, 'ALC_STEREO_SOURCES': 0x1011, 'ALC_NO_ERROR': 0, 'ALC_INVALID_DEVICE': 0xA001,
         'ALC_INVALID_CONTEXT': 0xA002, 'ALC_INVALID_ENUM': 0xA003, 'ALC_INVALID_VALUE': 0xA004,
         'ALC_OUT_OF_MEMORY': 0xA005, 'ALC_DEFAULT_DEVICE_SPECIFIER': 0x1004, 'ALC_DEVICE_SPECIFIER': 0x1005,
         'ALC_EXTENSIONS': 0x1006, 'ALC_MAJOR_VERSION': 0x1000, 'ALC_MINOR_VERSION': 0x1001,
         'ALC_ATTRIBUTES_SIZE': 0x1002, 'ALC_ALL_ATTRIBUTES': 0x1003}

# Extensions a game can ask alcGetProcAddress / alGetProcAddress for; they get stand-ins too.
EXTENSION_PROCS = ['alBufferDataStatic', 'alcMacOSXMixerOutputRate', 'alcMacOSXGetMixerOutputRate',
                   'alcMacOSXRenderChannelCount', 'alcMacOSXGetRenderChannelCount',
                   'alcMacOSXSpatialRenderingQuality', 'alcMacOSXGetSpatialRenderingQuality',
                   'alSourceRenderingQuality', 'alSourceGetRenderingQuality',
                   'alSourceAddNotification', 'alSourceRemoveNotification']
EXTENSIONS = {'AL_EXT_STATIC_BUFFER', 'ALC_EXT_MAC_OSX', 'AL_EXT_SOURCE_NOTIFICATIONS'}


def fbits(v): return struct.unpack('<I', struct.pack('<f', v))[0]
def ffrom(b): return struct.unpack('<f', struct.pack('<I', b & 0xffffffff))[0]


class Buffer:
    def __init__(self):
        self.format, self.freq, self.size = 0x1101, 44100, 0

    def seconds(self):
        ch, bits = FORMATS.get(self.format, (1, 16))
        return self.size / (ch * bits // 8 * self.freq) if self.freq else 0.0


class Source:
    def __init__(self):
        self.props = dict(SOURCE_DEFAULTS)
        self.state = INITIAL
        self.looping = False
        self.static = 0              # buffer set with AL_BUFFER, or 0
        self.queue = []              # buffer names, in play order
        self.played = 0.0            # seconds of the queue played before `since`
        self.since = None            # guest time playback last (re)started, while playing


class OpenAL:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.error = AL_NO_ERROR
        self.alc_error = 0
        self.buffers, self.sources = {}, {}
        self.next_name = 1
        self.devices, self.contexts = set(), {}
        self.current = 0
        self.strings = {}
        self.listener = dict(LISTENER_DEFAULTS)
        self.globals = {0xC000: 1.0, 0xC001: 1.0, 0xC003: 343.3, 0xD000: 0xD002}
        self.arena = self.arena_end = 0
        self.procs = {}

    def install(self, stubs):
        self.stubs = stubs
        names = self.emu.syms
        made = 0
        for f in dir(self):
            if not (f.startswith('al') and f[2:3].isupper() or f.startswith('alc') and f[3:4].isupper()):
                continue
            a = names.get('_' + f + ' (OpenAL)')
            if a is not None:
                stubs.replace(a, getattr(self, f), a in names.thumb)
                made += 1
        if made:
            print(f'[audio] {made} OpenAL functions replaced (silent)')

    # ------------------------------------------------------------------ helpers
    def arg(self, n):
        if n < 4:
            return self.uc.reg_read(UC_ARM_REG_R0 + n)
        return self.emu.r32(self.uc.reg_read(UC_ARM_REG_SP) + 4 * (n - 4))

    def ret(self, v=0):
        self.uc.reg_write(UC_ARM_REG_R0, v & 0xffffffff)

    def alloc(self, size):
        size = (size + 15) & ~15
        if self.arena + size > self.arena_end:
            n = max(0x4000, (size + 0xfff) & ~0xfff)
            self.arena = self.emu.find_free(n)
            self.emu.map(self.arena, n)
            self.arena_end = self.arena + n
        a = self.arena
        self.arena += size
        return a

    def cstring(self, s):
        """A NUL-terminated string in guest memory, made once."""
        if s not in self.strings:
            b = s.encode() + b'\0\0'
            a = self.alloc(len(b))
            self.emu.write(a, b)
            self.strings[s] = a
        return self.strings[s]

    def fail(self, code):
        if self.error == AL_NO_ERROR:
            self.error = code

    def names_in(self, n, p):
        return list(struct.unpack(f'<{n}I', self.emu.read(p, 4 * n))) if n > 0 and p else []

    # ------------------------------------------------------------------ time
    def queue_seconds(self, s):
        bufs = [s.static] if s.static else s.queue
        return [self.buffers[b].seconds() if b in self.buffers else 0.0 for b in bufs]

    def position(self, s):
        """Seconds into the queue the source has reached; stops it once its buffers are done."""
        pos = s.played
        if s.state == PLAYING and s.since is not None:
            pos += (CLOCK.now() - s.since) * max(0.0, float(s.props.get(AL_PITCH, 1.0)))
        total = sum(self.queue_seconds(s))
        if s.state == PLAYING and pos >= total:
            if s.looping and total > 0:
                pos %= total
            else:
                pos = total
                s.state, s.played, s.since = STOPPED, total, None
        return pos

    def processed(self, s):
        if s.static:
            return 0
        if s.state == STOPPED:
            return len(s.queue)
        pos, n = self.position(s), 0
        for d in self.queue_seconds(s):
            if pos < d or d <= 0 and pos <= 0:
                break
            pos -= d
            n += 1
        return len(s.queue) if s.state == STOPPED else n

    def source(self, name):
        s = self.sources.get(name)
        if s is None:
            self.fail(AL_INVALID_NAME)
        return s

    # ------------------------------------------------------------------ alc
    def alcOpenDevice(self):
        d = self.alloc(16)
        self.devices.add(d)
        print('[audio] OpenAL device opened (silent)')
        self.ret(d)

    def alcCloseDevice(self):
        self.devices.discard(self.arg(0))
        self.ret(1)

    def alcCreateContext(self):
        dev = self.arg(0)
        if dev not in self.devices:
            self.alc_error = 0xA001
            self.ret(0); return
        c = self.alloc(16)
        self.contexts[c] = dev
        self.ret(c)

    def alcDestroyContext(self):
        c = self.arg(0)
        self.contexts.pop(c, None)
        if self.current == c:
            self.current = 0
        self.ret(0)

    def alcMakeContextCurrent(self):
        c = self.arg(0)
        if c and c not in self.contexts:
            self.alc_error = 0xA002
            self.ret(0); return
        self.current = c
        self.ret(1)

    def alcProcessContext(self): self.ret(0)
    def alcSuspendContext(self): self.ret(0)
    def alcGetCurrentContext(self): self.ret(self.current)
    def alcGetContextsDevice(self): self.ret(self.contexts.get(self.arg(0), 0))

    def alcGetError(self):
        e, self.alc_error = self.alc_error, 0
        self.ret(e)

    def alcGetString(self):
        p = self.arg(1)
        s = {0x1004: 'iPhone Audio Device', 0x1005: 'iPhone Audio Device', 0x1006: 'ALC_EXT_MAC_OSX',
             0x310: '', 0x311: '', 0: 'No Error', 0xA001: 'Invalid Device', 0xA002: 'Invalid Context',
             0xA003: 'Invalid Enum', 0xA004: 'Invalid Value', 0xA005: 'Out of Memory'}.get(p)
        if s is None:
            self.alc_error = 0xA003
            self.ret(0); return
        self.ret(self.cstring(s))

    def alcGetIntegerv(self):
        dev, p, size, out = self.arg(0), self.arg(1), self.arg(2), self.arg(3)
        values = {0x1000: [1], 0x1001: [1], 0x1007: [44100], 0x1008: [60], 0x1009: [0],
                  0x1010: [32], 0x1011: [32], 0x1002: [7],
                  0x1003: [0x1007, 44100, 0x1010, 32, 0x1011, 32, 0]}.get(p)
        if values is None or not out:
            self.alc_error = 0xA003 if values is None else 0xA004
            self.ret(0); return
        values = values[:max(0, size)]
        if values:
            self.emu.write(out, struct.pack(f'<{len(values)}i', *values))
        self.ret(0)

    def alcIsExtensionPresent(self):
        self.ret(1 if self.emu.cstr(self.arg(1)) in EXTENSIONS else 0)

    def alcGetEnumValue(self):
        self.ret(ENUMS.get(self.emu.cstr(self.arg(1)), 0))

    def alcGetProcAddress(self):
        self.ret(self.proc(self.emu.cstr(self.arg(1))))

    def alcCaptureOpenDevice(self): self.ret(0)
    def alcCaptureCloseDevice(self): self.ret(0)
    def alcCaptureStart(self): self.ret(0)
    def alcCaptureStop(self): self.ret(0)
    def alcCaptureSamples(self): self.ret(0)

    # Extension functions have no export to replace: each gets an ARM stub in a page of its own.
    def proc(self, name):
        if name in self.procs:
            return self.procs[name]
        impl = getattr(self, name, None) if name in EXTENSION_PROCS else None
        if impl is None:
            if name and (name.startswith('al') and hasattr(self, name)):
                a = self.emu.syms.get('_' + name + ' (OpenAL)')
                return (a or 0)
            return 0
        a = self.alloc(16)
        self.stubs.replace(a, impl, False)
        self.procs[name] = a
        return a

    def alBufferDataStatic(self):
        self.alBufferData()

    def alcMacOSXMixerOutputRate(self): self.ret(0)
    def alcMacOSXGetMixerOutputRate(self):
        lo, hi = struct.unpack('<II', struct.pack('<d', 44100.0))
        self.uc.reg_write(UC_ARM_REG_R1, hi)
        self.ret(lo)
    def alcMacOSXRenderChannelCount(self): self.ret(0)
    def alcMacOSXGetRenderChannelCount(self): self.ret(2)
    def alcMacOSXSpatialRenderingQuality(self): self.ret(0)
    def alcMacOSXGetSpatialRenderingQuality(self): self.ret(0)
    def alSourceRenderingQuality(self): self.ret(0)
    def alSourceGetRenderingQuality(self): self.ret(0)
    def alSourceAddNotification(self): self.ret(0)
    def alSourceRemoveNotification(self): self.ret(0)

    # ------------------------------------------------------------------ state
    def alGetError(self):
        e, self.error = self.error, AL_NO_ERROR
        self.ret(e)

    def alEnable(self): self.ret(0)
    def alDisable(self): self.ret(0)
    def alIsEnabled(self): self.ret(0)
    def alIsExtensionPresent(self): self.ret(1 if self.emu.cstr(self.arg(0)) in EXTENSIONS else 0)
    def alGetEnumValue(self): self.ret(ENUMS.get(self.emu.cstr(self.arg(0)), 0))
    def alGetProcAddress(self): self.ret(self.proc(self.emu.cstr(self.arg(0))))

    def alGetString(self):
        s = {0xB001: 'Apple Computer Inc.', 0xB002: '1.1', 0xB003: 'Software',
             0xB004: 'AL_EXT_OFFSET AL_EXT_LINEAR_DISTANCE AL_EXT_EXPONENT_DISTANCE AL_EXT_STATIC_BUFFER',
             0: 'No Error', AL_INVALID_NAME: 'Invalid Name', AL_INVALID_ENUM: 'Invalid Enum',
             AL_INVALID_VALUE: 'Invalid Value', AL_INVALID_OPERATION: 'Invalid Operation',
             0xA005: 'Out of Memory'}.get(self.arg(0))
        if s is None:
            self.fail(AL_INVALID_ENUM)
            self.ret(0); return
        self.ret(self.cstring(s))

    def global_value(self, p):
        if p not in self.globals:
            self.fail(AL_INVALID_ENUM)
            return 0
        return self.globals[p]

    def alGetInteger(self): self.ret(int(self.global_value(self.arg(0))))
    def alGetFloat(self): self.ret(fbits(float(self.global_value(self.arg(0)))))
    def alGetBoolean(self): self.ret(1 if self.global_value(self.arg(0)) else 0)
    def alGetDouble(self):
        lo, hi = struct.unpack('<II', struct.pack('<d', float(self.global_value(self.arg(0)))))
        self.uc.reg_write(UC_ARM_REG_R1, hi)
        self.ret(lo)
    def alGetIntegerv(self):
        if self.arg(1): self.emu.w32(self.arg(1), int(self.global_value(self.arg(0))))
        self.ret(0)
    def alGetFloatv(self):
        if self.arg(1): self.emu.w32(self.arg(1), fbits(float(self.global_value(self.arg(0)))))
        self.ret(0)
    def alGetBooleanv(self):
        if self.arg(1): self.emu.write(self.arg(1), bytes([1 if self.global_value(self.arg(0)) else 0]))
        self.ret(0)
    def alGetDoublev(self):
        if self.arg(1): self.emu.write(self.arg(1), struct.pack('<d', float(self.global_value(self.arg(0)))))
        self.ret(0)

    def alDistanceModel(self): self.globals[0xD000] = self.arg(0); self.ret(0)
    def alDopplerFactor(self): self.globals[0xC000] = ffrom(self.arg(0)); self.ret(0)
    def alDopplerVelocity(self): self.globals[0xC001] = ffrom(self.arg(0)); self.ret(0)
    def alSpeedOfSound(self): self.globals[0xC003] = ffrom(self.arg(0)); self.ret(0)

    # ------------------------------------------------------------------ listener
    def alListenerf(self): self.listener[self.arg(0)] = ffrom(self.arg(1)); self.ret(0)
    def alListeneri(self): self.listener[self.arg(0)] = self.arg(1); self.ret(0)
    def alListener3f(self):
        self.listener[self.arg(0)] = (ffrom(self.arg(1)), ffrom(self.arg(2)), ffrom(self.arg(3))); self.ret(0)
    def alListener3i(self):
        self.listener[self.arg(0)] = (self.arg(1), self.arg(2), self.arg(3)); self.ret(0)
    def alListenerfv(self):
        p, v = self.arg(0), self.arg(1)
        n = 6 if p == 0x100F else 3 if p in (0x1004, 0x1006) else 1
        vals = struct.unpack(f'<{n}f', self.emu.read(v, 4 * n)) if v else (0.0,) * n
        self.listener[p] = vals if n > 1 else vals[0]
        self.ret(0)
    def alListeneriv(self):
        p, v = self.arg(0), self.arg(1)
        n = 6 if p == 0x100F else 3 if p in (0x1004, 0x1006) else 1
        vals = struct.unpack(f'<{n}i', self.emu.read(v, 4 * n)) if v else (0,) * n
        self.listener[p] = vals if n > 1 else vals[0]
        self.ret(0)

    def listener_value(self, p):
        if p not in self.listener:
            self.fail(AL_INVALID_ENUM)
            return 0.0
        return self.listener[p]

    def alGetListenerf(self):
        v = self.listener_value(self.arg(0))
        if self.arg(1): self.emu.w32(self.arg(1), fbits(float(v if not isinstance(v, tuple) else v[0])))
        self.ret(0)
    def alGetListeneri(self):
        v = self.listener_value(self.arg(0))
        if self.arg(1): self.emu.w32(self.arg(1), int(v if not isinstance(v, tuple) else v[0]))
        self.ret(0)
    def alGetListener3f(self):
        v = self.listener_value(self.arg(0))
        v = v if isinstance(v, tuple) else (v, v, v)
        for i in range(3):
            if self.arg(1 + i): self.emu.w32(self.arg(1 + i), fbits(float(v[i])))
        self.ret(0)
    def alGetListener3i(self):
        v = self.listener_value(self.arg(0))
        v = v if isinstance(v, tuple) else (v, v, v)
        for i in range(3):
            if self.arg(1 + i): self.emu.w32(self.arg(1 + i), int(v[i]))
        self.ret(0)
    def alGetListenerfv(self):
        v = self.listener_value(self.arg(0))
        v = v if isinstance(v, tuple) else (v,)
        if self.arg(1): self.emu.write(self.arg(1), struct.pack(f'<{len(v)}f', *map(float, v)))
        self.ret(0)
    def alGetListeneriv(self):
        v = self.listener_value(self.arg(0))
        v = v if isinstance(v, tuple) else (v,)
        if self.arg(1): self.emu.write(self.arg(1), struct.pack(f'<{len(v)}i', *map(int, v)))
        self.ret(0)

    # ------------------------------------------------------------------ buffers
    def alGenBuffers(self):
        n, out = self.arg(0), self.arg(1)
        for i in range(max(0, n)):
            name = self.next_name
            self.next_name += 1
            self.buffers[name] = Buffer()
            self.emu.w32(out + 4 * i, name)
        self.ret(0)

    def alDeleteBuffers(self):
        for b in self.names_in(self.arg(0), self.arg(1)):
            if b and b not in self.buffers:
                self.fail(AL_INVALID_NAME); continue
            self.buffers.pop(b, None)
        self.ret(0)

    def alIsBuffer(self): self.ret(1 if self.arg(0) in self.buffers or self.arg(0) == 0 else 0)

    def alBufferData(self):
        b, fmt, data, size, freq = self.arg(0), self.arg(1), self.arg(2), self.arg(3), self.arg(4)
        buf = self.buffers.get(b)
        if buf is None:
            self.fail(AL_INVALID_NAME)
        elif fmt not in FORMATS:
            self.fail(AL_INVALID_ENUM)
        else:
            buf.format, buf.size, buf.freq = fmt, size, freq
        self.ret(0)

    def buffer_value(self, b, p):
        buf = self.buffers.get(b)
        if buf is None:
            self.fail(AL_INVALID_NAME)
            return 0
        ch, bits = FORMATS.get(buf.format, (1, 16))
        v = {FREQUENCY: buf.freq, BITS: bits, CHANNELS: ch, SIZE: buf.size}.get(p)
        if v is None:
            self.fail(AL_INVALID_ENUM)
            return 0
        return v

    def alGetBufferi(self):
        v = self.buffer_value(self.arg(0), self.arg(1))
        if self.arg(2): self.emu.w32(self.arg(2), int(v))
        self.ret(0)
    def alGetBufferiv(self): self.alGetBufferi()
    def alGetBufferf(self):
        v = self.buffer_value(self.arg(0), self.arg(1))
        if self.arg(2): self.emu.w32(self.arg(2), fbits(float(v)))
        self.ret(0)
    def alGetBufferfv(self): self.alGetBufferf()
    def alGetBuffer3f(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alGetBuffer3i(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alBufferf(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alBufferi(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alBuffer3f(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alBuffer3i(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alBufferfv(self): self.fail(AL_INVALID_ENUM); self.ret(0)
    def alBufferiv(self): self.fail(AL_INVALID_ENUM); self.ret(0)

    # ------------------------------------------------------------------ sources
    def alGenSources(self):
        n, out = self.arg(0), self.arg(1)
        for i in range(max(0, n)):
            name = self.next_name
            self.next_name += 1
            self.sources[name] = Source()
            self.emu.w32(out + 4 * i, name)
        self.ret(0)

    def alDeleteSources(self):
        for s in self.names_in(self.arg(0), self.arg(1)):
            if s not in self.sources:
                self.fail(AL_INVALID_NAME); continue
            del self.sources[s]
        self.ret(0)

    def alIsSource(self): self.ret(1 if self.arg(0) in self.sources else 0)

    def set_source(self, name, p, value):
        s = self.source(name)
        if s is None:
            return
        if p == AL_BUFFER:
            b = int(value[0] if isinstance(value, tuple) else value)
            if b and b not in self.buffers:
                self.fail(AL_INVALID_VALUE); return
            if s.state in (PLAYING, PAUSED):
                self.fail(AL_INVALID_OPERATION); return
            s.static, s.queue, s.played, s.since = b, [], 0.0, None
            s.state = INITIAL if s.state == INITIAL else s.state
            return
        if p == AL_LOOPING:
            if s.state == PLAYING:
                pos = self.position(s)
                s.played, s.since = pos, CLOCK.now() if s.state == PLAYING else None
            s.looping = bool(value[0] if isinstance(value, tuple) else value)
            return
        if p == AL_PITCH and s.state == PLAYING:
            s.played, s.since = self.position(s), CLOCK.now()
        if p in (AL_SEC_OFFSET, AL_SAMPLE_OFFSET, AL_BYTE_OFFSET):
            v = float(value[0] if isinstance(value, tuple) else value)
            if p != AL_SEC_OFFSET:
                b = self.buffers.get(s.static or (s.queue[0] if s.queue else 0))
                if b:
                    ch, bits = FORMATS.get(b.format, (1, 16))
                    v = v / (b.freq or 1) / (ch * bits // 8 if p == AL_BYTE_OFFSET else 1)
            s.played = v
            if s.state == PLAYING:
                s.since = CLOCK.now()
            return
        if p in (AL_SOURCE_STATE, AL_BUFFERS_QUEUED, AL_BUFFERS_PROCESSED, AL_SOURCE_TYPE):
            self.fail(AL_INVALID_OPERATION); return
        s.props[p] = value

    def source_value(self, name, p):
        s = self.source(name)
        if s is None:
            return 0
        if p == AL_SOURCE_STATE:
            self.position(s)
            return s.state
        if p == AL_BUFFER:
            return s.static or (s.queue[0] if s.queue else 0)
        if p == AL_LOOPING:
            return int(s.looping)
        if p == AL_BUFFERS_QUEUED:
            return 0 if s.static else len(s.queue)
        if p == AL_BUFFERS_PROCESSED:
            return self.processed(s)
        if p == AL_SOURCE_TYPE:
            return STATIC if s.static else STREAMING if s.queue else UNDETERMINED
        if p in (AL_SEC_OFFSET, AL_SAMPLE_OFFSET, AL_BYTE_OFFSET):
            pos = self.position(s) if s.state in (PLAYING, PAUSED) else 0.0
            if p == AL_SEC_OFFSET:
                return pos
            b = self.buffers.get(s.static or (s.queue[0] if s.queue else 0))
            if not b:
                return 0
            ch, bits = FORMATS.get(b.format, (1, 16))
            return int(pos * b.freq * (ch * bits // 8 if p == AL_BYTE_OFFSET else 1))
        if p not in s.props:
            self.fail(AL_INVALID_ENUM)
            return 0
        return s.props[p]

    def alSourcef(self): self.set_source(self.arg(0), self.arg(1), ffrom(self.arg(2))); self.ret(0)
    def alSourcei(self): self.set_source(self.arg(0), self.arg(1), self.arg(2)); self.ret(0)
    def alSource3f(self):
        self.set_source(self.arg(0), self.arg(1), (ffrom(self.arg(2)), ffrom(self.arg(3)), ffrom(self.arg(4)))); self.ret(0)
    def alSource3i(self):
        self.set_source(self.arg(0), self.arg(1), (self.arg(2), self.arg(3), self.arg(4))); self.ret(0)
    def alSourcefv(self):
        p, v = self.arg(1), self.arg(2)
        n = 3 if p in (0x1004, 0x1005, 0x1006) else 1
        vals = struct.unpack(f'<{n}f', self.emu.read(v, 4 * n)) if v else (0.0,) * n
        self.set_source(self.arg(0), p, vals if n > 1 else vals[0]); self.ret(0)
    def alSourceiv(self):
        p, v = self.arg(1), self.arg(2)
        n = 3 if p in (0x1004, 0x1005, 0x1006) else 1
        vals = struct.unpack(f'<{n}i', self.emu.read(v, 4 * n)) if v else (0,) * n
        self.set_source(self.arg(0), p, vals if n > 1 else vals[0]); self.ret(0)

    def alGetSourcef(self):
        v = self.source_value(self.arg(0), self.arg(1))
        if self.arg(2): self.emu.w32(self.arg(2), fbits(float(v[0] if isinstance(v, tuple) else v)))
        self.ret(0)
    def alGetSourcei(self):
        v = self.source_value(self.arg(0), self.arg(1))
        if self.arg(2): self.emu.w32(self.arg(2), int(v[0] if isinstance(v, tuple) else v) & 0xffffffff)
        self.ret(0)
    def alGetSource3f(self):
        v = self.source_value(self.arg(0), self.arg(1))
        v = v if isinstance(v, tuple) else (v, v, v)
        for i in range(3):
            if self.arg(2 + i): self.emu.w32(self.arg(2 + i), fbits(float(v[i])))
        self.ret(0)
    def alGetSource3i(self):
        v = self.source_value(self.arg(0), self.arg(1))
        v = v if isinstance(v, tuple) else (v, v, v)
        for i in range(3):
            if self.arg(2 + i): self.emu.w32(self.arg(2 + i), int(v[i]) & 0xffffffff)
        self.ret(0)
    def alGetSourcefv(self):
        v = self.source_value(self.arg(0), self.arg(1))
        v = v if isinstance(v, tuple) else (v,)
        if self.arg(2): self.emu.write(self.arg(2), struct.pack(f'<{len(v)}f', *map(float, v)))
        self.ret(0)
    def alGetSourceiv(self):
        v = self.source_value(self.arg(0), self.arg(1))
        v = v if isinstance(v, tuple) else (v,)
        if self.arg(2): self.emu.write(self.arg(2), struct.pack(f'<{len(v)}I', *[int(x) & 0xffffffff for x in v]))
        self.ret(0)

    # playback
    def play(self, name):
        s = self.source(name)
        if s is None:
            return
        if s.state != PAUSED:
            s.played = 0.0              # from the start (a stopped stream's buffers are pending again)
        s.state, s.since = PLAYING, CLOCK.now()

    def stop(self, name):
        s = self.source(name)
        if s is None:
            return
        if s.state != INITIAL:
            s.state, s.since = STOPPED, None
            s.played = sum(self.queue_seconds(s))

    def pause(self, name):
        s = self.source(name)
        if s is None:
            return
        if s.state == PLAYING:
            s.played = self.position(s)
            if s.state == PLAYING:
                s.state, s.since = PAUSED, None

    def rewind(self, name):
        s = self.source(name)
        if s is None:
            return
        s.state, s.played, s.since = INITIAL, 0.0, None

    def alSourcePlay(self): self.play(self.arg(0)); self.ret(0)
    def alSourceStop(self): self.stop(self.arg(0)); self.ret(0)
    def alSourcePause(self): self.pause(self.arg(0)); self.ret(0)
    def alSourceRewind(self): self.rewind(self.arg(0)); self.ret(0)
    def alSourcePlayv(self):
        for s in self.names_in(self.arg(0), self.arg(1)): self.play(s)
        self.ret(0)
    def alSourceStopv(self):
        for s in self.names_in(self.arg(0), self.arg(1)): self.stop(s)
        self.ret(0)
    def alSourcePausev(self):
        for s in self.names_in(self.arg(0), self.arg(1)): self.pause(s)
        self.ret(0)
    def alSourceRewindv(self):
        for s in self.names_in(self.arg(0), self.arg(1)): self.rewind(s)
        self.ret(0)

    def alSourceQueueBuffers(self):
        s = self.source(self.arg(0))
        bufs = self.names_in(self.arg(1), self.arg(2))
        if s is not None:
            if s.static:
                self.fail(AL_INVALID_OPERATION)
            elif any(b and b not in self.buffers for b in bufs):
                self.fail(AL_INVALID_NAME)
            else:
                s.queue.extend(bufs)
        self.ret(0)

    def alSourceUnqueueBuffers(self):
        s = self.source(self.arg(0))
        n, out = self.arg(1), self.arg(2)
        if s is not None:
            if n > self.processed(s):
                self.fail(AL_INVALID_VALUE)
            else:
                secs = self.queue_seconds(s)[:n]
                done = s.queue[:n]
                if s.state == PLAYING:
                    s.played = self.position(s)
                    s.since = CLOCK.now() if s.state == PLAYING else None
                s.played = max(0.0, s.played - sum(secs))
                del s.queue[:n]
                for i, b in enumerate(done):
                    self.emu.w32(out + 4 * i, b)
        self.ret(0)
