/* Shared declarations of the native runtime. */
#pragma once
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

/* guest memory map */
#define HEAP_BASE      0x01000000u
#define HEAP_LIMIT     0xC0000000u
#define STACK_BASE     0xC0000000u      /* thread stacks grow down from here + n MB */
#define STACK_SIZE     0x00100000u
#define NATIVE_BASE    0xF0000000u      /* fake addresses of native functions */

extern const GameTables *G;            /* the loaded game */

/* arguments and results (iOS ARM ABI: softfp, 64-bit values need no even register) */
static inline uint32_t ARG(CPU *c, int i) { return i < 4 ? c->r[i] : LD32(c->r[13] + 4 * (i - 4)); }
static inline float ARGF(CPU *c, int i) { uint32_t v = ARG(c, i); float f; memcpy(&f, &v, 4); return f; }
static inline double ARGD(CPU *c, int i) {
    uint64_t v = ARG(c, i) | (uint64_t)ARG(c, i + 1) << 32; double d; memcpy(&d, &v, 8); return d;
}
static inline uint64_t ARG64(CPU *c, int i) { return ARG(c, i) | (uint64_t)ARG(c, i + 1) << 32; }
static inline void RET(CPU *c, uint32_t v) { c->r[0] = v; }
static inline void RET64(CPU *c, uint64_t v) { c->r[0] = (uint32_t)v; c->r[1] = (uint32_t)(v >> 32); }
static inline void RETF(CPU *c, float f) { uint32_t v; memcpy(&v, &f, 4); c->r[0] = v; }
static inline void RETD(CPU *c, double d) { uint64_t v; memcpy(&v, &d, 8); RET64(c, v); }
static inline float u2f(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t f2u(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }

static inline void *PTR(uint32_t a) { return a ? (void *)(M + a) : NULL; }
#define STR(a) ((const char *)PTR(a))
static inline uint32_t GADDR(const void *p) { return p ? (uint32_t)((const uint8_t *)p - M) : 0; }

/* core */
CPU *cpu_new(void);                         /* a CPU with its own guest stack */
void call_guest(CPU *c, uint32_t fn);       /* calls a guest (or native) function, args already set */
uint32_t call_guest4(CPU *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
uint32_t native_address(GuestFn fn, const char *name);   /* a fake guest address that calls fn */
uint32_t import_address(const char *name);              /* the address an import slot gets */
void rt_log(const char *fmt, ...);
__attribute__((noreturn)) void rt_fatal(CPU *c, const char *fmt, ...);
extern __thread CPU *current_cpu;

/* heap */
uint32_t gmalloc(uint32_t size);
uint32_t gcalloc(uint32_t n, uint32_t size);
uint32_t grealloc(uint32_t p, uint32_t size);
void gfree(uint32_t p);
uint32_t gstrdup(const char *s);
uint32_t gsize(uint32_t p);

/* paths */
extern char rt_bundle_path[1024];     /* the .app folder, as the game sees it */
extern char rt_documents_path[1024];
const char *host_path(const char *guest, char *buf, size_t n);

/* objc */
void objc_setup(void);
uint32_t objc_sel(const char *name);
uint32_t objc_class(const char *name);
uint32_t objc_send(CPU *c, uint32_t self, uint32_t sel, int nargs, ...);

/* the platform layer (desktop or Android) */
void platform_init(int width, int height);
int platform_frame(void);             /* swaps the frame; returns 0 to quit */
void *platform_gl_proc(const char *name);
void al_pause(int paused);           /* pauses/resumes OpenAL with the app */
double platform_time(void);
