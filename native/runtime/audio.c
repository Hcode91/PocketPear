/* AudioToolbox, silent for now: audio sessions, audio queues and system sounds report success so a
 * game carries on, but nothing is played. (OpenAL, in al.c, is the other way games make sound.)
 * Audio files can't be opened yet, which games treat as a missing sound. */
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
