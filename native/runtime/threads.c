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
    if (ARG(c, 1) && LD32(ARG(c, 1) + 4) > (8u << 20)) pthread_attr_setstacksize(&at, LD32(ARG(c, 1) + 4));
    int r = pthread_create(&t, &at, thread_main, s);
    void thread_note(uint32_t id, pthread_t t);
    if (ARG(c, 1) && LD32(ARG(c, 1) + 8) == 2) pthread_detach(t);   /* PTHREAD_CREATE_DETACHED */
    else thread_note((uint32_t)(uintptr_t)s->cpu & 0x7fffffff, t);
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

/* ------------------------------------------------------------------ more of pthreads (Battlefield) */
#include <semaphore.h>
#include <sched.h>
#include <time.h>
/* attributes are kept in the guest's pthread_attr_t: +4 stack size, +8 detached */
IMP(_pthread_attr_init) { uint32_t a = ARG(c, 0); ST32(a, 0x54484441); ST32(a + 4, 0); ST32(a + 8, 0); RET(c, 0); }
IMP(_pthread_attr_destroy) { RET(c, 0); }
IMP(_pthread_attr_setstacksize) { ST32(ARG(c, 0) + 4, ARG(c, 1)); RET(c, 0); }
IMP(_pthread_attr_setstack) { ST32(ARG(c, 0) + 4, ARG(c, 2)); RET(c, 0); }
IMP(_pthread_attr_setdetachstate) { ST32(ARG(c, 0) + 8, ARG(c, 1)); RET(c, 0); }
IMP(_pthread_attr_setschedparam) { RET(c, 0); }
IMP(_pthread_getschedparam) { if (ARG(c, 1)) ST32(ARG(c, 1), 1); if (ARG(c, 2)) ST32(ARG(c, 2), 31); RET(c, 0); }
IMP(_pthread_setschedparam) { RET(c, 0); }
IMP(_pthread_setcancelstate) { if (ARG(c, 1)) ST32(ARG(c, 1), 1); RET(c, 0); }
IMP(_pthread_key_delete) { RET(c, 0); }
IMP(_pthread_kill) { RET(c, 0); }
IMP(_pthread_get_stackaddr_np) { RET(c, c->r[13] | 0xfffff); }
IMP(_pthread_exit) { pthread_exit(NULL); }
IMP(_sched_yield) { sched_yield(); RET(c, 0); }
IMP(_sched_get_priority_max) { RET(c, 63); }
IMP(_sched_get_priority_min) { RET(c, 15); }
IMP(_pthread_mutexattr_setpshared) { RET(c, 0); }
IMP(_pthread_condattr_init) { RET(c, 0); }
IMP(_pthread_condattr_destroy) { RET(c, 0); }
IMP(_pthread_condattr_setpshared) { RET(c, 0); }
IMP(_pthread_cond_destroy) { RET(c, 0); }
IMP(_pthread_cond_broadcast) { RET(c, (uint32_t)pthread_cond_broadcast(cond_of(ARG(c, 0)))); }
IMP(_pthread_cond_timedwait) {   /* an absolute time; ETIMEDOUT is 60 on Darwin */
    uint32_t t = ARG(c, 2);
    struct timespec ts = {(time_t)LD32(t), (long)LD32(t + 4)};
    int r = pthread_cond_timedwait(cond_of(ARG(c, 0)), mutex_of(ARG(c, 1), 0), &ts);
    RET(c, r == ETIMEDOUT ? 60 : (uint32_t)r);
}
/* joining: a guest thread id is its CPU; the host thread is found from it */
static struct { uint32_t id; pthread_t t; } joinable[256];
static pthread_mutex_t join_lock = PTHREAD_MUTEX_INITIALIZER;
void thread_note(uint32_t id, pthread_t t) {
    pthread_mutex_lock(&join_lock);
    for (int i = 0; i < 256; i++) if (!joinable[i].id) { joinable[i].id = id; joinable[i].t = t; break; }
    pthread_mutex_unlock(&join_lock);
}
IMP(_pthread_join) {
    uint32_t id = ARG(c, 0); pthread_t t = 0; int found = 0;
    pthread_mutex_lock(&join_lock);
    for (int i = 0; i < 256; i++) if (joinable[i].id == id) { t = joinable[i].t; joinable[i].id = 0; found = 1; break; }
    pthread_mutex_unlock(&join_lock);
    if (ARG(c, 1)) ST32(ARG(c, 1), 0);
    RET(c, found ? (uint32_t)pthread_join(t, NULL) : 3);   /* ESRCH */
}

