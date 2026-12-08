#define _GNU_SOURCE
/* Guest memory, loading the image, dispatch of indirect calls, the guest heap. */
#include "objc.h"
#include <sys/mman.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

uint8_t *M;
const GameTables *G;
CPU *main_cpu_for_trace;
__thread CPU *current_cpu;

#ifdef __ANDROID__
#include <android/log.h>
#endif
/* On the phone the log also goes to the app's run log, which its Help screen shows and copies. */
FILE *rt_log_file;
static void log_to_file(const char *prefix, const char *fmt, va_list ap) {
    if (!rt_log_file) return;
    fputs(prefix, rt_log_file); vfprintf(rt_log_file, fmt, ap); fputc('\n', rt_log_file); fflush(rt_log_file);
}

void rt_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
#ifdef __ANDROID__
    va_list again; va_copy(again, ap); log_to_file("", fmt, again); va_end(again);
    __android_log_vprint(ANDROID_LOG_INFO, "PocketPearNative", fmt, ap);
#else
    vfprintf(stderr, fmt, ap); fputc('\n', stderr);
#endif
    va_end(ap);
}

const char *guest_symbol(uint32_t a, uint32_t *off) {
    unsigned lo = 0, hi = G->function_count;
    while (lo < hi) { unsigned mid = (lo + hi) / 2; if (G->functions[mid].addr <= a) lo = mid + 1; else hi = mid; }
    if (!lo) { if (off) *off = a; return "?"; }
    if (off) *off = a - G->functions[lo - 1].addr;
    return G->function_names[lo - 1];
}
static void print_stack(CPU *c) {
    /* return addresses found on the guest stack: a rough backtrace */
    uint32_t off; int shown = 0;
    rt_log("  lr %08x %s+%x", c->r[14], guest_symbol(c->r[14], &off), off);
    for (uint32_t sp = c->r[13]; sp < c->r[13] + 1024 && shown < 16; sp += 4) {
        uint32_t v = LD32(sp);
        if (v > 0x2000 && v < 0x2e8000 && (v & 3) == 0) {
            const char *n = guest_symbol(v, &off);
            if (off) { rt_log("  [sp+%x] %08x %s+%x", sp - c->r[13], v, n, off); shown++; }
        }
    }
}

void rt_fatal(CPU *c, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
#ifdef __ANDROID__
    va_list again; va_copy(again, ap); log_to_file("FATAL: ", fmt, again); va_end(again);
    __android_log_vprint(ANDROID_LOG_ERROR, "PocketPearNative", fmt, ap);
#else
    fprintf(stderr, "FATAL: "); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
#endif
    va_end(ap);
    if (c) {
        for (int i = 0; i < 16; i += 4) rt_log("r%d=%08x r%d=%08x r%d=%08x r%d=%08x", i, c->r[i], i + 1, c->r[i + 1], i + 2, c->r[i + 2], i + 3, c->r[i + 3]);
        print_stack(c);
    }
    abort();
}

/* ------------------------------------------------------------------ native addresses */
typedef struct { GuestFn fn; const char *name; } Native;
static Native natives[8192];
static unsigned native_count;
static pthread_mutex_t native_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t native_address(GuestFn fn, const char *name) {
    pthread_mutex_lock(&native_lock);
    for (unsigned i = 0; i < native_count; i++)
        if (natives[i].fn == fn) { pthread_mutex_unlock(&native_lock); return NATIVE_BASE + 8 * i; }
    if (native_count == 8192) rt_fatal(NULL, "too many native functions");
    natives[native_count] = (Native){fn, name};
    uint32_t a = NATIVE_BASE + 8 * native_count++;
    pthread_mutex_unlock(&native_lock);
    return a;
}

void missing_import(CPU *c, const char *name) {
    rt_fatal(c, "import %s is not implemented (called from %08x)", name, c->r[14]);
}

static void missing_data(CPU *c) { rt_fatal(c, "called an imported data symbol"); }

