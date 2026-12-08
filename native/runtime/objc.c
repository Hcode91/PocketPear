/* A small Objective-C 2 runtime over guest memory. The game's own classes are used as the
 * compiler laid them out; Apple's classes are built here, with methods that are native C. */
#include "rt.h"
#include "objc.h"
#include <stdarg.h>

/* ------------------------------------------------------------------ a u32 -> u64 hash map */
void hmap_put(HMap *h, uint64_t k, uint64_t v) {
    if ((h->count + 1) * 2 > h->cap) {
        uint32_t ncap = h->cap ? h->cap * 2 : 1024;
        uint64_t *nk = calloc(ncap, 8), *nv = calloc(ncap, 8);
        for (uint32_t i = 0; i < h->cap; i++) if (h->keys[i]) {
            uint32_t j = (uint32_t)(h->keys[i] * 0x9E3779B97F4A7C15ull >> 40) & (ncap - 1);
            while (nk[j]) j = (j + 1) & (ncap - 1);
            nk[j] = h->keys[i]; nv[j] = h->vals[i];
        }
        free(h->keys); free(h->vals);
        h->keys = nk; h->vals = nv; h->cap = ncap;
    }
    uint32_t j = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 40) & (h->cap - 1);
    while (h->keys[j] && h->keys[j] != k) j = (j + 1) & (h->cap - 1);
    if (!h->keys[j]) h->count++;
    h->keys[j] = k; h->vals[j] = v;
}
int hmap_get(HMap *h, uint64_t k, uint64_t *v) {
    if (!h->cap) return 0;
    uint32_t j = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 40) & (h->cap - 1);
    while (h->keys[j]) {
        if (h->keys[j] == k) { if (v) *v = h->vals[j]; return 1; }
        j = (j + 1) & (h->cap - 1);
    }
    return 0;
}
void hmap_del(HMap *h, uint64_t k) {
    /* tombstone-free deletion for linear probing */
    if (!h->cap) return;
    uint32_t j = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 40) & (h->cap - 1);
    while (h->keys[j] && h->keys[j] != k) j = (j + 1) & (h->cap - 1);
    if (!h->keys[j]) return;
    h->keys[j] = 0; h->count--;
    for (uint32_t i = (j + 1) & (h->cap - 1); h->keys[i]; i = (i + 1) & (h->cap - 1)) {
        uint64_t kk = h->keys[i], vv = h->vals[i];
        h->keys[i] = 0; h->count--;
        hmap_put(h, kk, vv);
    }
}

static pthread_mutex_t objc_lock = PTHREAD_MUTEX_INITIALIZER;

/* ------------------------------------------------------------------ selectors */
typedef struct { char *name; uint32_t sel; } SelEnt;
static SelEnt *sels; static uint32_t nsels, capsels;
static HMap sel_by_hash;     /* hash(name) -> index+1 (chained by probing over names) */

static uint64_t strhash(const char *s) {
    uint64_t h = 1469598103934665603ull;
    while (*s) h = (h ^ (uint8_t)*s++) * 1099511628211ull;
    return h ? h : 1;
}

uint32_t objc_sel(const char *name) {
    uint64_t h = strhash(name), v;
    pthread_mutex_lock(&objc_lock);
    for (uint64_t k = h;; k = k * 31 + 7) {
        if (!k) k = 1;
        if (!hmap_get(&sel_by_hash, k, &v)) {
            if (nsels == capsels) { capsels = capsels ? capsels * 2 : 512; sels = realloc(sels, capsels * sizeof *sels); }
            uint32_t g = gstrdup(name);
            sels[nsels] = (SelEnt){strdup(name), g};
            hmap_put(&sel_by_hash, k, ++nsels);
            pthread_mutex_unlock(&objc_lock);
            return g;
        }
        if (!strcmp(sels[v - 1].name, name)) { pthread_mutex_unlock(&objc_lock); return sels[v - 1].sel; }
    }
}

const char *sel_name(uint32_t sel) { return sel ? STR(sel) : "(null)"; }

/* ------------------------------------------------------------------ classes */
#define CLS_ISA 0
#define CLS_SUPER 4
#define CLS_CACHE 8
#define CLS_VTABLE 12
#define CLS_DATA 16
#define RO_FLAGS 0
#define RO_INSTSTART 4
#define RO_INSTSIZE 8
#define RO_NAME 16
#define RO_METHODS 20
#define RO_IVARS 28

static HMap class_by_name;      /* hash(name) -> class address (names are unique) */
static HMap method_cache;       /* (cls << 32 | sel) -> imp */
static uint32_t empty_word;