/* Mach semaphores: semaphore_create(task, &sem, policy, value); a semaphore is a small number */
static sem_t *sems[256];
static pthread_mutex_t sem_lock = PTHREAD_MUTEX_INITIALIZER;
static sem_t *sem_of(uint32_t s) { return s >= 1 && s <= 256 ? sems[s - 1] : NULL; }
IMP(_semaphore_create) {
    pthread_mutex_lock(&sem_lock);
    uint32_t id = 0;
    for (int i = 0; i < 256; i++) if (!sems[i]) { sems[i] = malloc(sizeof(sem_t)); sem_init(sems[i], 0, ARG(c, 3)); id = (uint32_t)i + 1; break; }
    pthread_mutex_unlock(&sem_lock);
    ST32(ARG(c, 1), id);
    RET(c, id ? 0 : 3);
}
IMP(_semaphore_destroy) {
    uint32_t s = ARG(c, 1);
    pthread_mutex_lock(&sem_lock);
    if (sem_of(s)) { sem_destroy(sems[s - 1]); free(sems[s - 1]); sems[s - 1] = NULL; }
    pthread_mutex_unlock(&sem_lock);
    RET(c, 0);
}
IMP(_semaphore_signal) { sem_t *s = sem_of(ARG(c, 0)); if (s) sem_post(s); RET(c, 0); }
IMP(_semaphore_wait) { sem_t *s = sem_of(ARG(c, 0)); if (s) while (sem_wait(s) && errno == EINTR) {} RET(c, 0); }
IMP(_semaphore_timedwait) {   /* a relative time {sec, nsec}; KERN_OPERATION_TIMED_OUT is 49 */
    sem_t *s = sem_of(ARG(c, 0)); if (!s) { RET(c, 0); return; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)ARG(c, 1); ts.tv_nsec += (long)ARG(c, 2);
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    int r; while ((r = sem_timedwait(s, &ts)) && errno == EINTR) {}
    RET(c, r ? 49 : 0);
}

/* atomics */
IMP(_OSAtomicAdd32) { RET(c, __atomic_add_fetch((uint32_t *)PTR(ARG(c, 1)), ARG(c, 0), __ATOMIC_SEQ_CST)); }
IMP(_OSAtomicAdd32Barrier) { RET(c, __atomic_add_fetch((uint32_t *)PTR(ARG(c, 1)), ARG(c, 0), __ATOMIC_SEQ_CST)); }
IMP(_OSAtomicCompareAndSwap32) {
    uint32_t expected = ARG(c, 0);
    RET(c, __atomic_compare_exchange_n((uint32_t *)PTR(ARG(c, 2)), &expected, ARG(c, 1), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

/* C++ function-local statics: the guard's first byte says "done"; one lock for all of them */
static pthread_mutex_t guard_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread int guards_held;
IMP(___cxa_guard_acquire) {
    uint32_t g = ARG(c, 0);
    if (M[g]) { RET(c, 0); return; }
    if (!guards_held++) pthread_mutex_lock(&guard_lock);
    if (M[g]) { if (!--guards_held) pthread_mutex_unlock(&guard_lock); RET(c, 0); return; }
    RET(c, 1);
}
IMP(___cxa_guard_release) { M[ARG(c, 0)] = 1; if (guards_held && !--guards_held) pthread_mutex_unlock(&guard_lock); }
IMP(___cxa_guard_abort) { if (guards_held && !--guards_held) pthread_mutex_unlock(&guard_lock); }

/* libstdc++'s std::string: the object holds a pointer to the characters, with the length 12 bytes before */
IMP(__ZNKSs4sizeEv) { RET(c, LD32(LD32(ARG(c, 0)) - 12)); }
IMP(__ZNKSsixEm) { RET(c, LD32(ARG(c, 0)) + ARG(c, 1)); }
