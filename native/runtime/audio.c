/* AudioToolbox: audio sessions, audio queues and system sounds report success so a game carries on,
 * but nothing is played through them yet. Audio files can't be opened yet, which games treat as a
 * missing sound. The RemoteIO audio unit does play: the game's render callback is called from a thread
 * of ours and what it writes goes out through OpenAL (al.c), which is the other way games make sound. */
#include "rt.h"
#define IMP(n) void IMP_##n(CPU *c)

/* AudioSessionGetProperty(id, &size, out): zeros, except the hardware sample rate */
IMP(_AudioSessionInitialize) { RET(c, 0); }
IMP(_AudioSessionSetActive) { RET(c, 0); }
IMP(_AudioSessionSetProperty) { RET(c, 0); }
IMP(_AudioSessionAddPropertyListener) { RET(c, 0); }
IMP(_AudioSessionGetProperty) {
    uint32_t id = ARG(c, 0), sizep = ARG(c, 1), out = ARG(c, 2);
    uint32_t n = sizep ? LD32(sizep) : 0;
    if (out) for (uint32_t k = 0; k < n; k++) ST8(out + k, 0);
    if (id == 0x63687372 && out && n >= 8) {      /* 'chsr': current hardware sample rate (Float64) */
        double r = 44100; uint64_t v; memcpy(&v, &r, 8); ST32(out, (uint32_t)v); ST32(out + 4, (uint32_t)(v >> 32));
    }
    RET(c, 0);
}

/* audio queues: a queue is a guest word; a buffer is AudioQueueBuffer
 * {capacity, data, byteSize, userData, packetDescCapacity, packetDescs, packetDescCount} */
IMP(_AudioQueueNewOutput) { uint32_t q = gmalloc(16); ST32(ARG(c, 6), q); RET(c, 0); }
IMP(_AudioQueueAllocateBuffer) {
    uint32_t size = ARG(c, 1), b = gmalloc(32);
    for (int k = 0; k < 8; k++) ST32(b + 4 * k, 0);
    ST32(b, size); ST32(b + 4, gmalloc(size ? size : 4));
    ST32(ARG(c, 2), b);
    RET(c, 0);
}
IMP(_AudioQueueEnqueueBuffer) { RET(c, 0); }
IMP(_AudioQueuePrime) { if (ARG(c, 2)) ST32(ARG(c, 2), ARG(c, 1)); RET(c, 0); }
IMP(_AudioQueueStart) { RET(c, 0); }
IMP(_AudioQueueStop) { RET(c, 0); }
IMP(_AudioQueuePause) { RET(c, 0); }
IMP(_AudioQueueDispose) { RET(c, 0); }
IMP(_AudioQueueSetParameter) { RET(c, 0); }
IMP(_AudioQueueSetProperty) { RET(c, 0); }
IMP(_AudioQueueAddPropertyListener) { RET(c, 0); }
IMP(_AudioQueueGetProperty) {
    uint32_t sizep = ARG(c, 3), out = ARG(c, 2), n = sizep ? LD32(sizep) : 0;
    if (out) for (uint32_t k = 0; k < n; k++) ST8(out + k, 0);
    RET(c, 0);
}

/* audio files: not readable yet ('typ?': unsupported file type) */
IMP(_AudioFileOpenURL) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); RET(c, 0x7479703fu); }
IMP(_AudioFileClose) { RET(c, 0); }
IMP(_AudioFileGetProperty) { RET(c, 0x7479703fu); }
IMP(_AudioFileGetPropertyInfo) { RET(c, 0x7479703fu); }
IMP(_AudioFileReadPackets) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); RET(c, 0x7479703fu); }

/* system sounds */
IMP(_AudioServicesPlaySystemSound) { (void)c; }
IMP(_AudioServicesCreateSystemSoundID) { if (ARG(c, 1)) ST32(ARG(c, 1), 1); RET(c, 0); }
IMP(_AudioServicesDisposeSystemSoundID) { RET(c, 0); }
IMP(_AudioServicesAddSystemSoundCompletion) { RET(c, 0); }
IMP(_AudioServicesRemoveSystemSoundCompletion) { (void)c; }

/* ------------------------------------------------------------------ the RemoteIO audio unit
 * One unit: its stream format (kAudioUnitProperty_StreamFormat, 8) and render callback
 * (kAudioUnitProperty_SetRenderCallback, 23) are kept; AudioOutputUnitStart starts a thread that asks the
 * callback for 512 frames at a time, as iOS does, and queues them on OpenAL. */