uint32_t class_ro(uint32_t cls) { return LD32(cls + CLS_DATA) & ~3u; }
const char *class_name(uint32_t cls) { return cls ? STR(LD32(class_ro(cls) + RO_NAME)) : "nil"; }
uint32_t class_super(uint32_t cls) { return LD32(cls + CLS_SUPER); }
int class_is_meta(uint32_t cls) { return LD32(class_ro(cls) + RO_FLAGS) & 1; }
uint32_t object_class(uint32_t obj) { return obj ? LD32(obj) : 0; }

uint32_t objc_class(const char *name) {
    uint64_t v;
    return hmap_get(&class_by_name, strhash(name), &v) ? (uint32_t)v : 0;
}

static void register_class(uint32_t cls) {
    hmap_put(&class_by_name, strhash(class_name(cls)), cls);
}

/* a native class: guest class_t + class_ro_t + metaclass, method lists grown as methods are added */
typedef struct NClass {
    uint32_t cls, meta;
    uint32_t imethods, cmethods;    /* guest method lists */
    uint32_t icap, ccap;
} NClass;
static NClass nclasses[1024];
static int nnclasses;

static uint32_t make_ro(const char *name, uint32_t flags, uint32_t size) {
    uint32_t ro = gcalloc(1, 40);
    ST32(ro + RO_FLAGS, flags);
    ST32(ro + RO_INSTSTART, size);
    ST32(ro + RO_INSTSIZE, size);
    ST32(ro + RO_NAME, gstrdup(name));
    return ro;
}

NClass *native_class(const char *name, const char *super, uint32_t instance_size) {
    for (int k = 0; k < nnclasses; k++)        /* already made: more methods for it */
        if (!strcmp(class_name(nclasses[k].cls), name)) return &nclasses[k];
    if (nnclasses == 1024) rt_fatal(NULL, "too many native classes");
    NClass *n = &nclasses[nnclasses++];
    uint32_t sup = super ? objc_class(super) : 0;
    if (super && !sup) rt_fatal(NULL, "native class %s: no superclass %s", name, super);
    if (sup) {
        uint32_t ss = LD32(class_ro(sup) + RO_INSTSIZE);
        if (instance_size < ss) instance_size = ss;
    }
    n->cls = gcalloc(1, 20);
    n->meta = gcalloc(1, 20);
    ST32(n->cls + CLS_DATA, make_ro(name, 0, instance_size));
    ST32(n->meta + CLS_DATA, make_ro(name, 1, 20));
    ST32(n->cls + CLS_CACHE, GADDR(&M[empty_word]));
    ST32(n->meta + CLS_CACHE, empty_word);
    ST32(n->cls + CLS_ISA, n->meta);
    ST32(n->cls + CLS_SUPER, sup);
    if (sup) {
        ST32(n->meta + CLS_SUPER, LD32(sup + CLS_ISA));
        ST32(n->meta + CLS_ISA, LD32(LD32(sup + CLS_ISA) + CLS_ISA));   /* root metaclass */
    } else {
        ST32(n->meta + CLS_SUPER, n->cls);       /* root: metaclass inherits from the class */
        ST32(n->meta + CLS_ISA, n->meta);
    }
    register_class(n->cls);
    return n;
}

static void add_method_to(uint32_t *list, uint32_t *cap, uint32_t ro, uint32_t sel, uint32_t imp) {
    if (!*list) {
        *cap = 32;
        *list = gcalloc(1, 8 + 12 * *cap);
        ST32(*list, 12);
        ST32(ro + RO_METHODS, *list);
    }
    uint32_t n = LD32(*list + 4);
    if (n == *cap) {
        uint32_t nl = gcalloc(1, 8 + 12 * *cap * 2);
        memcpy(M + nl, M + *list, 8 + 12 * n);
        *list = nl; *cap *= 2;
        ST32(ro + RO_METHODS, nl);
    }
    uint32_t m = *list + 8 + 12 * n;
    ST32(m, sel); ST32(m + 4, 0); ST32(m + 8, imp);
    ST32(*list + 4, n + 1);
}

void native_method(NClass *n, const char *sel, GuestFn fn) {
    uint32_t imp = native_address(fn, sel);
    if (sel[0] == '+')
        add_method_to(&n->cmethods, &n->ccap, class_ro(n->meta), objc_sel(sel + 1), imp);
    else
        add_method_to(&n->imethods, &n->icap, class_ro(n->cls), objc_sel(sel[0] == '-' ? sel + 1 : sel), imp);
}

uint32_t native_class_addr(NClass *n) { return n->cls; }

