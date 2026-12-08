/* Foundation and Core Foundation, as much as the game uses. */
#include "objc.h"
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#define IMP(n) void IMP_##n(CPU *c)
static uint32_t S(const char *s) { return objc_sel(s); }

/* ------------------------------------------------------------------ autorelease pools */
static __thread uint32_t *pool_items; static __thread uint32_t pool_n, pool_cap;
static __thread uint32_t pool_marks[64]; static __thread int pool_depth;

uint32_t autorelease(uint32_t o) {
    if (!o) return 0;
    if (pool_n == pool_cap) { pool_cap = pool_cap ? pool_cap * 2 : 256; pool_items = realloc(pool_items, pool_cap * 4); }
    pool_items[pool_n++] = o;
    return o;
}
static void release_obj(CPU *c, uint32_t o);
static void pool_drain_to(CPU *c, uint32_t mark) {
    while (pool_n > mark) release_obj(c, pool_items[--pool_n]);
}
void pool_push(void) { if (pool_depth < 64) pool_marks[pool_depth++] = pool_n; }
void pool_pop(CPU *c) { if (pool_depth) pool_drain_to(c, pool_marks[--pool_depth]); }

static void release_obj(CPU *c, uint32_t o) {
    if (!o) return;
    objc_send(c, o, S("release"), 0);
}

static uint32_t cls_bytes;
void autorelease_bytes(uint32_t p) { uint32_t o = objc_alloc(cls_bytes); ST32(o + 4, p); autorelease(o); }
NM(bytes_dealloc) { uint32_t self = SELF; gfree(LD32(self + 4)); gfree(self); }

/* ------------------------------------------------------------------ NSObject */
NM(o_alloc) { c->r[0] = objc_alloc(SELF); }
NM(o_new) { uint32_t o = objc_alloc(SELF); c->r[0] = objc_send(c, o, S("init"), 0); }
NM(o_self) { (void)c; }
NM(o_class_m) { c->r[0] = object_class(SELF); }
NM(o_superclass) { c->r[0] = class_super(object_class(SELF)); }
NM(o_retain) { obj_retain(SELF); }
NM(o_release) {
    if (obj_release(SELF)) objc_send(c, SELF, S("dealloc"), 0);
}
NM(o_autorelease) { autorelease(SELF); }
NM(o_dealloc) { set_native_state(SELF, NULL); gfree(SELF); }
NM(o_retain_count) { c->r[0] = obj_retain_count(SELF); }
NM(o_responds) { c->r[0] = responds(SELF, c->r[2]); }
NM(o_instances_respond) { c->r[0] = lookup_imp(SELF, c->r[2]) != 0; }
NM(o_is_kind) { c->r[0] = is_kind_of(SELF, c->r[2]); }
NM(o_is_member) { c->r[0] = object_class(SELF) == c->r[2]; }
NM(o_is_equal) { c->r[0] = SELF == c->r[2]; }
NM(o_hash) { c->r[0] = SELF >> 4; }
NM(o_description) { char b[64]; snprintf(b, sizeof b, "<%s: 0x%08x>", class_name(object_class(SELF)), SELF); c->r[0] = ns_string(b); }
NM(o_perform) { uint32_t self = SELF, sel = c->r[2], a = c->r[3]; c->r[0] = objc_send(c, self, sel, 1, a); }
NM(o_perform2) { uint32_t self = SELF, sel = c->r[2], a = c->r[3], b = LD32(c->r[13]); c->r[0] = objc_send(c, self, sel, 2, a, b); }
NM(o_perform_main) {   /* performSelectorOnMainThread:withObject:waitUntilDone: -- we are single-threaded for UI */
    uint32_t self = SELF, sel = c->r[2], a = c->r[3]; objc_send(c, self, sel, 1, a);
}
NM(o_init) { (void)c; }
NM(o_class_class) { (void)c; }   /* +class returns self */
NM(o_copy) { obj_retain(SELF); }

/* ------------------------------------------------------------------ strings
 * NSString objects share CFConstantString's layout: isa, flags, UTF-8 pointer, length. */
static uint32_t cls_string, cls_mstring, cls_array, cls_marray, cls_dict, cls_number, cls_set,
    cls_charset, cls_date, cls_url, cls_timer;

static uint32_t make_string(uint32_t cls, const char *s, size_t n) {
    uint32_t o = objc_alloc(cls);
    uint32_t buf = gmalloc((uint32_t)n + 1);
    memcpy(M + buf, s, n); M[buf + n] = 0;
    ST32(o + 4, 0x7c8); ST32(o + 8, buf); ST32(o + 12, (uint32_t)n);
    return o;
}
uint32_t ns_string(const char *s) { return autorelease(make_string(cls_string, s, strlen(s))); }
uint32_t ns_string_new(const char *s) { return make_string(cls_string, s, strlen(s)); }
const char *ns_cstr(uint32_t str) {
    if (!str) return "";
    return STR(LD32(str + 8));
}
static uint32_t str_len(uint32_t s) { return s ? LD32(s + 12) : 0; }

