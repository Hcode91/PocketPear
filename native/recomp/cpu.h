/* The guest CPU as the recompiled code sees it. */
#pragma once
#ifdef PPN_FREESTANDING
/* the game's code is compiled on the phone with no C library headers */
typedef unsigned char uint8_t; typedef signed char int8_t;
typedef unsigned short uint16_t; typedef short int16_t;
typedef unsigned int uint32_t; typedef int int32_t;
typedef unsigned long long uint64_t; typedef long long int64_t;
typedef unsigned long size_t; typedef unsigned long uintptr_t;
#define memcpy __builtin_memcpy
#define nearbyint __builtin_nearbyint
#define fabs __builtin_fabs
#define fabsf __builtin_fabsf
#define sqrt __builtin_sqrt
#define sqrtf __builtin_sqrtf
#else
#include <stdint.h>
#include <string.h>
#include <math.h>
#endif

typedef struct CPU {
    uint32_t r[16];
    uint32_t n, z, cf, v;   /* flags, each 0 or 1 */
    uint32_t sc;            /* shifter carry-out of a register-shifted operand */
    uint32_t fpscr;
    union {
        float s[32];
        double d[16];
        uint32_t sw[32];
        uint64_t dw[16];
    } f;
} CPU;

typedef void (*GuestFn)(CPU *);
typedef struct { uint32_t addr; GuestFn fn; } FuncEntry;
typedef struct { uint32_t addr; int is_stub; const char *name; } ImportSlot;

/* guest memory: one flat 4 GB reservation */
extern uint8_t *M;

static inline uint32_t LD32(uint32_t a) { uint32_t v; memcpy(&v, M + a, 4); return v; }
static inline uint32_t LD16(uint32_t a) { uint16_t v; memcpy(&v, M + a, 2); return v; }
static inline uint32_t LD8(uint32_t a) { return M[a]; }
static inline void ST32(uint32_t a, uint32_t v) { memcpy(M + a, &v, 4); }
static inline void ST16(uint32_t a, uint32_t v) { uint16_t h = (uint16_t)v; memcpy(M + a, &h, 2); }
static inline void ST8(uint32_t a, uint32_t v) { M[a] = (uint8_t)v; }

#define ROR(v, n) (((uint32_t)(v) >> (n)) | ((uint32_t)(v) << (32 - (n))))

static inline void NZ(CPU *c, uint32_t r) { c->n = r >> 31; c->z = r == 0; }

static inline uint32_t ADDS(CPU *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    NZ(c, r); c->cf = r < a; c->v = ((~(a ^ b) & (a ^ r)) >> 31) & 1;
    return r;
}
static inline uint32_t ADCS(CPU *c, uint32_t a, uint32_t b) {
    uint64_t w = (uint64_t)a + b + c->cf;
    uint32_t r = (uint32_t)w;
    NZ(c, r); c->cf = (uint32_t)(w >> 32); c->v = ((~(a ^ b) & (a ^ r)) >> 31) & 1;
    return r;
}
static inline uint32_t SUBS(CPU *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    NZ(c, r); c->cf = a >= b; c->v = (((a ^ b) & (a ^ r)) >> 31) & 1;
    return r;
}
static inline uint32_t SBCS(CPU *c, uint32_t a, uint32_t b) {
    uint64_t w = (uint64_t)a - b - !c->cf;
    uint32_t r = (uint32_t)w;
    NZ(c, r); c->cf = (w >> 32) == 0; c->v = (((a ^ b) & (a ^ r)) >> 31) & 1;
    return r;
}
static inline uint32_t RSBS(CPU *c, uint32_t a, uint32_t b) { return SUBS(c, b, a); }
static inline uint32_t RSCS(CPU *c, uint32_t a, uint32_t b) { return SBCS(c, b, a); }

/* register-specified shifts: amount 0..255, carry into c->sc */
static inline uint32_t sh_lsl(CPU *c, uint32_t v, uint32_t n, int carry) {
    (void)carry;
    if (n == 0) { c->sc = c->cf; return v; }
    if (n < 32) { c->sc = (v >> (32 - n)) & 1; return v << n; }
    c->sc = n == 32 ? v & 1 : 0; return 0;
}
static inline uint32_t sh_lsr(CPU *c, uint32_t v, uint32_t n, int carry) {
    (void)carry;
    if (n == 0) { c->sc = c->cf; return v; }
    if (n < 32) { c->sc = (v >> (n - 1)) & 1; return v >> n; }
    c->sc = n == 32 ? v >> 31 : 0; return 0;
}
static inline uint32_t sh_asr(CPU *c, uint32_t v, uint32_t n, int carry) {
    (void)carry;
    if (n == 0) { c->sc = c->cf; return v; }
    if (n < 32) { c->sc = (v >> (n - 1)) & 1; return (uint32_t)((int32_t)v >> n); }
    c->sc = v >> 31; return (uint32_t)((int32_t)v >> 31);
}
static inline uint32_t sh_ror(CPU *c, uint32_t v, uint32_t n, int carry) {
    (void)carry;
    if (n == 0) { c->sc = c->cf; return v; }
    n &= 31;
    if (n == 0) { c->sc = v >> 31; return v; }
    c->sc = (v >> (n - 1)) & 1; return ROR(v, n);
}

