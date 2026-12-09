/* OpenAL, passed to the host's OpenAL (OpenAL Soft). Without one, sound is silent. */
#include "rt.h"
#include <dlfcn.h>
#include <time.h>

#define IMP(n) void IMP_##n(CPU *c)
static void *al;
static int have(void) {
    static int tried;
    if (!tried) {
        tried = 1;
        al = dlopen("libopenal.so.1", RTLD_NOW);
        if (!al) al = dlopen("libopenal.so", RTLD_NOW);
        rt_log("[al] OpenAL %s", al ? "loaded" : "not found: silent");
    }
    return al != NULL;
}
#define F(name, type) static type name##_p; static int name##_ok; \
    static type get_##name(void) { if (!name##_ok) { name##_ok = 1; name##_p = have() ? (type)dlsym(al, #name) : NULL; } return name##_p; }

typedef void (*V_i_p)(uint32_t, void *);
typedef void (*V_i)(uint32_t);
typedef void (*V_i_i_i)(uint32_t, uint32_t, uint32_t);
typedef void (*V_i_i_f)(uint32_t, uint32_t, float);
typedef void (*V_i_f)(uint32_t, float);
typedef void (*V_i_i_p)(uint32_t, uint32_t, void *);
typedef void (*V_i_f_f_f)(uint32_t, float, float, float);
typedef void (*V_i_i_f_f_f)(uint32_t, uint32_t, float, float, float);
typedef void (*V_i_i_p_i_i)(uint32_t, uint32_t, void *, uint32_t, uint32_t);
typedef void (*V_i_p_p_p)(uint32_t, void *, void *, void *);
typedef uint32_t (*I_v)(void);
typedef uint32_t (*I_i)(uint32_t);
typedef void *(*P_p)(void *);
typedef void *(*P_p_p)(void *, void *);
typedef void *(*P_i)(uint32_t);
typedef uint32_t (*I_p)(void *);
typedef void (*V_p)(void *);
typedef void *(*P_v)(void);

F(alGenBuffers, V_i_p) F(alDeleteBuffers, V_i_p) F(alGenSources, V_i_p) F(alDeleteSources, V_i_p)
F(alBufferData, V_i_i_p_i_i) F(alDistanceModel, V_i) F(alEnable, V_i) F(alGetBufferi, V_i_i_p)
F(alGetError, I_v) F(alGetListener3f, V_i_p_p_p) F(alGetListenerf, V_i_p) F(alGetListeneri, V_i_p)
F(alGetSourcef, V_i_i_p) F(alGetSourcefv, V_i_i_p) F(alGetSourcei, V_i_i_p) F(alGetString, P_i)
F(alIsBuffer, I_i) F(alListener3f, V_i_f_f_f) F(alListenerf, V_i_f) F(alListenerfv, V_i_p)
F(alSource3f, V_i_i_f_f_f) F(alSourcePause, V_i) F(alSourcePlay, V_i) F(alSourceStop, V_i)
F(alSourcef, V_i_i_f) F(alSourcefv, V_i_i_p) F(alSourcei, V_i_i_i)
F(alcOpenDevice, P_p) F(alcCloseDevice, I_p) F(alcCreateContext, P_p_p) F(alcDestroyContext, V_p)
F(alcGetCurrentContext, P_v) F(alcMakeContextCurrent, I_p)

/* device and context handles are host pointers: the guest gets small ids */
static void *handles[16]; static int nhandles;
static uint32_t wrap(void *p) { if (!p) return 0; for (int i = 0; i < nhandles; i++) if (handles[i] == p) return 0x100 + (uint32_t)i; handles[nhandles] = p; return 0x100 + (uint32_t)nhandles++; }
static void *unwrap(uint32_t g) { return g >= 0x100 && g < 0x100 + (uint32_t)nhandles ? handles[g - 0x100] : NULL; }

static uint32_t fake_names = 1;
static void fake_gen(CPU *c) { for (uint32_t i = 0; i < ARG(c, 0); i++) ST32(ARG(c, 1) + 4 * i, fake_names++); }