int al_stream_open(void);
void al_stream_queue(const int16_t *pcm, int frames, int channels, int rate);
static struct {
    double rate; uint32_t format_flags, bytes_per_frame, channels, bits;
    uint32_t proc, refcon;
    volatile int running;
    pthread_t thread;
} unit = {44100, 0xc, 4, 2, 16, 0, 0, 0, 0};
#define UNIT_HANDLE 0xa0d10u
IMP(_AudioComponentFindNext) { RET(c, ARG(c, 0) ? 0 : 0xc0b0u); }   /* one component: the output unit */
IMP(_AudioComponentInstanceNew) { ST32(ARG(c, 1), UNIT_HANDLE); RET(c, 0); }
IMP(_AudioComponentInstanceDispose) { unit.running = 0; RET(c, 0); }
IMP(_AudioUnitSetProperty) {   /* (unit, property, scope, element, data, size) */
    uint32_t prop = ARG(c, 1), data = ARG(c, 4);
    if (prop == 8 && data) {        /* AudioStreamBasicDescription */
        uint64_t r = LD32(data) | (uint64_t)LD32(data + 4) << 32; memcpy(&unit.rate, &r, 8);
        unit.format_flags = LD32(data + 12); unit.bytes_per_frame = LD32(data + 24);
        unit.channels = LD32(data + 28); unit.bits = LD32(data + 32);
        rt_log("[audio] audio unit format: %.0f Hz, %u channel(s), %u bits, flags %x", unit.rate, unit.channels, unit.bits, unit.format_flags);
    } else if (prop == 23 && data) {
        unit.proc = LD32(data); unit.refcon = LD32(data + 4);
    }
    RET(c, 0);
}
IMP(_AudioUnitGetProperty) {
    uint32_t prop = ARG(c, 1), data = ARG(c, 4), sizep = ARG(c, 5);
    if (prop == 8 && data) {
        uint64_t r; memcpy(&r, &unit.rate, 8);
        uint32_t w[10] = {(uint32_t)r, (uint32_t)(r >> 32), 0x6c70636d /* 'lpcm' */, unit.format_flags,
                          unit.bytes_per_frame, 1, unit.bytes_per_frame, unit.channels, unit.bits, 0};
        for (int i = 0; i < 10; i++) ST32(data + 4 * i, w[i]);
        if (sizep) ST32(sizep, 40);
    }
    RET(c, 0);
}
IMP(_AudioUnitInitialize) { RET(c, 0); }
IMP(_AudioUnitUninitialize) { RET(c, 0); }

static float sample_at(const uint8_t *p, uint32_t flags, uint32_t bits) {
    if (flags & 1) { float f; memcpy(&f, p, 4); return f; }          /* float */
    if (bits == 16) { int16_t v; memcpy(&v, p, 2); return v / 32768.0f; }
    if (bits == 32) {                                                /* 8.24 fixed point (the canonical unit format) or s32 */
        int32_t v; memcpy(&v, p, 4);
        int frac = (int)((flags >> 7) & 0x3f);              /* kLinearPCMFormatFlagsSampleFractionShift */
        return frac ? v / (float)(1u << frac) : v / 2147483648.0f;
    }
    if (bits == 8) return ((int)p[0] - 128) / 128.0f;
    return 0;
}
static void *unit_thread(void *arg) {
    (void)arg;
    CPU *c = cpu_new();
    current_cpu = c;
    if (!al_stream_open()) { unit.running = 0; return NULL; }
    const uint32_t frames = 512;
    uint32_t ch = unit.channels ? unit.channels : 2, nonint = (unit.format_flags & 0x20) != 0;
    uint32_t bps = unit.bits / 8 ? unit.bits / 8 : 2;
    uint32_t nbuf = nonint ? ch : 1, per = nonint ? bps : bps * ch;
    uint32_t list = gcalloc(1, 8 + 16 * nbuf), flags = gcalloc(1, 4), stamp = gcalloc(1, 64);
    uint32_t data = gcalloc(nbuf, frames * per);
    int16_t *pcm = malloc(frames * 2 * sizeof(int16_t));
    double sample_time = 0;
    while (unit.running) {
        ST32(list, nbuf);
        for (uint32_t b = 0; b < nbuf; b++) {
            ST32(list + 4 + 12 * b, nonint ? 1 : ch);
            ST32(list + 8 + 12 * b, frames * per);
            ST32(list + 12 + 12 * b, data + b * frames * per);
        }
        memset(PTR(data), 0, nbuf * frames * per);
        ST32(flags, 0);
        uint64_t st; memcpy(&st, &sample_time, 8); ST32(stamp, (uint32_t)st); ST32(stamp + 4, (uint32_t)(st >> 32)); ST32(stamp + 56, 1);
        /* render(refCon, &flags, &timestamp, bus 0, frames, list): two arguments on the stack */
        c->r[13] -= 8;
        ST32(c->r[13], frames); ST32(c->r[13] + 4, list);
        call_guest4(c, unit.proc, unit.refcon, flags, stamp, 0);
        c->r[13] += 8;
        sample_time += frames;
        for (uint32_t f = 0; f < frames; f++)
            for (uint32_t k = 0; k < 2 && k < ch; k++) {
                const uint8_t *p = nonint ? (const uint8_t *)PTR(LD32(list + 12 + 12 * k)) + f * bps
                                          : (const uint8_t *)PTR(data) + f * per + k * bps;
                float v = sample_at(p, unit.format_flags, unit.bits);
                if (v > 1) v = 1; if (v < -1) v = -1;
                pcm[f * (ch > 1 ? 2 : 1) + k] = (int16_t)(v * 32767);
            }
        al_stream_queue(pcm, (int)frames, ch > 1 ? 2 : 1, (int)unit.rate);
    }
    free(pcm);
    return NULL;
}
IMP(_AudioOutputUnitStart) {
    if (!unit.running && unit.proc) {
        unit.running = 1;
        pthread_create(&unit.thread, NULL, unit_thread, NULL);
        pthread_detach(unit.thread);
    }
    RET(c, 0);
}
IMP(_AudioOutputUnitStop) { unit.running = 0; RET(c, 0); }