static inline uint32_t GET_CPSR(CPU *c) {
    return (c->n << 31) | (c->z << 30) | (c->cf << 29) | (c->v << 28) | 0x10;
}
static inline void SET_FLAGS(CPU *c, uint32_t v) {
    c->n = v >> 31; c->z = (v >> 30) & 1; c->cf = (v >> 29) & 1; c->v = (v >> 28) & 1;
}

static inline void FCMP(CPU *c, double a, double b) {
    uint32_t f;
    if (a != a || b != b) f = 0x3;          /* unordered: C V */
    else if (a == b) f = 0x6;               /* Z C */
    else if (a < b) f = 0x8;                /* N */
    else f = 0x2;                           /* C */
    c->fpscr = (c->fpscr & 0x0fffffffu) | (f << 28);
}

static inline uint32_t f2s_trunc(double v) {
    if (v != v) return 0;
    if (v >= 2147483647.0) return 0x7fffffffu;
    if (v <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)v;
}
static inline uint32_t f2u_trunc(double v) {
    if (v != v || v <= 0) return 0;
    if (v >= 4294967295.0) return 0xffffffffu;
    return (uint32_t)v;
}
static inline uint32_t f2s_round(double v) { return f2s_trunc(nearbyint(v)); }
static inline uint32_t f2u_round(double v) { return f2u_trunc(nearbyint(v)); }

static inline uint32_t usat(CPU *c, int32_t v, int bits) {
    (void)c; int32_t hi = (int32_t)((1u << bits) - 1);
    return v < 0 ? 0 : v > hi ? (uint32_t)hi : (uint32_t)v;
}
static inline uint32_t ssat(CPU *c, int32_t v, int bits) {
    (void)c; int32_t hi = (int32_t)((1u << (bits - 1)) - 1), lo = -hi - 1;
    return (uint32_t)(v < lo ? lo : v > hi ? hi : v);
}
static inline uint32_t sat32(int64_t v) {
    return (uint32_t)(v > 2147483647 ? 2147483647 : v < -2147483648LL ? -2147483648LL : v);
}
static inline uint32_t qadd(CPU *c, uint32_t a, uint32_t b) { (void)c; return sat32((int64_t)(int32_t)a + (int32_t)b); }
static inline uint32_t qsub(CPU *c, uint32_t a, uint32_t b) { (void)c; return sat32((int64_t)(int32_t)a - (int32_t)b); }
static inline uint32_t qdadd(CPU *c, uint32_t a, uint32_t b) { return qadd(c, a, sat32(2 * (int64_t)(int32_t)b)); }
static inline uint32_t qdsub(CPU *c, uint32_t a, uint32_t b) { return qsub(c, a, sat32(2 * (int64_t)(int32_t)b)); }

void dispatch(CPU *c, uint32_t target);
#ifdef PPN_TRACE
void sp_mismatch(CPU *c, uint32_t at, uint32_t before);
#define SP_SAVE(c) uint32_t sp_before_ = (c)->r[13]
#define SP_CHECK(c, at) do { if ((c)->r[13] != sp_before_) sp_mismatch(c, at, sp_before_); } while (0)
void trace_enter(CPU *c, uint32_t a);
#define TRACE_ENTER(c, a) trace_enter(c, a)
#else
#define TRACE_ENTER(c, a) ((void)0)
#define SP_SAVE(c) ((void)0)
#define SP_CHECK(c, at) ((void)0)
#endif
void trap(CPU *c, uint32_t at);

typedef struct { const char *name; uint32_t vmaddr, vmsize, fileoff, filesize; } ImageSegment;
typedef struct { uint32_t addr; const char *name; } ImportRef;
typedef struct { const char *seg, *name; uint32_t addr, size; } ImageSection;
/* an import the game defines itself (a C++ weak definition dyld binds to the game's own copy):
   the word at addr gets value, or has value added (an external relocation) */
typedef struct { uint32_t addr, value; int add; } OwnBinding;

/* what a compiled game hands the runtime (ppn_game) */
#define PPN_ABI 3
typedef struct {
    unsigned abi;
    const FuncEntry *functions; unsigned function_count; const char *const *function_names;
    const ImportSlot *imports; unsigned import_count;
    const ImageSegment *segments; unsigned segment_count;
    const ImportRef *extrels; unsigned extrel_count;
    const ImageSection *sections; unsigned section_count;
    uint32_t main;
    GuestFn *imp; const char *const *imp_names; unsigned imp_count;
    const OwnBinding *own; unsigned own_count;
    uint32_t slice_offset;      /* where the compiled slice starts in a fat executable */
} GameTables;