/* ------------------------------------------------------------------ dispatch */
void dispatch(CPU *c, uint32_t t) {
    t &= ~1u;
    if (t >= NATIVE_BASE) {
        uint32_t k = (t - NATIVE_BASE) / 8;
        if (k < native_count) { natives[k].fn(c); return; }
        rt_fatal(c, "call to a bad native address %08x", t);
    }
    unsigned lo = 0, hi = G->function_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (G->functions[mid].addr < t) lo = mid + 1; else hi = mid;
    }
    if (lo < G->function_count && G->functions[lo].addr == t) { G->functions[lo].fn(c); return; }
    rt_fatal(c, "call to %08x, which is not the start of a function (lr=%08x)", t, c->r[14]);
}

void trap(CPU *c, uint32_t at) {
    rt_fatal(c, "untranslated instruction at %08x", at);
}

#define RETURN_MAGIC 0xFFFFFFF0u

void call_guest(CPU *c, uint32_t fn) {
    uint32_t lr = c->r[14];
    c->r[14] = RETURN_MAGIC;
    dispatch(c, fn);
    c->r[14] = lr;
}

uint32_t call_guest4(CPU *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    c->r[0] = a0; c->r[1] = a1; c->r[2] = a2; c->r[3] = a3;
    call_guest(c, fn);
    return c->r[0];
}

static uint32_t next_stack = STACK_BASE;
static pthread_mutex_t stack_lock = PTHREAD_MUTEX_INITIALIZER;

CPU *cpu_new(void) {
    CPU *c = calloc(1, sizeof *c);
    pthread_mutex_lock(&stack_lock);
    next_stack += STACK_SIZE + 0x10000;          /* a gap between stacks */
    c->r[13] = next_stack - 16;
    pthread_mutex_unlock(&stack_lock);
    c->fpscr = 0;
    return c;
}

/* ------------------------------------------------------------------ heap
 * Blocks have an 8-byte header (size, magic). Small sizes come from per-class free lists,
 * large ones from a first-fit list; fresh memory is bump-allocated. */
#define NCLASS 256                      /* classes of 16 bytes, up to 4 KB */
static uint32_t free_small[NCLASS];
static uint32_t free_large;              /* singly linked by the word after the header */
static uint32_t heap_top = HEAP_BASE;
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
#define HDR 16u                          /* keeps 16-byte alignment */
#define MAGIC 0x6d656d21u

static uint32_t bump(uint32_t n) {
    uint32_t p = heap_top;
    heap_top += n;
    if (heap_top > HEAP_LIMIT) rt_fatal(NULL, "guest heap exhausted");
    return p;
}

uint32_t gmalloc(uint32_t size) {
    uint32_t need = (size + 15) & ~15u;
    if (need == 0) need = 16;
    pthread_mutex_lock(&heap_lock);
    uint32_t b = 0;
    if (need / 16 <= NCLASS) {
        uint32_t k = need / 16 - 1;
        if (free_small[k]) { b = free_small[k]; free_small[k] = LD32(b + HDR); }
    } else {
        uint32_t *prev = &free_large;
        for (uint32_t p = free_large; p; p = LD32(p + HDR)) {
            uint32_t sz = LD32(p);
            if (sz >= need && sz <= need + need / 2) {
                *prev = LD32(p + HDR);
                if (prev != &free_large) {}     /* written below */
                b = p; need = sz;
                break;
            }
            prev = (uint32_t *)(M + p + HDR);
        }
    }
    if (!b) b = bump(need + HDR);
    ST32(b, need);
    ST32(b + 4, MAGIC);
    pthread_mutex_unlock(&heap_lock);
    memset(M + b + HDR, 0, need);     /* games written for iOS lean on fresh memory being zero */
    return b + HDR;
}

uint32_t gsize(uint32_t p) { return p ? LD32(p - HDR) : 0; }