NM(s_dealloc) {
    if (object_class(SELF) != objc_class("__NSCFConstantString")) gfree(LD32(SELF + 8));
    set_native_state(SELF, NULL); gfree(SELF);
}
NM(s_with_cstring) { c->r[0] = autorelease(make_string(cls_string, STR(c->r[2]), strlen(STR(c->r[2])))); }
NM(s_with_fsrep) { c->r[0] = autorelease(make_string(cls_string, STR(c->r[2]), c->r[3])); }
NM(s_init_bytes) {   /* initWithBytesNoCopy:length:encoding:freeWhenDone: */
    uint32_t self = SELF, bytes = c->r[2], len = c->r[3];
    uint32_t buf = gmalloc(len + 1);
    memcpy(M + buf, M + bytes, len); M[buf + len] = 0;
    ST32(self + 4, 0x7c8); ST32(self + 8, buf); ST32(self + 12, len);
    if (LD32(c->r[13] + 4)) gfree(bytes);
}
NM(s_init_bytes_copy) {   /* initWithBytes:length:encoding: (UTF-16 isn't converted) */
    uint32_t self = SELF, bytes = c->r[2], len = c->r[3];
    uint32_t buf = gmalloc(len + 1);
    memcpy(M + buf, M + bytes, len); M[buf + len] = 0;
    ST32(self + 4, 0x7c8); ST32(self + 8, buf); ST32(self + 12, len);
}
NM(s_init_cstring) { uint32_t self = SELF; const char *s = STR(c->r[2]); size_t n = strlen(s);
    uint32_t buf = gmalloc((uint32_t)n + 1); memcpy(M + buf, s, n + 1);
    ST32(self + 4, 0x7c8); ST32(self + 8, buf); ST32(self + 12, (uint32_t)n); }
NM(s_init) { uint32_t self = SELF; ST32(self + 8, gcalloc(1, 1)); ST32(self + 12, 0); }
NM(s_utf8) { c->r[0] = LD32(SELF + 8); }
NM(s_cstring_enc) {   /* cStringUsingEncoding: UTF-16 for NSUnicodeStringEncoding (10), else the bytes */
    uint32_t enc = c->r[2];
    if (enc != 10 && enc != 0x94000100u && enc != 0x90000100u) { c->r[0] = LD32(SELF + 8); return; }
    const uint8_t *s = (const uint8_t *)ns_cstr(SELF);
    uint32_t n = str_len(SELF), out = gmalloc(2 * n + 2), k = 0;
    for (uint32_t i = 0; i < n;) {        /* UTF-8 to UTF-16 (BMP) */
        uint32_t ch = s[i++];
        if (ch >= 0xe0 && i + 1 < n + 1) { ch = ((ch & 15) << 12) | ((s[i] & 63) << 6) | (s[i + 1] & 63); i += 2; }
        else if (ch >= 0xc0) { ch = ((ch & 31) << 6) | (s[i] & 63); i++; }
        ST16(out + 2 * k++, ch);
    }
    ST16(out + 2 * k, 0);
    autorelease_bytes(out);
    c->r[0] = out;
}
NM(s_length) { c->r[0] = str_len(SELF); }
NM(s_char_at) { c->r[0] = M[LD32(SELF + 8) + c->r[2]]; }
NM(s_is_equal) {
    uint32_t o = c->r[2];
    c->r[0] = o && str_len(o) == str_len(SELF) && !memcmp(M + LD32(o + 8), M + LD32(SELF + 8), str_len(o));
}
NM(s_hash) { uint32_t h = 0; const char *s = ns_cstr(SELF); while (*s) h = h * 31 + (uint8_t)*s++; c->r[0] = h; }
NM(s_substring_to) {
    uint32_t n = c->r[2]; if (n > str_len(SELF)) n = str_len(SELF);
    c->r[0] = autorelease(make_string(cls_string, ns_cstr(SELF), n));
}
NM(s_substring_from) {
    uint32_t n = c->r[2], l = str_len(SELF); if (n > l) n = l;
    c->r[0] = autorelease(make_string(cls_string, ns_cstr(SELF) + n, l - n));
}
NM(s_copy) { c->r[0] = make_string(cls_string, ns_cstr(SELF), str_len(SELF)); }
NM(s_description) { (void)c; }
NM(s_get_cstring) {   /* getCString:maxLength:encoding: */
    uint32_t n = c->r[3], l = str_len(SELF);
    if (l + 1 > n) { c->r[0] = 0; return; }
    memcpy(M + c->r[2], ns_cstr(SELF), l + 1); c->r[0] = 1;
}
NM(s_append_path) {
    const char *a = ns_cstr(SELF), *b = ns_cstr(c->r[2]);
    size_t la = strlen(a); char *t = malloc(la + strlen(b) + 2);
    sprintf(t, "%s%s%s", a, (la && a[la - 1] == '/') ? "" : "/", b);
    c->r[0] = ns_string(t); free(t);
}
NM(s_append) {
    const char *a = ns_cstr(SELF), *b = ns_cstr(c->r[2]);
    char *t = malloc(strlen(a) + strlen(b) + 1); sprintf(t, "%s%s", a, b);
    c->r[0] = ns_string(t); free(t);
}
NM(s_int_value) { c->r[0] = (uint32_t)atoi(ns_cstr(SELF)); }