static uint32_t find_in_class(uint32_t cls, uint32_t sel) {
    uint32_t ml = LD32(class_ro(cls) + RO_METHODS);
    if (!ml) return 0;
    uint32_t es = LD32(ml) & ~3u, n = LD32(ml + 4);
    if (es < 12) es = 12;
    /* search from the end: methods added later (categories, overrides) win */
    for (uint32_t i = n; i-- > 0;) {
        uint32_t m = ml + 8 + es * i;
        if (LD32(m) == sel) return LD32(m + 8);
    }
    return 0;
}

uint32_t lookup_imp(uint32_t cls, uint32_t sel) {
    uint64_t key = (uint64_t)cls << 32 | sel, v;
    if (hmap_get(&method_cache, key, &v)) return (uint32_t)v;
    uint32_t imp = 0;
    for (uint32_t k = cls; k && !imp; k = class_super(k)) imp = find_in_class(k, sel);
    pthread_mutex_lock(&objc_lock);
    hmap_put(&method_cache, key, imp);
    pthread_mutex_unlock(&objc_lock);
    return imp;
}

int responds(uint32_t obj, uint32_t sel) { return obj && lookup_imp(object_class(obj), sel) != 0; }

/* ------------------------------------------------------------------ messaging */
static void forward_fail(CPU *c, uint32_t self, uint32_t sel) {
    uint32_t cls = object_class(self);
    rt_log("[objc] -[%s%s %s] not implemented (lr=%08x); returning 0",
           class_is_meta(cls) ? "+" : "", class_name(cls), sel_name(sel), c->r[14]);
    c->r[0] = 0; c->r[1] = 0;
}

void IMP__objc_msgSend(CPU *c) {
    uint32_t self = c->r[0], sel = c->r[1];
    if (!self) { c->r[0] = 0; c->r[1] = 0; return; }
    uint32_t imp = lookup_imp(object_class(self), sel);
    if (!imp) { forward_fail(c, self, sel); return; }
    dispatch(c, imp);
}

void IMP__objc_msgSend_stret(CPU *c) {
    uint32_t self = c->r[1], sel = c->r[2];
    if (!self) { return; }
    uint32_t imp = lookup_imp(object_class(self), sel);
    if (!imp) { rt_log("[objc] stret %s not implemented", sel_name(sel)); return; }
    dispatch(c, imp);
}

void IMP__objc_msgSendSuper2(CPU *c) {
    uint32_t sup = c->r[0];
    uint32_t self = LD32(sup), cls = LD32(sup + 4), sel = c->r[1];
    c->r[0] = self;
    uint32_t imp = lookup_imp(class_super(cls), sel);
    if (!imp) { forward_fail(c, self, sel); return; }
    dispatch(c, imp);
}

/* synthesized property accessors: (self, _cmd, ivar offset, value, atomic, copy) */
void IMP__objc_setProperty(CPU *c) {
    uint32_t self = c->r[0], off = c->r[2], value = c->r[3], copy = ARG(c, 5);
    if (!self) return;
    uint32_t nv = value;
    if (value) nv = copy ? objc_send(c, value, objc_sel(copy == 2 ? "mutableCopy" : "copy"), 0)
                         : objc_send(c, value, objc_sel("retain"), 0);
    uint32_t old = LD32(self + off);
    ST32(self + off, nv);
    if (old) objc_send(c, old, objc_sel("release"), 0);
}
void IMP__objc_getProperty(CPU *c) { c->r[0] = c->r[0] ? LD32(c->r[0] + c->r[2]) : 0; }

void IMP__objc_enumerationMutation(CPU *c) { rt_log("[objc] mutation during enumeration"); (void)c; }

/* sends a message from native code; arguments are 32-bit words after self and sel */
uint32_t objc_send(CPU *c, uint32_t self, uint32_t sel, int nargs, ...) {
    if (!self) return 0;
    uint32_t imp = lookup_imp(object_class(self), sel);
    if (!imp) { forward_fail(c, self, sel); return 0; }
    uint32_t save[4] = {c->r[0], c->r[1], c->r[2], c->r[3]};
    uint32_t sp = c->r[13];
    va_list ap; va_start(ap, nargs);
    uint32_t a[12];
    for (int i = 0; i < nargs && i < 12; i++) a[i] = va_arg(ap, uint32_t);
    va_end(ap);
    c->r[0] = self; c->r[1] = sel;
    for (int i = 0; i < nargs && i < 2; i++) c->r[2 + i] = a[i];
    if (nargs > 2) {
        uint32_t extra = (uint32_t)(nargs - 2);
        c->r[13] = (sp - 4 * extra) & ~7u;
        for (uint32_t i = 0; i < extra; i++) ST32(c->r[13] + 4 * i, a[2 + i]);
    }
    call_guest(c, imp);
    uint32_t r = c->r[0];
    c->r[13] = sp;
    c->r[1] = save[1]; c->r[2] = save[2]; c->r[3] = save[3];
    (void)save[0];
    return r;
}