void gfree(uint32_t p) {
    if (!p) return;
    uint32_t b = p - HDR;
    if (LD32(b + 4) != MAGIC) {
        static int n; if (n++ < 4) { rt_log("free of a bad pointer %08x", p); if (current_cpu) print_stack(current_cpu); }
        return;
    }
    uint32_t sz = LD32(b);
    ST32(b + 4, 0);
    pthread_mutex_lock(&heap_lock);
    if (sz / 16 <= NCLASS) {
        uint32_t k = sz / 16 - 1;
        ST32(b + HDR, free_small[k]); free_small[k] = b;
    } else {
        ST32(b + HDR, free_large); free_large = b;
    }
    pthread_mutex_unlock(&heap_lock);
}

uint32_t gcalloc(uint32_t n, uint32_t size) {
    uint32_t p = gmalloc(n * size);
    memset(M + p, 0, n * size);
    return p;
}

uint32_t grealloc(uint32_t p, uint32_t size) {
    if (!p) return gmalloc(size);
    uint32_t old = gsize(p);
    if (size <= old) return p;
    uint32_t q = gmalloc(size);
    memcpy(M + q, M + p, old);
    gfree(p);
    return q;
}

uint32_t gstrdup(const char *s) {
    uint32_t n = (uint32_t)strlen(s) + 1, p = gmalloc(n);
    memcpy(M + p, s, n);
    return p;
}

/* ------------------------------------------------------------------ loading */
static const char *import_name_of(uint32_t slot) {
    for (unsigned i = 0; i < G->import_count; i++)
        if (G->imports[i].addr == slot) return G->imports[i].name;
    return NULL;
}

/* imported data symbols the game reads through a pointer */
typedef struct { const char *name; uint32_t addr; } DataSym;
static DataSym data_syms[1024];
static unsigned data_sym_count;

void rt_define_data(const char *name, uint32_t addr) {
    if (data_sym_count == 1024) rt_fatal(NULL, "too many data symbols");
    data_syms[data_sym_count++] = (DataSym){name, addr};
}

/* filled by the import table (imports.c): name -> native function */
GuestFn import_function(const char *name);

uint32_t objc_class(const char *name);
uint32_t import_address(const char *name) {
    /* Objective-C classes: the runtime's own */
    if (!strncmp(name, "_OBJC_CLASS_$_", 14) || !strncmp(name, "_OBJC_METACLASS_$_", 18)) {
        int meta = name[6] == 'M';
        uint32_t cls = objc_class(name + (meta ? 18 : 14));
        if (cls) return meta ? LD32(cls) : cls;
        /* a class the runtime doesn't have yet: an empty stand-in, so objects of it exist and each
         * method the game sends shows up as "not implemented" instead of the whole object being nil */
        const char *cn = name + (meta ? 18 : 14);
        size_t l = strlen(cn);
        int view = !strncmp(cn, "UI", 2) && ((l > 4 && !strcmp(cn + l - 4, "View")) || strstr(cn, "Button")
                   || strstr(cn, "Label") || strstr(cn, "Field") || strstr(cn, "Control"));
        int controller = !strncmp(cn, "UI", 2) && strstr(cn, "Controller");
        cls = native_class_addr(native_class(cn, view ? "UIView" : controller && objc_class("UIViewController") ? "UIViewController" : "NSObject", 64));
        rt_log("note: the game uses the class %s, which the runtime does not have: an empty stand-in", cn);
        return meta ? LD32(cls) : cls;
    }
    for (unsigned i = 0; i < data_sym_count; i++)
        if (!strcmp(data_syms[i].name, name)) return data_syms[i].addr;
    GuestFn fn = import_function(name);
    if (fn) return native_address(fn, name);
    for (unsigned i = 0; i < G->imp_count; i++)
        if (!strcmp(G->imp_names[i], name)) return native_address(G->imp[i], name);
    rt_log("note: import %s has no implementation", name);
    return native_address(missing_data, name);
}

void rt_define_data_symbols(void);   /* objc and libc data symbols */