/* character sets: a 256-bit map in guest memory at +4 */
NM(cs_with_string) {
    uint32_t o = objc_alloc(cls_charset);
    const char *s = ns_cstr(c->r[2]);
    for (; *s; s++) M[o + 4 + (uint8_t)*s] = 1;
    c->r[0] = autorelease(o);
}
NM(cs_inverted) {
    uint32_t o = objc_alloc(cls_charset);
    for (int i = 0; i < 256; i++) M[o + 4 + i] = !M[SELF + 4 + i];
    c->r[0] = autorelease(o);
}
NM(cs_member) { c->r[0] = c->r[2] < 256 ? M[SELF + 4 + c->r[2]] : 0; }

/* ------------------------------------------------------------------ arrays and sets: isa, count, items */
uint32_t ns_array(const uint32_t *items, uint32_t n) {
    uint32_t o = objc_alloc(cls_array), p = gmalloc(4 * (n ? n : 1));
    for (uint32_t i = 0; i < n; i++) { ST32(p + 4 * i, items[i]); obj_retain(items[i]); }
    ST32(o + 4, n); ST32(o + 8, p); ST32(o + 12, n ? n : 1);
    return o;
}
uint32_t ns_set(const uint32_t *items, uint32_t n) {
    uint32_t o = ns_array(items, n); ST32(o, cls_set); return o;
}
void ns_array_add(uint32_t a, uint32_t item) {
    uint32_t n = LD32(a + 4), cap = LD32(a + 12), p = LD32(a + 8);
    if (n == cap) { uint32_t np = gmalloc(8 * cap); memcpy(M + np, M + p, 4 * n); gfree(p); p = np; ST32(a + 8, p); ST32(a + 12, cap * 2); }
    ST32(p + 4 * n, item); obj_retain(item); ST32(a + 4, n + 1);
}
NM(a_dealloc) {
    uint32_t n = LD32(SELF + 4), p = LD32(SELF + 8);
    uint32_t self = SELF;
    for (uint32_t i = 0; i < n; i++) release_obj(c, LD32(p + 4 * i));
    gfree(p); gfree(self);
}
NM(a_count) { c->r[0] = LD32(SELF + 4); }
NM(a_object_at) { uint32_t i = c->r[2]; c->r[0] = i < LD32(SELF + 4) ? LD32(LD32(SELF + 8) + 4 * i) : 0; }
NM(a_any) { c->r[0] = LD32(SELF + 4) ? LD32(LD32(SELF + 8)) : 0; }
NM(a_last) { uint32_t n = LD32(SELF + 4); c->r[0] = n ? LD32(LD32(SELF + 8) + 4 * (n - 1)) : 0; }
NM(a_all) { c->r[0] = autorelease(ns_array((uint32_t *)PTR(LD32(SELF + 8)), LD32(SELF + 4))); }
NM(a_enumerate) {   /* countByEnumeratingWithState:objects:count: */
    uint32_t st = c->r[2], n = LD32(SELF + 4);
    if (LD32(st) >= n) { c->r[0] = 0; return; }
    ST32(st + 4, LD32(SELF + 8) + 4 * LD32(st));
    ST32(st + 8, SELF + 4);                     /* mutations pointer: the count */
    uint32_t left = n - LD32(st);
    ST32(st, n);
    c->r[0] = left;
}
NM(a_joined) {
    uint32_t n = LD32(SELF + 4), p = LD32(SELF + 8);
    const char *sep = ns_cstr(c->r[2]);
    size_t total = 1;
    for (uint32_t i = 0; i < n; i++) total += strlen(ns_cstr(LD32(p + 4 * i))) + strlen(sep);
    char *t = calloc(1, total);
    for (uint32_t i = 0; i < n; i++) { if (i) strcat(t, sep); strcat(t, ns_cstr(LD32(p + 4 * i))); }
    c->r[0] = ns_string(t); free(t);
}
NM(s_components_by_set) {
    uint32_t set = c->r[2];
    const char *s = ns_cstr(SELF);
    uint32_t arr = autorelease(ns_array(NULL, 0));
    size_t start = 0, l = strlen(s);
    for (size_t i = 0; i <= l; i++) {
        if (i == l || M[set + 4 + (uint8_t)s[i]]) {
            uint32_t part = make_string(cls_string, s + start, i - start);
            ns_array_add(arr, part); release_obj(c, part);
            start = i + 1;
        }
    }
    c->r[0] = arr;
}
NM(a_array) { c->r[0] = autorelease(ns_array(NULL, 0)); }
NM(a_add) { ns_array_add(SELF, c->r[2]); }