IMP(_alGenBuffers) { if (get_alGenBuffers()) get_alGenBuffers()(ARG(c, 0), PTR(ARG(c, 1))); else fake_gen(c); }
IMP(_alGenSources) { if (get_alGenSources()) get_alGenSources()(ARG(c, 0), PTR(ARG(c, 1))); else fake_gen(c); }
IMP(_alDeleteBuffers) { if (get_alDeleteBuffers()) get_alDeleteBuffers()(ARG(c, 0), PTR(ARG(c, 1))); }
IMP(_alDeleteSources) { if (get_alDeleteSources()) get_alDeleteSources()(ARG(c, 0), PTR(ARG(c, 1))); }
IMP(_alBufferData) { if (get_alBufferData()) get_alBufferData()(ARG(c, 0), ARG(c, 1), PTR(ARG(c, 2)), ARG(c, 3), ARG(c, 4)); }
IMP(_alDistanceModel) { if (get_alDistanceModel()) get_alDistanceModel()(ARG(c, 0)); }
IMP(_alEnable) { if (get_alEnable()) get_alEnable()(ARG(c, 0)); }
IMP(_alGetBufferi) { if (get_alGetBufferi()) get_alGetBufferi()(ARG(c, 0), ARG(c, 1), PTR(ARG(c, 2))); else ST32(ARG(c, 2), 0); }
IMP(_alGetError) { RET(c, get_alGetError() ? get_alGetError()() : 0); }
IMP(_alGetListener3f) { if (get_alGetListener3f()) get_alGetListener3f()(ARG(c, 0), PTR(ARG(c, 1)), PTR(ARG(c, 2)), PTR(ARG(c, 3))); }
IMP(_alGetListenerf) { if (get_alGetListenerf()) get_alGetListenerf()(ARG(c, 0), PTR(ARG(c, 1))); else ST32(ARG(c, 1), 0); }
IMP(_alGetListeneri) { if (get_alGetListeneri()) get_alGetListeneri()(ARG(c, 0), PTR(ARG(c, 1))); else ST32(ARG(c, 1), 0); }
IMP(_alGetSourcef) { if (get_alGetSourcef()) get_alGetSourcef()(ARG(c, 0), ARG(c, 1), PTR(ARG(c, 2))); else ST32(ARG(c, 2), 0); }
IMP(_alGetSourcefv) { if (get_alGetSourcefv()) get_alGetSourcefv()(ARG(c, 0), ARG(c, 1), PTR(ARG(c, 2))); }
IMP(_alGetSourcei) {
    if (get_alGetSourcei()) get_alGetSourcei()(ARG(c, 0), ARG(c, 1), PTR(ARG(c, 2)));
    else ST32(ARG(c, 2), ARG(c, 1) == 0x1010 ? 0x1014 : 0);   /* AL_SOURCE_STATE: stopped */
}
static uint32_t al_strings[8];
IMP(_alGetString) {
    uint32_t k = ARG(c, 0) & 7;
    if (!al_strings[k]) { const char *s = get_alGetString() ? get_alGetString()(ARG(c, 0)) : "WPR"; al_strings[k] = gstrdup(s ? s : ""); }
    RET(c, al_strings[k]);
}
IMP(_alIsBuffer) { RET(c, get_alIsBuffer() ? get_alIsBuffer()(ARG(c, 0)) : 1); }
IMP(_alListener3f) { if (get_alListener3f()) get_alListener3f()(ARG(c, 0), ARGF(c, 1), ARGF(c, 2), ARGF(c, 3)); }
IMP(_alListenerf) { if (get_alListenerf()) get_alListenerf()(ARG(c, 0), ARGF(c, 1)); }
IMP(_alListenerfv) { if (get_alListenerfv()) get_alListenerfv()(ARG(c, 0), PTR(ARG(c, 1))); }
IMP(_alSource3f) { if (get_alSource3f()) get_alSource3f()(ARG(c, 0), ARG(c, 1), ARGF(c, 2), ARGF(c, 3), ARGF(c, 4)); }
IMP(_alSourcePause) { if (get_alSourcePause()) get_alSourcePause()(ARG(c, 0)); }
IMP(_alSourcePlay) { if (get_alSourcePlay()) get_alSourcePlay()(ARG(c, 0)); }
IMP(_alSourceStop) { if (get_alSourceStop()) get_alSourceStop()(ARG(c, 0)); }
IMP(_alSourcef) { if (get_alSourcef()) get_alSourcef()(ARG(c, 0), ARG(c, 1), ARGF(c, 2)); }
IMP(_alSourcefv) { if (get_alSourcefv()) get_alSourcefv()(ARG(c, 0), ARG(c, 1), PTR(ARG(c, 2))); }
IMP(_alSourcei) { if (get_alSourcei()) get_alSourcei()(ARG(c, 0), ARG(c, 1), ARG(c, 2)); }
static void *open_device;
IMP(_alcOpenDevice) {
    if (!get_alcOpenDevice()) { RET(c, 0x1ff); return; }
    void *d = get_alcOpenDevice()(NULL);
    rt_log("[al] %s", d ? "sound device open" : "no sound device: silent");
    if (d) open_device = d;
    RET(c, wrap(d));
}
/* called when the app goes to the background and comes back: OpenAL keeps mixing on its own
 * thread, so without this a game's music would carry on playing while it's paused */