#include <dlfcn.h>
/* points each of the game's imports at the runtime's IMP_<name>, where there is one */
static void bind_imports(void) {
    Dl_info info; void *self = NULL;
    if (dladdr((void *)dispatch, &info) && info.dli_fname) self = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    if (!self) self = dlopen(NULL, RTLD_NOW);
    unsigned bound = 0;
    for (unsigned i = 0; i < G->imp_count; i++) {
        char name[256] = "IMP_";
        size_t k = 4;
        for (const char *p = G->imp_names[i]; *p && k < sizeof name - 1; p++)
            name[k++] = (char)(((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) ? *p : '_');
        name[k] = 0;
        void *fn = self ? dlsym(self, name) : NULL;
        if (fn) { G->imp[i] = (GuestFn)fn; bound++; }
        else if (getenv("PPN_UNBOUND")) rt_log("unbound import %s", G->imp_names[i]);
    }
    rt_log("bound %u of %u imports", bound, G->imp_count);
}

void load_image(const char *exe) {
    bind_imports();
    M = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (M == MAP_FAILED) rt_fatal(NULL, "could not reserve guest memory");
    int fd = open(exe, O_RDONLY);
    if (fd < 0) rt_fatal(NULL, "cannot open %s", exe);
    struct stat st; fstat(fd, &st);
    uint8_t *file = malloc(st.st_size);
    if (read(fd, file, st.st_size) != st.st_size) rt_fatal(NULL, "cannot read %s", exe);
    close(fd);
    uint32_t base = 0;
    if (*(uint32_t *)file == 0xbebafecau) {          /* fat: the last slice, as the recompiler did */
        uint32_t n = __builtin_bswap32(((uint32_t *)file)[1]);
        uint32_t *a = (uint32_t *)(file + 8 + 20 * (n - 1));
        base = __builtin_bswap32(a[2]);
    }
    for (unsigned i = 0; i < G->segment_count; i++) {
        const ImageSegment *s = &G->segments[i];
        memcpy(M + s->vmaddr, file + base + s->fileoff, s->filesize);
    }
    free(file);
    rt_define_data_symbols();
    /* import pointers */
    for (unsigned i = 0; i < G->import_count; i++) {
        const ImportSlot *s = &G->imports[i];
        if (!s->is_stub) ST32(s->addr, import_address(s->name));
    }
    for (unsigned i = 0; i < G->extrel_count; i++) {
        const ImportRef *r = &G->extrels[i];
        ST32(r->addr, LD32(r->addr) + import_address(r->name));
    }
    for (unsigned i = 0; i < G->own_count; i++) {
        const OwnBinding *o = &G->own[i];
        ST32(o->addr, (o->add ? LD32(o->addr) : 0) + o->value);
    }
    (void)import_name_of;
}

const ImageSection *image_section(const char *seg, const char *name) {
    for (unsigned i = 0; i < G->section_count; i++)
        if (!strcmp(G->sections[i].name, name) && (!seg || !strcmp(G->sections[i].seg, seg)))
            return &G->sections[i];
    return NULL;
}

#ifdef PPN_TRACE
const char *guest_symbol(uint32_t a, uint32_t *off);
void sp_mismatch(CPU *c, uint32_t at, uint32_t before) {
    static int n; uint32_t off;
    if (n++ < 20) rt_log("[sp] call at %08x (%s+%x) changed sp %08x -> %08x", at, guest_symbol(at, &off), off, before, c->r[13]);
}
static FILE *trace_file; static long trace_n, trace_max = 2000000;
static __thread int trace_off;
void trace_enter(CPU *c, uint32_t a) {
    if (trace_off) return;
    if (!trace_file) { trace_file = fopen(getenv("PPN_TRACE_FILE") ? getenv("PPN_TRACE_FILE") : "/tmp/ppn_trace.txt", "w"); if (getenv("PPN_TRACE_MAX")) trace_max = atol(getenv("PPN_TRACE_MAX")); }
    if (c != main_cpu_for_trace) return;
    if (trace_n++ < trace_max) fprintf(trace_file, "%x %x %x %x %x\n", a, c->r[0], c->r[1], c->r[2], c->r[3]);
    else if (trace_n == trace_max + 1) fflush(trace_file);
}
#endif
