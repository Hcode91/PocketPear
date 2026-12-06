/* pthreads for guest threads, and the SjLj unwinder registration calls. */
#include "objc.h"
#include <errno.h>

#define IMP(n) void IMP_##n(CPU *c)

/* guest synchronisation objects are looked up by their guest address */
static HMap mutexes, conds;
static pthread_mutex_t map_lock = PTHREAD_MUTEX_INITIALIZER;

static pthread_mutex_t *mutex_of(uint32_t g, int recursive_hint) {
    uint64_t v;
    pthread_mutex_lock(&map_lock);
    if (!hmap_get(&mutexes, g, &v)) {
        pthread_mutex_t *m = malloc(sizeof *m);
        pthread_mutexattr_t at; pthread_mutexattr_init(&at);
        /* Darwin: PTHREAD_RECURSIVE_MUTEX_INITIALIZER has signature 0x32AAABA7 with type at +4..; we note
         * the type the game asked for at init time in the guest word +8 */
        if (recursive_hint) pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(m, &at);
        hmap_put(&mutexes, g, (uint64_t)(uintptr_t)m);
        v = (uint64_t)(uintptr_t)m;
    }
    pthread_mutex_unlock(&map_lock);
    return (pthread_mutex_t *)(uintptr_t)v;
}

IMP(_pthread_mutexattr_init) { ST32(ARG(c, 0), 0x4d545841); ST32(ARG(c, 0) + 4, 0); RET(c, 0); }
IMP(_pthread_mutexattr_destroy) { RET(c, 0); }
IMP(_pthread_mutexattr_settype) { ST32(ARG(c, 0) + 4, ARG(c, 1)); RET(c, 0); }
IMP(_pthread_mutex_init) {
    uint32_t m = ARG(c, 0), at = ARG(c, 1);
    int recursive = at && LD32(at + 4) == 2;     /* PTHREAD_MUTEX_RECURSIVE on Darwin is 2 */
    ST32(m, 0x4d555458);
    pthread_mutex_lock(&map_lock);
    uint64_t v;
    if (hmap_get(&mutexes, m, &v)) { pthread_mutex_destroy((pthread_mutex_t *)(uintptr_t)v); free((void *)(uintptr_t)v); hmap_del(&mutexes, m); }
    pthread_mutex_unlock(&map_lock);
    mutex_of(m, recursive);
    RET(c, 0);
}
IMP(_pthread_mutex_destroy) { RET(c, 0); }
IMP(_pthread_mutex_lock) { RET(c, (uint32_t)pthread_mutex_lock(mutex_of(ARG(c, 0), 0))); }
IMP(_pthread_mutex_trylock) { int r = pthread_mutex_trylock(mutex_of(ARG(c, 0), 0)); RET(c, r ? 16 : 0); }
IMP(_pthread_mutex_unlock) { RET(c, (uint32_t)pthread_mutex_unlock(mutex_of(ARG(c, 0), 0))); }

static pthread_cond_t *cond_of(uint32_t g) {
    uint64_t v;
    pthread_mutex_lock(&map_lock);
    if (!hmap_get(&conds, g, &v)) {
        pthread_cond_t *cv = malloc(sizeof *cv); pthread_cond_init(cv, NULL);
        hmap_put(&conds, g, (uint64_t)(uintptr_t)cv); v = (uint64_t)(uintptr_t)cv;
    }
    pthread_mutex_unlock(&map_lock);
    return (pthread_cond_t *)(uintptr_t)v;
}
IMP(_pthread_cond_init) { cond_of(ARG(c, 0)); RET(c, 0); }
IMP(_pthread_cond_signal) { RET(c, (uint32_t)pthread_cond_signal(cond_of(ARG(c, 0)))); }
IMP(_pthread_cond_wait) { RET(c, (uint32_t)pthread_cond_wait(cond_of(ARG(c, 0)), mutex_of(ARG(c, 1), 0))); }

/* threads */
typedef struct { uint32_t fn, arg; CPU *cpu; } Start;
static void *thread_main(void *p) {
    Start s = *(Start *)p; free(p);
    current_cpu = s.cpu;
    call_guest4(s.cpu, s.fn, s.arg, 0, 0, 0);
    return NULL;
}
IMP(_pthread_create) {
    Start *s = malloc(sizeof *s);
    s->fn = ARG(c, 2); s->arg = ARG(c, 3); s->cpu = cpu_new();
    pthread_t t;
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 8 << 20);
    int r = pthread_create(&t, &at, thread_main, s);
    pthread_detach(t);
    if (ARG(c, 0)) ST32(ARG(c, 0), (uint32_t)(uintptr_t)s->cpu & 0x7fffffff);
    rt_log("[thread] started %08x", s->fn);
    RET(c, (uint32_t)r);
}
IMP(_pthread_self) { RET(c, (uint32_t)(uintptr_t)current_cpu & 0x7fffffff); }

/* thread-specific data */
static uint32_t nkeys;
static __thread uint32_t tls[128];
IMP(_pthread_key_create) { ST32(ARG(c, 0), nkeys++); RET(c, 0); }
IMP(_pthread_getspecific) { uint32_t k = ARG(c, 0); RET(c, k < 128 ? tls[k] : 0); }
IMP(_pthread_setspecific) { uint32_t k = ARG(c, 0); if (k < 128) tls[k] = ARG(c, 1); RET(c, 0); }
static pthread_mutex_t once_lock = PTHREAD_MUTEX_INITIALIZER;
IMP(_pthread_once) {
    uint32_t o = ARG(c, 0), fn = ARG(c, 1);
    pthread_mutex_lock(&once_lock);
    int run = LD32(o + 4) == 0;
    if (run) ST32(o + 4, 1);
    pthread_mutex_unlock(&once_lock);
    if (run) call_guest4(c, fn, 0, 0, 0, 0);
    RET(c, 0);
}

/* ------------------------------------------------------------------ SjLj exception registration */
static __thread uint32_t sjlj_top;
IMP(__Unwind_SjLj_Register) { ST32(ARG(c, 0), sjlj_top); sjlj_top = ARG(c, 0); }
IMP(__Unwind_SjLj_Unregister) { sjlj_top = LD32(ARG(c, 0)); }
IMP(__Unwind_SjLj_RaiseException) { rt_fatal(c, "a C++ exception was thrown (from %08x); not supported yet", c->r[14]); }
IMP(__Unwind_SjLj_Resume) { rt_fatal(c, "_Unwind_SjLj_Resume"); }
IMP(__Unwind_SjLj_Resume_or_Rethrow) { rt_fatal(c, "_Unwind_SjLj_Resume_or_Rethrow"); }
IMP(__Unwind_DeleteException) { (void)c; }