/* ------------------------------------------------------------------ dictionaries: isa, count, keys, values */
NM(d_with_objects_and_keys) {
    /* varargs: obj, key, obj, key, ..., nil; r2, r3 then the stack */
    uint32_t vals[64], keys[64], n = 0;
    uint32_t sp = c->r[13];
    uint32_t args[130]; int na = 0;
    args[na++] = c->r[2]; args[na++] = c->r[3];
    while (na < 128) { args[na] = LD32(sp + 4 * (uint32_t)(na - 2)); na++; if (!args[na - 1] && (na % 2) == 1) break; }
    for (int i = 0; i + 1 < na && args[i] && n < 64; i += 2) { vals[n] = args[i]; keys[n] = args[i + 1]; n++; }
    uint32_t o = objc_alloc(cls_dict);
    ST32(o + 4, n); ST32(o + 8, ns_array(keys, n)); ST32(o + 12, ns_array(vals, n));
    c->r[0] = autorelease(o);
}
static uint32_t dict_get(CPU *c, uint32_t d, uint32_t key) {
    uint32_t n = LD32(d + 4), ka = LD32(LD32(d + 8) + 8), va = LD32(LD32(d + 12) + 8);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = LD32(ka + 4 * i);
        if (k == key || objc_send(c, k, S("isEqual:"), 1, key)) return LD32(va + 4 * i);
    }
    return 0;
}
NM(d_object_for_key) { uint32_t self = SELF, k = c->r[2]; c->r[0] = dict_get(c, self, k); }
NM(d_count) { c->r[0] = LD32(SELF + 4); }
NM(d_dealloc) { uint32_t self = SELF; release_obj(c, LD32(self + 8)); release_obj(c, LD32(self + 12)); gfree(self); }

/* ------------------------------------------------------------------ numbers: isa, value */
uint32_t ns_number_int(int v) { uint32_t o = objc_alloc(cls_number); ST32(o + 4, (uint32_t)v); return autorelease(o); }
NM(n_with_bool) { c->r[0] = ns_number_int(c->r[2] != 0); }
NM(n_with_int) { c->r[0] = ns_number_int((int)c->r[2]); }
NM(n_value) { c->r[0] = LD32(SELF + 4); }
NM(n_is_equal) { uint32_t o = c->r[2]; c->r[0] = o && object_class(o) == cls_number && LD32(o + 4) == LD32(SELF + 4); }

/* ------------------------------------------------------------------ dates, timers, run loops */
double now_seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

NM(dt_distant_future) { uint32_t o = objc_alloc(cls_date); double d = 1e12; memcpy(M + o + 8, &d, 8); c->r[0] = autorelease(o); }
NM(dt_date) { uint32_t o = objc_alloc(cls_date); double d = now_seconds(); memcpy(M + o + 8, &d, 8); c->r[0] = autorelease(o); }

typedef struct Timer {
    uint32_t obj;            /* the NSTimer (0 for a CF timer) */
    uint32_t target, sel, userinfo;
    uint32_t cf_callout, cf_info;
    double interval, next;
    int repeats, valid;
} Timer;
static Timer timers[64];
static int ntimers;

static Timer *add_timer(void) {
    for (int i = 0; i < ntimers; i++) if (!timers[i].valid) { memset(&timers[i], 0, sizeof timers[i]); return &timers[i]; }
    if (ntimers == 64) rt_fatal(NULL, "too many timers");
    return &timers[ntimers++];
}

NM(tm_scheduled) {   /* scheduledTimerWithTimeInterval:target:selector:userInfo:repeats: */
    double iv; memcpy(&iv, (uint32_t[]){c->r[2], c->r[3]}, 8);
    uint32_t sp = c->r[13];
    Timer *t = add_timer();
    t->obj = objc_alloc(cls_timer);
    t->interval = iv < 0.0001 ? 0.0001 : iv;
    t->target = LD32(sp); t->sel = LD32(sp + 4); t->userinfo = LD32(sp + 8); t->repeats = (int)LD32(sp + 12);
    t->next = now_seconds() + t->interval; t->valid = 1;
    obj_retain(t->target);
    set_native_state(t->obj, t);
    static int logged; if (logged++ < 3) rt_log("[timer] %.4fs -> %s on %s", t->interval, sel_name(t->sel), class_name(object_class(t->target)));
    c->r[0] = t->obj;  /* retained by the run loop */
}
NM(tm_invalidate) { Timer *t = native_state(SELF); if (t) t->valid = 0; }
NM(tm_userinfo) { Timer *t = native_state(SELF); c->r[0] = t ? t->userinfo : 0; }