/* ------------------------------------------------------------------ objects */
static HMap refcounts;     /* obj -> extra retains */
static HMap natives_of;    /* obj -> host pointer of its native state */

uint32_t class_instance_size(uint32_t cls) { return LD32(class_ro(cls) + RO_INSTSIZE); }

uint32_t objc_alloc(uint32_t cls) {
    uint32_t size = class_instance_size(cls);
    if (size < 4) size = 4;
    uint32_t o = gcalloc(1, size);
    ST32(o, cls);
    return o;
}

void obj_retain(uint32_t o) {
    if (!o) return;
    uint64_t v = 0;
    pthread_mutex_lock(&objc_lock);
    hmap_get(&refcounts, o, &v);
    hmap_put(&refcounts, o, v + 1);
    pthread_mutex_unlock(&objc_lock);
}
int obj_release(uint32_t o) {     /* returns 1 when the object should be deallocated */
    uint64_t v = 0;
    pthread_mutex_lock(&objc_lock);
    int had = hmap_get(&refcounts, o, &v);
    if (had && v > 0) {
        if (v == 1) hmap_del(&refcounts, o); else hmap_put(&refcounts, o, v - 1);
        pthread_mutex_unlock(&objc_lock);
        return 0;
    }
    pthread_mutex_unlock(&objc_lock);
    return 1;
}
uint32_t obj_retain_count(uint32_t o) { uint64_t v = 0; hmap_get(&refcounts, o, &v); return (uint32_t)v + 1; }

void *native_state(uint32_t o) { uint64_t v; return hmap_get(&natives_of, o, &v) ? (void *)(uintptr_t)v : NULL; }
void set_native_state(uint32_t o, void *p) {
    pthread_mutex_lock(&objc_lock);
    if (p) hmap_put(&natives_of, o, (uint64_t)(uintptr_t)p); else hmap_del(&natives_of, o);
    pthread_mutex_unlock(&objc_lock);
}

int is_kind_of(uint32_t o, uint32_t cls) {
    for (uint32_t k = object_class(o); k; k = class_super(k)) if (k == cls) return 1;
    return 0;
}

/* ------------------------------------------------------------------ the game's classes */
void objc_load_image(void) {
    const ImageSection *s;
    /* selector references: one address per name */
    if ((s = image_section("__DATA", "__objc_selrefs")))
        for (uint32_t a = s->addr; a < s->addr + s->size; a += 4)
            ST32(a, objc_sel(STR(LD32(a))));
    s = image_section("__DATA", "__objc_classlist");
    if (!s) return;
    for (uint32_t a = s->addr; a < s->addr + s->size; a += 4) {
        uint32_t cls = LD32(a);
        for (int meta = 0; meta < 2; meta++) {
            uint32_t k = meta ? LD32(cls) : cls;
            uint32_t ro = class_ro(k);
            uint32_t ml = LD32(ro + RO_METHODS);
            if (ml) {
                uint32_t es = LD32(ml) & ~3u, n = LD32(ml + 4);
                for (uint32_t i = 0; i < n; i++) {
                    uint32_t m = ml + 8 + es * i;
                    ST32(m, objc_sel(STR(LD32(m))));
                }
            }
            /* ivars: slide when the native superclass is bigger than the compiler thought */
            uint32_t sup = class_super(k);
            if (!meta && sup) {
                uint32_t start = LD32(ro + RO_INSTSTART), ssize = class_instance_size(sup);
                if (ssize > start) {
                    uint32_t delta = ((ssize - start) + 7) & ~7u;
                    uint32_t il = LD32(ro + RO_IVARS);
                    if (il) {
                        uint32_t es = LD32(il), n = LD32(il + 4);
                        for (uint32_t i = 0; i < n; i++) {
                            uint32_t off = LD32(il + 8 + es * i);
                            if (off) ST32(off, LD32(off) + delta);
                        }
                    }
                    ST32(ro + RO_INSTSTART, start + delta);
                    ST32(ro + RO_INSTSIZE, LD32(ro + RO_INSTSIZE) + delta);
                    rt_log("[objc] %s ivars slid by %u", class_name(k), delta);
                }
            }
            if (!LD32(k + CLS_CACHE)) ST32(k + CLS_CACHE, empty_word);
        }
        register_class(cls);
    }
    if ((s = image_section("__DATA", "__objc_superrefs"))) { /* already absolute */ }
}

void objc_runtime_init(void) {
    empty_word = gcalloc(1, 16);
}

uint32_t objc_empty_word(void) { return empty_word; }