void al_stream_pause(int paused);
void al_pause(int paused) {
    al_stream_pause(paused);
    if (!open_device || !have()) return;
    void (*f)(void *) = (void (*)(void *))dlsym(al, paused ? "alcDevicePauseSOFT" : "alcDeviceResumeSOFT");
    if (f) f(open_device);
}
IMP(_alcProcessContext) { (void)c; }
IMP(_alcSuspendContext) { (void)c; }
IMP(_alcCloseDevice) { if (unwrap(ARG(c, 0)) == open_device) open_device = NULL; RET(c, get_alcCloseDevice() ? get_alcCloseDevice()(unwrap(ARG(c, 0))) : 1); }
IMP(_alcCreateContext) { RET(c, get_alcCreateContext() ? wrap(get_alcCreateContext()(unwrap(ARG(c, 0)), NULL)) : 0x1fe); }
IMP(_alcDestroyContext) { if (get_alcDestroyContext()) get_alcDestroyContext()(unwrap(ARG(c, 0))); }
IMP(_alcGetCurrentContext) { RET(c, get_alcGetCurrentContext() ? wrap(get_alcGetCurrentContext()()) : 0x1fe); }
IMP(_alcMakeContextCurrent) { RET(c, get_alcMakeContextCurrent() ? get_alcMakeContextCurrent()(unwrap(ARG(c, 0))) : 1); }
IMP(_alcGetProcAddress) { RET(c, 0); }
typedef void (*V_f)(float);
F(alDopplerFactor, V_f) F(alSpeedOfSound, V_f) F(alcGetContextsDevice, P_p)
IMP(_alDopplerFactor) { if (get_alDopplerFactor()) get_alDopplerFactor()(ARGF(c, 0)); }
IMP(_alSpeedOfSound) { if (get_alSpeedOfSound()) get_alSpeedOfSound()(ARGF(c, 0)); }
IMP(_alcGetContextsDevice) {
    RET(c, get_alcGetContextsDevice() ? wrap(get_alcGetContextsDevice()(unwrap(ARG(c, 0)))) : 0x1ff);
}

/* ------------------------------------------------------------------ a PCM stream of our own (for games that
 * play through an audio unit instead of OpenAL): its own device and context, current only on the thread
 * that feeds it (ALC_EXT_thread_local_context), so it never disturbs a game's own OpenAL use. */
static void *stream_dev, *stream_ctx;
static uint32_t stream_src, stream_bufs[8];
static int stream_nfree;
int al_stream_open(void) {
    if (!have()) return 0;
    void *(*open_dev)(const char *) = (void *(*)(const char *))dlsym(al, "alcOpenDevice");
    void *(*create)(void *, const int *) = (void *(*)(void *, const int *))dlsym(al, "alcCreateContext");
    int (*set_thread)(void *) = (int (*)(void *))dlsym(al, "alcSetThreadContext");
    if (!open_dev || !create || !set_thread) return 0;
    if (!stream_dev) stream_dev = open_dev(NULL);
    if (!stream_dev) { rt_log("[audio] no sound device: silent"); return 0; }
    if (!stream_ctx) stream_ctx = create(stream_dev, NULL);
    if (!stream_ctx || !set_thread(stream_ctx)) return 0;
    get_alGenSources()(1, &stream_src);
    get_alGenBuffers()(8, stream_bufs);
    stream_nfree = 8;
    rt_log("[audio] audio unit output through OpenAL");
    return 1;
}
/* queues one block of interleaved 16-bit PCM; waits while enough is queued (about 4 blocks) */
void al_stream_queue(const int16_t *pcm, int frames, int channels, int rate) {
    void (*unqueue)(uint32_t, int, uint32_t *) = (void (*)(uint32_t, int, uint32_t *))dlsym(al, "alSourceUnqueueBuffers");
    void (*queue)(uint32_t, int, const uint32_t *) = (void (*)(uint32_t, int, const uint32_t *))dlsym(al, "alSourceQueueBuffers");
    for (;;) {
        int processed = 0; get_alGetSourcei()(stream_src, 0x1016 /* AL_BUFFERS_PROCESSED */, &processed);
        while (processed-- > 0 && stream_nfree < 8) { uint32_t b; unqueue(stream_src, 1, &b); stream_bufs[stream_nfree++] = b; }
        if (stream_nfree > 4) break;
        struct timespec t = {0, 2000000}; nanosleep(&t, NULL);
    }
    uint32_t b = stream_bufs[--stream_nfree];
    get_alBufferData()(b, channels == 1 ? 0x1101 : 0x1103, (void *)pcm, (uint32_t)(frames * channels * 2), (uint32_t)rate);
    queue(stream_src, 1, &b);
    int state = 0; get_alGetSourcei()(stream_src, 0x1010 /* AL_SOURCE_STATE */, &state);
    if (state != 0x1012 /* AL_PLAYING */) get_alSourcePlay()(stream_src);
}
void al_stream_pause(int paused) {
    if (!stream_dev || !have()) return;
    void (*f)(void *) = (void (*)(void *))dlsym(al, paused ? "alcDevicePauseSOFT" : "alcDeviceResumeSOFT");
    if (f) f(stream_dev);
}