IMP(_CFRunLoopGetMain) { RET(c, 1); }
IMP(_CFRunLoopTimerCreate) {   /* (alloc, fireDate, interval, flags, order, callout, context) */
    double fire = ARGD(c, 1), iv = ARGD(c, 3);
    Timer *t = add_timer();
    t->interval = iv;
    t->cf_callout = ARG(c, 7);
    uint32_t ctx = ARG(c, 8);
    t->cf_info = ctx ? LD32(ctx + 4) : 0;
    t->repeats = iv > 0;
    t->next = now_seconds() + (fire > 0 ? 0 : 0);
    t->obj = gcalloc(1, 16);
    set_native_state(t->obj, t);
    t->valid = 0;   /* until added */
    (void)fire;
    RET(c, t->obj);
}
IMP(_CFRunLoopAddTimer) { Timer *t = native_state(ARG(c, 1)); if (t) { t->valid = 1; t->next = now_seconds() + t->interval; } }
IMP(_CFAbsoluteTimeGetCurrent) { RETD(c, (double)time(NULL) - 978307200.0 + (now_seconds() - (long)now_seconds())); }

/* runs the timers that are due; returns the time until the next one */
double run_timers(CPU *c) {
    double t = now_seconds(), wait = 0.05;
    for (int i = 0; i < ntimers; i++) {
        Timer *tm = &timers[i];
        if (!tm->valid) continue;
        if (tm->next <= t) {
            tm->next = tm->repeats ? (tm->next + tm->interval > t ? tm->next + tm->interval : t + tm->interval) : 0;
            if (!tm->repeats) tm->valid = 0;
            pool_push();
            if (tm->cf_callout) call_guest4(c, tm->cf_callout, tm->obj, tm->cf_info, 0, 0);
            else objc_send(c, tm->target, tm->sel, 1, tm->obj);
            pool_pop(c);
        }
        if (tm->valid && tm->next - t < wait) wait = tm->next - t;
    }
    return wait < 0 ? 0 : wait;
}

void run_loop_once(CPU *c, double max_wait);   /* uikit.c */
NM(rl_current) { static uint32_t rl; if (!rl) rl = objc_alloc(objc_class("NSRunLoop")); c->r[0] = rl; }
NM(rl_run_mode) {   /* runMode:beforeDate: one pass of the loop */
    run_loop_once(c, 0.02); c->r[0] = 1;
}

/* ------------------------------------------------------------------ bundles, files, URLs */
uint32_t url_with(const char *path) {
    uint32_t o = objc_alloc(cls_url);
    ST32(o + 4, ns_string_new(path));
    return o;
}
NM(b_main) { static uint32_t b; if (!b) b = objc_alloc(objc_class("NSBundle")); c->r[0] = b; }
NM(b_resource_path) { c->r[0] = ns_string(rt_bundle_path); }
NM(b_path_for_resource) {   /* pathForResource:ofType: */
    char p[2048]; const char *t = c->r[3] ? ns_cstr(c->r[3]) : "";
    snprintf(p, sizeof p, "%s/%s%s%s", rt_bundle_path, ns_cstr(c->r[2]), *t ? "." : "", t);
    struct stat st; c->r[0] = stat(p, &st) ? 0 : ns_string(p);
}
NM(fm_default) { static uint32_t f; if (!f) f = objc_alloc(objc_class("NSFileManager")); c->r[0] = f; }
NM(fm_chdir) { c->r[0] = chdir(ns_cstr(c->r[2])) == 0; }
NM(fm_exists) { struct stat st; c->r[0] = stat(ns_cstr(c->r[2]), &st) == 0; }
NM(fm_remove) { c->r[0] = remove(ns_cstr(c->r[2])) == 0; }
NM(fm_copy) {
    FILE *in = fopen(ns_cstr(c->r[2]), "rb"), *out = in ? fopen(ns_cstr(c->r[3]), "wb") : NULL;
    if (in && out) { char b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, in))) fwrite(b, 1, n, out); }
    if (in) fclose(in); if (out) fclose(out);
    c->r[0] = in && out;
}
NM(u_with_string) { c->r[0] = autorelease(url_with(ns_cstr(c->r[2]))); }
NM(u_dealloc) { uint32_t self = SELF; release_obj(c, LD32(self + 4)); gfree(self); }

IMP(_CFBundleGetMainBundle) { RET(c, 1); }
IMP(_CFBundleCopyBundleURL) { RET(c, url_with(rt_bundle_path)); }
IMP(_CFURLCopyFileSystemPath) { RET(c, ns_string_new(ns_cstr(LD32(ARG(c, 0) + 4)))); }
IMP(_CFURLCopyLastPathComponent) {
    const char *p = ns_cstr(LD32(ARG(c, 0) + 4)), *s = strrchr(p, '/');
    RET(c, ns_string_new(s ? s + 1 : p));
}
IMP(_CFURLCreateCopyAppendingPathComponent) {
    char p[2048]; snprintf(p, sizeof p, "%s/%s", ns_cstr(LD32(ARG(c, 1) + 4)), ns_cstr(ARG(c, 2)));
    RET(c, url_with(p));
}
IMP(_CFURLCreateCopyDeletingLastPathComponent) {
    char p[2048]; snprintf(p, sizeof p, "%s", ns_cstr(LD32(ARG(c, 1) + 4)));
    char *s = strrchr(p, '/'); if (s && s != p) *s = 0;
    RET(c, url_with(p));
}
IMP(_CFRelease) { if (ARG(c, 0) > 16) release_obj(c, ARG(c, 0)); }
IMP(_CFRetain) { obj_retain(ARG(c, 0)); }
IMP(_CFStringCreateMutableCopy) { RET(c, make_string(cls_string, ns_cstr(ARG(c, 2)), str_len(ARG(c, 2)))); }
IMP(_CFStringNormalize) { }
IMP(_CFStringGetCString) {
    uint32_t s = ARG(c, 0), buf = ARG(c, 1), n = ARG(c, 2), l = str_len(s);
    if (l + 1 > n) { RET(c, 0); return; }
    memcpy(M + buf, ns_cstr(s), l + 1); RET(c, 1);
}
IMP(_NSSearchPathForDirectoriesInDomains) {
    uint32_t s = ns_string_new(rt_documents_path);
    RET(c, autorelease(ns_array(&s, 1)));
    obj_release(s);
}

/* ------------------------------------------------------------------ user defaults
 * Strings and numbers are kept in "<documents>/.ppn_defaults" (one "key\ttype\tvalue" line each);
 * other objects are kept for the run only. */
typedef struct Pref { char key[128]; char type; char text[512]; double num; uint32_t obj; } Pref;
static Pref prefs[256];
static int nprefs, prefs_loaded;
static uint32_t cls_defaults, the_defaults;

static void prefs_path(char *p, size_t n) { snprintf(p, n, "%s/.ppn_defaults", rt_documents_path); }
static void prefs_load(void) {
    if (prefs_loaded) return;
    prefs_loaded = 1;
    char p[1100]; prefs_path(p, sizeof p);
    FILE *f = fopen(p, "r"); if (!f) return;
    char line[800];
    while (nprefs < 256 && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char *t1 = strchr(line, '\t'); if (!t1) continue; *t1++ = 0;
        char *t2 = strchr(t1, '\t'); if (!t2) continue; *t2++ = 0;
        Pref *q = &prefs[nprefs++]; memset(q, 0, sizeof *q);
        snprintf(q->key, sizeof q->key, "%s", line); q->type = *t1;
        if (q->type == 's') snprintf(q->text, sizeof q->text, "%s", t2); else q->num = atof(t2);
    }
    fclose(f);
}
static void prefs_save(void) {
    char p[1100]; prefs_path(p, sizeof p);
    FILE *f = fopen(p, "w"); if (!f) return;
    for (int i = 0; i < nprefs; i++) {
        Pref *q = &prefs[i];
        if (q->type == 's') fprintf(f, "%s\ts\t%s\n", q->key, q->text);
        else if (q->type == 'n') fprintf(f, "%s\tn\t%.17g\n", q->key, q->num);
    }
    fclose(f);
}
static Pref *pref_find(uint32_t key, int create) {
    prefs_load();
    if (!key) return NULL;
    const char *k = ns_cstr(key);
    for (int i = 0; i < nprefs; i++) if (!strcmp(prefs[i].key, k)) return &prefs[i];
    if (!create || nprefs == 256) return NULL;
    Pref *q = &prefs[nprefs++]; memset(q, 0, sizeof *q);
    snprintf(q->key, sizeof q->key, "%s", k);
    return q;
}
static void pref_clear(CPU *c, Pref *q) { if (q->obj) release_obj(c, q->obj); q->obj = 0; q->type = 0; }
static double pref_number(Pref *q) { return !q ? 0 : q->type == 'n' ? q->num : q->type == 's' ? atof(q->text) : 0; }

NM(ud_standard) {
    if (!the_defaults) { the_defaults = objc_alloc(cls_defaults); prefs_load(); }
    c->r[0] = the_defaults;
}
NM(ud_object) {
    Pref *q = pref_find(c->r[2], 0);
    if (!q || !q->type) c->r[0] = 0;
    else if (q->type == 's') c->r[0] = ns_string(q->text);
    else if (q->type == 'n') c->r[0] = ns_number_int((int)q->num);
    else c->r[0] = q->obj;
}
NM(ud_string) { Pref *q = pref_find(c->r[2], 0); c->r[0] = q && q->type == 's' ? ns_string(q->text) : 0; }
NM(ud_int) { c->r[0] = (uint32_t)(int)pref_number(pref_find(c->r[2], 0)); }
NM(ud_bool) { c->r[0] = pref_number(pref_find(c->r[2], 0)) != 0; }
NM(ud_float) { float v = (float)pref_number(pref_find(c->r[2], 0)); memcpy(&c->r[0], &v, 4); }
NM(ud_set_object) {   /* setObject:forKey: */
    uint32_t v = c->r[2];
    Pref *q = pref_find(c->r[3], 1); if (!q) return;
    pref_clear(c, q);
    if (!v) return;
    if (is_kind_of(v, cls_string)) { q->type = 's'; snprintf(q->text, sizeof q->text, "%s", ns_cstr(v)); }
    else if (is_kind_of(v, cls_number)) { q->type = 'n'; q->num = (int)LD32(v + 4); }
    else { q->type = 'o'; q->obj = v; obj_retain(v); }
}
static void ud_set_num(CPU *c, double v, uint32_t key) {
    Pref *q = pref_find(key, 1); if (!q) return;
    pref_clear(c, q); q->type = 'n'; q->num = v;
}
NM(ud_set_int) { ud_set_num(c, (int)c->r[2], c->r[3]); }
NM(ud_set_bool) { ud_set_num(c, c->r[2] != 0, c->r[3]); }
NM(ud_set_float) { float v; memcpy(&v, &c->r[2], 4); ud_set_num(c, v, c->r[3]); }
NM(ud_remove) { Pref *q = pref_find(c->r[2], 0); if (q) pref_clear(c, q); }
NM(ud_sync) { prefs_save(); c->r[0] = 1; }
NM(ud_register) {   /* registerDefaults: -- values only fill keys that aren't set */
    uint32_t d = c->r[2]; if (!d) return;
    uint32_t n = LD32(d + 4), ka = LD32(LD32(d + 8) + 8), va = LD32(LD32(d + 12) + 8);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = LD32(ka + 4 * i), v = LD32(va + 4 * i);
        Pref *q = pref_find(k, 0);
        if (q && q->type) continue;
        q = pref_find(k, 1); if (!q) break;
        if (is_kind_of(v, cls_string)) { q->type = 's'; snprintf(q->text, sizeof q->text, "%s", ns_cstr(v)); }
        else if (is_kind_of(v, cls_number)) { q->type = 'n'; q->num = (int)LD32(v + 4); }
    }
}

/* ------------------------------------------------------------------ setup */
NM(pool_init) { pool_push(); }
NM(pool_release) { pool_pop(c); gfree(SELF); }

static NClass *K;
#define DEF(sel, fn) native_method(K, sel, fn)

void foundation_setup(void) {
    K = native_class("NSObject", NULL, 4);
    DEF("+alloc", o_alloc); DEF("+allocWithZone:", o_alloc); DEF("+new", o_new); DEF("+class", o_class_class);
    DEF("+self", o_self); DEF("+instancesRespondToSelector:", o_instances_respond); DEF("+initialize", o_init);
    DEF("+retain", o_self); DEF("+release", o_init); DEF("+autorelease", o_self);
    DEF("init", o_self); DEF("self", o_self); DEF("class", o_class_m); DEF("superclass", o_superclass);
    DEF("retain", o_retain); DEF("release", o_release); DEF("autorelease", o_autorelease);
    DEF("dealloc", o_dealloc); DEF("retainCount", o_retain_count); DEF("respondsToSelector:", o_responds);
    DEF("isKindOfClass:", o_is_kind); DEF("isMemberOfClass:", o_is_member); DEF("isEqual:", o_is_equal);
    DEF("hash", o_hash); DEF("description", o_description); DEF("performSelector:withObject:", o_perform);
    DEF("performSelector:", o_perform); DEF("performSelector:withObject:withObject:", o_perform2);
    DEF("performSelectorOnMainThread:withObject:waitUntilDone:", o_perform_main);
    DEF("copy", o_copy);
    /* class objects answer instance methods of the root class too */
    K = native_class("__PPNBytes", "NSObject", 8); cls_bytes = native_class_addr(K);
    DEF("dealloc", bytes_dealloc);
    K = native_class("NSAutoreleasePool", "NSObject", 8);
    DEF("init", pool_init); DEF("release", pool_release); DEF("drain", pool_release);
    K = native_class("NSString", "NSObject", 16); cls_string = native_class_addr(K);
    DEF("+stringWithCString:encoding:", s_with_cstring); DEF("+stringWithUTF8String:", s_with_cstring);
    DEF("+stringWithCString:", s_with_cstring);
    DEF("+stringWithFileSystemRepresentation:length:", s_with_fsrep);
    DEF("initWithBytesNoCopy:length:encoding:freeWhenDone:", s_init_bytes);
    DEF("initWithBytes:length:encoding:", s_init_bytes_copy);
    DEF("initWithUTF8String:", s_init_cstring); DEF("initWithCString:encoding:", s_init_cstring); DEF("init", s_init);
    DEF("UTF8String", s_utf8); DEF("cStringUsingEncoding:", s_cstring_enc); DEF("cString", s_utf8);
    DEF("fileSystemRepresentation", s_utf8);
    DEF("length", s_length); DEF("characterAtIndex:", s_char_at); DEF("isEqualToString:", s_is_equal);
    DEF("isEqual:", s_is_equal); DEF("hash", s_hash); DEF("substringToIndex:", s_substring_to);
    DEF("substringFromIndex:", s_substring_from); DEF("copy", s_copy); DEF("description", s_description);
    DEF("getCString:maxLength:encoding:", s_get_cstring); DEF("stringByAppendingPathComponent:", s_append_path);
    DEF("stringByAppendingString:", s_append); DEF("intValue", s_int_value);
    DEF("componentsSeparatedByCharactersInSet:", s_components_by_set); DEF("dealloc", s_dealloc);
    K = native_class("NSMutableString", "NSString", 16); cls_mstring = native_class_addr(K);
    K = native_class("__NSCFConstantString", "NSString", 16);
    DEF("retain", o_self); DEF("release", o_init); DEF("autorelease", o_self);
    rt_define_data("___CFConstantStringClassReference", native_class_addr(K));
    K = native_class("NSCharacterSet", "NSObject", 4 + 256); cls_charset = native_class_addr(K);
    DEF("+characterSetWithCharactersInString:", cs_with_string); DEF("invertedSet", cs_inverted);
    DEF("characterIsMember:", cs_member);
    K = native_class("NSArray", "NSObject", 16); cls_array = native_class_addr(K);
    DEF("+array", a_array); DEF("count", a_count); DEF("objectAtIndex:", a_object_at); DEF("lastObject", a_last);
    DEF("countByEnumeratingWithState:objects:count:", a_enumerate); DEF("componentsJoinedByString:", a_joined);
    DEF("dealloc", a_dealloc);
    K = native_class("NSMutableArray", "NSArray", 16); cls_marray = native_class_addr(K);
    DEF("addObject:", a_add);
    K = native_class("NSSet", "NSObject", 16); cls_set = native_class_addr(K);
    DEF("count", a_count); DEF("anyObject", a_any); DEF("allObjects", a_all);
    DEF("countByEnumeratingWithState:objects:count:", a_enumerate); DEF("dealloc", a_dealloc);
    K = native_class("NSDictionary", "NSObject", 16); cls_dict = native_class_addr(K);
    DEF("+dictionaryWithObjectsAndKeys:", d_with_objects_and_keys); DEF("objectForKey:", d_object_for_key);
    DEF("count", d_count); DEF("dealloc", d_dealloc);
    K = native_class("NSNumber", "NSObject", 8); cls_number = native_class_addr(K);
    DEF("+numberWithBool:", n_with_bool); DEF("+numberWithInt:", n_with_int); DEF("boolValue", n_value);
    DEF("intValue", n_value); DEF("isEqual:", n_is_equal);
    K = native_class("NSDate", "NSObject", 16); cls_date = native_class_addr(K);
    DEF("+distantFuture", dt_distant_future); DEF("+date", dt_date);
    K = native_class("NSTimer", "NSObject", 8); cls_timer = native_class_addr(K);
    DEF("+scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:", tm_scheduled);
    DEF("invalidate", tm_invalidate); DEF("userInfo", tm_userinfo);
    K = native_class("NSRunLoop", "NSObject", 8);
    DEF("+currentRunLoop", rl_current); DEF("+mainRunLoop", rl_current); DEF("runMode:beforeDate:", rl_run_mode);
    K = native_class("NSBundle", "NSObject", 8);
    DEF("+mainBundle", b_main); DEF("resourcePath", b_resource_path); DEF("bundlePath", b_resource_path);
    DEF("pathForResource:ofType:", b_path_for_resource);
    K = native_class("NSFileManager", "NSObject", 8);
    DEF("+defaultManager", fm_default); DEF("changeCurrentDirectoryPath:", fm_chdir);
    DEF("fileExistsAtPath:", fm_exists); DEF("removeFileAtPath:handler:", fm_remove);
    DEF("copyPath:toPath:handler:", fm_copy);
    K = native_class("NSURL", "NSObject", 8); cls_url = native_class_addr(K);
    DEF("+URLWithString:", u_with_string); DEF("dealloc", u_dealloc);
    K = native_class("NSUserDefaults", "NSObject", 8); cls_defaults = native_class_addr(K);
    DEF("+standardUserDefaults", ud_standard); DEF("retain", o_self); DEF("release", o_init);
    DEF("objectForKey:", ud_object); DEF("valueForKey:", ud_object); DEF("stringForKey:", ud_string);
    DEF("integerForKey:", ud_int); DEF("boolForKey:", ud_bool); DEF("floatForKey:", ud_float);
    DEF("setObject:forKey:", ud_set_object); DEF("setValue:forKey:", ud_set_object);
    DEF("setInteger:forKey:", ud_set_int); DEF("setBool:forKey:", ud_set_bool); DEF("setFloat:forKey:", ud_set_float);
    DEF("removeObjectForKey:", ud_remove); DEF("synchronize", ud_sync); DEF("registerDefaults:", ud_register);
    (void)cls_mstring; (void)cls_marray;
}
