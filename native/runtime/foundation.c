/* Foundation and Core Foundation, as much as the game uses. */
#include "objc.h"
#include <ctype.h>
#include <errno.h>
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
static void remove_at_index(CPU *c, uint32_t a, uint32_t i);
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
/* mutable dictionaries: the key and value arrays grow together */
static void dict_ready(uint32_t d) {
    if (!LD32(d + 8)) { uint32_t k = ns_array(NULL, 0), v = ns_array(NULL, 0); ST32(d + 8, k); ST32(d + 12, v); ST32(d + 4, 0); }
}
static int dict_index(CPU *c, uint32_t d, uint32_t key) {
    uint32_t n = LD32(d + 4), ka = LD32(LD32(d + 8) + 8);
    for (uint32_t i = 0; i < n; i++) { uint32_t k = LD32(ka + 4 * i); if (k == key || objc_send(c, k, S("isEqual:"), 1, key)) return (int)i; }
    return -1;
}
NM(md_init) { dict_ready(SELF); }
NM(md_new) { uint32_t d = objc_alloc(SELF); dict_ready(d); c->r[0] = autorelease(d); }
NM(md_set) {   /* setObject:forKey: (copies the key, as Foundation does) */
    uint32_t d = SELF, v = c->r[2], k = c->r[3];
    dict_ready(d);
    if (!k) return;
    int i = dict_index(c, d, k);
    if (!v) { if (i >= 0) { remove_at_index(c, LD32(d + 8), (uint32_t)i); remove_at_index(c, LD32(d + 12), (uint32_t)i); ST32(d + 4, LD32(d + 4) - 1); } return; }
    if (i >= 0) {
        uint32_t va = LD32(LD32(d + 12) + 8), old = LD32(va + 4 * (uint32_t)i);
        obj_retain(v); ST32(va + 4 * (uint32_t)i, v); release_obj(c, old);
        return;
    }
    uint32_t kc = is_kind_of(k, cls_string) ? make_string(cls_string, ns_cstr(k), str_len(k)) : (obj_retain(k), k);
    ns_array_add(LD32(d + 8), kc); release_obj(c, kc);
    ns_array_add(LD32(d + 12), v);
    ST32(d + 4, LD32(d + 4) + 1);
}
NM(md_remove) { uint32_t d = SELF; dict_ready(d); int i = c->r[2] ? dict_index(c, d, c->r[2]) : -1;
    if (i >= 0) { remove_at_index(c, LD32(d + 8), (uint32_t)i); remove_at_index(c, LD32(d + 12), (uint32_t)i); ST32(d + 4, LD32(d + 4) - 1); } }
NM(md_remove_all) { uint32_t d = SELF; dict_ready(d); while (LD32(d + 4)) { uint32_t n = LD32(d + 4) - 1; remove_at_index(c, LD32(d + 8), n); remove_at_index(c, LD32(d + 12), n); ST32(d + 4, n); } }
NM(d_object_for_key_safe) { uint32_t d = SELF; c->r[0] = LD32(d + 8) && c->r[2] ? dict_get(c, d, c->r[2]) : 0; }
NM(d_all_keys) { uint32_t d = SELF; c->r[0] = LD32(d + 8) ? objc_send(c, LD32(d + 8), S("allObjects"), 0) : autorelease(ns_array(NULL, 0)); }
NM(d_all_values) { uint32_t d = SELF; c->r[0] = LD32(d + 12) ? objc_send(c, LD32(d + 12), S("allObjects"), 0) : autorelease(ns_array(NULL, 0)); }
NM(d_enumerate) {   /* fast enumeration goes over the keys */
    uint32_t d = SELF;
    if (!LD32(d + 8)) { c->r[0] = 0; return; }
    c->r[0] = objc_send(c, LD32(d + 8), S("countByEnumeratingWithState:objects:count:"), 3, c->r[2], c->r[3], LD32(c->r[13]));
}
NM(d_with_object_for_key) {
    uint32_t d = objc_alloc(objc_class("NSMutableDictionary")); dict_ready(d);
    objc_send(c, d, S("setObject:forKey:"), 2, c->r[2], c->r[3]);
    c->r[0] = autorelease(d);
}
NM(d_file_size) { uint32_t self = SELF, v = dict_get(c, self, ns_string("NSFileSize")); c->r[0] = v ? LD32(v + 4) : 0; c->r[1] = 0; }
NM(d_file_date) { uint32_t self = SELF; c->r[0] = dict_get(c, self, ns_string("NSFileModificationDate")); }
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
IMP(_CFRunLoopRunInMode) {      /* (mode, double seconds, returnAfterSourceHandled): one pass */
    double s = ARGD(c, 1);
    run_loop_once(c, s < 0 ? 0 : s > 0.02 ? 0.02 : s);
    RET(c, 3);          /* kCFRunLoopRunTimedOut */
}
IMP(_CACurrentMediaTime) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); RETD(c, ts.tv_sec + ts.tv_nsec / 1e9); }

/* @synchronized: a recursive lock per object */
typedef struct { uint32_t obj; pthread_mutex_t m; } SyncLock;
static SyncLock sync_locks[256];
static pthread_mutex_t sync_table = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *sync_lock_for(uint32_t obj) {
    pthread_mutex_lock(&sync_table);
    SyncLock *free_slot = NULL, *l = NULL;
    for (int i = 0; i < 256 && !l; i++) {
        if (sync_locks[i].obj == obj) l = &sync_locks[i];
        else if (!sync_locks[i].obj && !free_slot) free_slot = &sync_locks[i];
    }
    if (!l && free_slot) {
        l = free_slot; l->obj = obj;
        pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&l->m, &a);
    }
    pthread_mutex_unlock(&sync_table);
    return l ? &l->m : NULL;
}
IMP(_objc_sync_enter) { pthread_mutex_t *m = ARG(c, 0) ? sync_lock_for(ARG(c, 0)) : NULL; if (m) pthread_mutex_lock(m); RET(c, 0); }
IMP(_objc_sync_exit) { pthread_mutex_t *m = ARG(c, 0) ? sync_lock_for(ARG(c, 0)) : NULL; if (m) pthread_mutex_unlock(m); RET(c, 0); }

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

/* ------------------------------------------------------------------ CADisplayLink: a timer at the
 * screen's rate (60 Hz, divided by frameInterval) that passes the link to its target */
NM(dl_create) {   /* +displayLinkWithTarget:selector: */
    Timer *t = add_timer();
    t->obj = objc_alloc(objc_class("CADisplayLink"));
    t->target = c->r[2]; t->sel = c->r[3]; t->interval = 1.0 / 60; t->repeats = 1; t->valid = 0;
    obj_retain(t->target);
    set_native_state(t->obj, t);
    c->r[0] = autorelease(t->obj);
}
NM(dl_add) { Timer *t = native_state(SELF); if (t) { obj_retain(SELF); t->valid = 1; t->next = now_seconds() + t->interval; } }
NM(dl_invalidate) { Timer *t = native_state(SELF); if (t && t->valid) { t->valid = 0; } }
NM(dl_set_interval) { Timer *t = native_state(SELF); int n = (int)c->r[2]; if (t) t->interval = (n < 1 ? 1 : n) / 60.0; }
NM(dl_interval) { Timer *t = native_state(SELF); c->r[0] = t ? (uint32_t)(t->interval * 60 + 0.5) : 1; }
NM(dl_set_paused) { Timer *t = native_state(SELF); if (t) { t->valid = !c->r[2]; t->next = now_seconds() + t->interval; } }
NM(dl_timestamp) { double d = now_seconds(); uint64_t u; memcpy(&u, &d, 8); c->r[0] = (uint32_t)u; c->r[1] = (uint32_t)(u >> 32); }
NM(dl_duration) { Timer *t = native_state(SELF); double d = t ? t->interval : 1.0 / 60; uint64_t u; memcpy(&u, &d, 8); c->r[0] = (uint32_t)u; c->r[1] = (uint32_t)(u >> 32); }

/* ------------------------------------------------------------------ string comparison:
 * compare: / compare:options: (NSCaseInsensitiveSearch 1, NSNumericSearch 64) */
static int compare_strings(const char *a, const char *b, uint32_t opts) {
    while (*a && *b) {
        if ((opts & 64) && isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (opts & 1) { x = tolower(x); y = tolower(y); }
        if (x != y) return x < y ? -1 : 1;
        a++; b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}
NM(s_compare) { c->r[0] = (uint32_t)compare_strings(ns_cstr(SELF), c->r[2] ? ns_cstr(c->r[2]) : "", 0); }
NM(s_compare_opts) { c->r[0] = (uint32_t)compare_strings(ns_cstr(SELF), c->r[2] ? ns_cstr(c->r[2]) : "", c->r[3]); }
NM(s_case_compare) { c->r[0] = (uint32_t)compare_strings(ns_cstr(SELF), c->r[2] ? ns_cstr(c->r[2]) : "", 1); }

/* the text %@ prints: a string as it is, anything else its -description */
const char *object_text(uint32_t o) {
    if (!o) return "(null)";
    if (is_kind_of(o, cls_string)) return ns_cstr(o);
    uint32_t d = objc_send(current_cpu, o, objc_sel("description"), 0);
    return d && is_kind_of(d, cls_string) ? ns_cstr(d) : "(object)";
}
/* +stringWithFormat: / -initWithFormat: (the format in r2, its arguments from r3 on) */
typedef struct { CPU *c; int reg; uint32_t mem; } ArgCursor;
char *guest_format(const char *fmt, ArgCursor *a);
static char *format_from(CPU *c, uint32_t fmt, int first) { ArgCursor a = {c, first, c->r[13]}; return guest_format(fmt ? ns_cstr(fmt) : "", &a); }
NM(s_with_format) { char *t = format_from(c, c->r[2], 3); c->r[0] = autorelease(make_string(cls_string, t, strlen(t))); free(t); }
NM(s_init_format) {
    uint32_t self = SELF; char *t = format_from(c, c->r[2], 3); size_t n = strlen(t);
    uint32_t buf = gmalloc((uint32_t)n + 1); memcpy(M + buf, t, n + 1); free(t);
    ST32(self + 4, 0x7c8); ST32(self + 8, buf); ST32(self + 12, (uint32_t)n);
}
NM(s_append_format) {   /* stringByAppendingFormat: */
    char *t = format_from(c, c->r[2], 3); const char *s0 = ns_cstr(SELF);
    size_t a = strlen(s0), n = strlen(t); char *u = malloc(a + n + 1); memcpy(u, s0, a); memcpy(u + a, t, n + 1);
    c->r[0] = autorelease(make_string(cls_string, u, a + n)); free(u); free(t);
}
NM(s_float_value) { c->r[0] = f2u((float)atof(ns_cstr(SELF))); }
NM(s_double_value) { double d = atof(ns_cstr(SELF)); uint64_t u; memcpy(&u, &d, 8); c->r[0] = (uint32_t)u; c->r[1] = (uint32_t)(u >> 32); }
NM(s_bool_value) { const char *t = ns_cstr(SELF); while (*t == ' ') t++; c->r[0] = *t == 'Y' || *t == 'y' || *t == 'T' || *t == 't' || (*t >= '1' && *t <= '9'); }

/* the app's Info.plist as a dictionary: string values only (what games ask for) */
int plist_string(const char *data, size_t len, const char *key, char *out, size_t n);
static char *info_plist; static size_t info_len;
static uint32_t info_value(const char *key) {
    if (!info_plist) {
        char p[1200]; snprintf(p, sizeof p, "%s/Info.plist", rt_bundle_path);
        FILE *f = fopen(p, "rb");
        if (!f) return 0;
        fseek(f, 0, SEEK_END); info_len = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
        info_plist = malloc(info_len + 1);
        if (fread(info_plist, 1, info_len, f) != info_len) info_len = 0;
        info_plist[info_len] = 0; fclose(f);
    }
    char v[1024];
    return key && plist_string(info_plist, info_len, key, v, sizeof v) ? ns_string(v) : 0;
}
NM(b_info) { static uint32_t d; if (!d) d = objc_alloc(objc_class("__PPNInfoDictionary")); c->r[0] = d; }
NM(b_info_key) { c->r[0] = info_value(c->r[2] ? ns_cstr(c->r[2]) : NULL); }
NM(id_object) { c->r[0] = info_value(c->r[2] ? ns_cstr(c->r[2]) : NULL); }

/* file manager extras */
NM(fm_contents) {
    uint32_t path = c->r[2];
    c->r[0] = path ? objc_send(c, objc_class("NSData"), objc_sel("dataWithContentsOfFile:"), 1, path) : 0;
}
NM(fm_attributes) {   /* attributesOfItemAtPath:error: -- NSFileSize and NSFileType */
    struct stat st; char p[1024];
    if (!c->r[2] || stat(host_path(ns_cstr(c->r[2]), p, sizeof p), &st)) { if (c->r[3]) ST32(c->r[3], 0); c->r[0] = 0; return; }
    uint32_t date = objc_alloc(cls_date); double t = (double)st.st_mtime - 978307200.0; memcpy(M + date + 8, &t, 8); autorelease(date);
    uint32_t keys[3] = {ns_string("NSFileSize"), ns_string("NSFileType"), ns_string("NSFileModificationDate")};
    uint32_t vals[3] = {ns_number_int((int)st.st_size), ns_string(S_ISDIR(st.st_mode) ? "NSFileTypeDirectory" : "NSFileTypeRegular"), date};
    uint32_t o = objc_alloc(cls_dict);
    ST32(o + 4, 3); ST32(o + 8, ns_array(keys, 3)); ST32(o + 12, ns_array(vals, 3));
    c->r[0] = autorelease(o);
}
NM(fm_create_dir) {   /* createDirectoryAtPath:withIntermediateDirectories:attributes:error: */
    char p[1024]; if (!c->r[2]) { c->r[0] = 0; return; }
    host_path(ns_cstr(c->r[2]), p, sizeof p);
    for (char *q = p + 1; *q; q++) if (*q == '/' && c->r[3]) { *q = 0; mkdir(p, 0755); *q = '/'; }
    c->r[0] = mkdir(p, 0755) == 0 || errno == EEXIST;
}

/* numbers: more ways to read them */
NM(n_float) { c->r[0] = f2u((float)(int32_t)LD32(SELF + 4)); }
NM(n_double) { double d = (int32_t)LD32(SELF + 4); uint64_t u; memcpy(&u, &d, 8); c->r[0] = (uint32_t)u; c->r[1] = (uint32_t)(u >> 32); }
NM(n_long_long) { int64_t v = (int32_t)LD32(SELF + 4); c->r[0] = (uint32_t)v; c->r[1] = (uint32_t)((uint64_t)v >> 32); }
NM(n_description) { char b[32]; snprintf(b, sizeof b, "%d", (int32_t)LD32(SELF + 4)); c->r[0] = ns_string(b); }
NM(n_with_float) { c->r[0] = ns_number_int((int)u2f(c->r[2])); }

/* mutable arrays made with alloc/init start empty with room for one */
static void array_ready(uint32_t a) { if (!LD32(a + 12)) { ST32(a + 8, gmalloc(16)); ST32(a + 12, 4); ST32(a + 4, 0); } }
NM(a_init) { array_ready(SELF); }
NM(a_with_capacity) { uint32_t a = objc_alloc(SELF); array_ready(a); c->r[0] = autorelease(a); }
NM(a_init_capacity) { array_ready(SELF); }
static int index_of(CPU *c, uint32_t a, uint32_t o) {
    uint32_t n = LD32(a + 4), p = LD32(a + 8);
    for (uint32_t i = 0; i < n; i++) { uint32_t x = LD32(p + 4 * i); if (x == o || (x && o && objc_send(c, x, objc_sel("isEqual:"), 1, o))) return (int)i; }
    return -1;
}
NM(a_contains) { c->r[0] = index_of(c, SELF, c->r[2]) >= 0; }
NM(a_index_of) { int i = index_of(c, SELF, c->r[2]); c->r[0] = i < 0 ? 0x7fffffff : (uint32_t)i; }
static void remove_at(CPU *c, uint32_t a, uint32_t i) {
    uint32_t n = LD32(a + 4), p = LD32(a + 8);
    if (i >= n) return;
    uint32_t o = LD32(p + 4 * i);
    memmove(M + p + 4 * i, M + p + 4 * i + 4, 4 * (n - i - 1));
    ST32(a + 4, n - 1);
    release_obj(c, o);
}
NM(a_remove_at) { remove_at(c, SELF, c->r[2]); }
static void remove_at_index(CPU *c, uint32_t a, uint32_t i) { remove_at(c, a, i); }
NM(a_remove) { uint32_t self = SELF, o = c->r[2]; int i; while ((i = index_of(c, self, o)) >= 0) remove_at(c, self, (uint32_t)i); }
NM(a_remove_last) { uint32_t n = LD32(SELF + 4); if (n) remove_at(c, SELF, n - 1); }
NM(a_remove_all) { uint32_t self = SELF; while (LD32(self + 4)) remove_at(c, self, LD32(self + 4) - 1); }
NM(a_insert_at) {
    uint32_t a = SELF, o = c->r[2], i = c->r[3];
    array_ready(a); ns_array_add(a, o);                 /* grows it; then moved into place */
    uint32_t n = LD32(a + 4), p = LD32(a + 8);
    if (i < n - 1) { memmove(M + p + 4 * i + 4, M + p + 4 * i, 4 * (n - 1 - i)); ST32(p + 4 * i, o); }
}

/* NSValue holding a pointer (a CGPoint/CGRect value would need more) */
NM(v_with_pointer) { uint32_t o = objc_alloc(objc_class("NSValue")); ST32(o + 4, c->r[2]); c->r[0] = autorelease(o); }
NM(v_pointer) { c->r[0] = LD32(SELF + 4); }
NM(v_is_equal) { uint32_t o = c->r[2]; c->r[0] = o && object_class(o) == object_class(SELF) && LD32(o + 4) == LD32(SELF + 4); }

/* +arrayWithObjects: (nil-terminated: r2, r3, then the stack) */
NM(a_with_objects) {
    uint32_t items[256], n = 0, sp = c->r[13];
    for (int k = 0; n < 256; k++) {
        uint32_t o = k == 0 ? c->r[2] : k == 1 ? c->r[3] : LD32(sp + 4 * (uint32_t)(k - 2));
        if (!o) break;
        items[n++] = o;
    }
    c->r[0] = autorelease(ns_array(items, n));
}
NM(a_with_object) { uint32_t o = c->r[2]; c->r[0] = autorelease(ns_array(&o, o ? 1 : 0)); }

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
    DEF("+stringWithCString:", s_with_cstring); DEF("+stringWithFormat:", s_with_format);
    DEF("initWithFormat:", s_init_format); DEF("stringByAppendingFormat:", s_append_format);
    DEF("floatValue", s_float_value); DEF("doubleValue", s_double_value); DEF("boolValue", s_bool_value);
    DEF("+stringWithFileSystemRepresentation:length:", s_with_fsrep);
    DEF("initWithBytesNoCopy:length:encoding:freeWhenDone:", s_init_bytes);
    DEF("initWithBytes:length:encoding:", s_init_bytes_copy);
    DEF("initWithUTF8String:", s_init_cstring); DEF("initWithCString:encoding:", s_init_cstring); DEF("init", s_init);
    DEF("UTF8String", s_utf8); DEF("cStringUsingEncoding:", s_cstring_enc); DEF("cString", s_utf8);
    DEF("fileSystemRepresentation", s_utf8);
    DEF("length", s_length); DEF("characterAtIndex:", s_char_at); DEF("isEqualToString:", s_is_equal);
    DEF("isEqual:", s_is_equal); DEF("hash", s_hash); DEF("compare:", s_compare); DEF("compare:options:", s_compare_opts);
    DEF("caseInsensitiveCompare:", s_case_compare); DEF("substringToIndex:", s_substring_to);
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
    DEF("+array", a_array); DEF("+arrayWithObjects:", a_with_objects); DEF("+arrayWithObject:", a_with_object); DEF("count", a_count); DEF("objectAtIndex:", a_object_at); DEF("lastObject", a_last);
    DEF("countByEnumeratingWithState:objects:count:", a_enumerate); DEF("componentsJoinedByString:", a_joined);
    DEF("containsObject:", a_contains); DEF("indexOfObject:", a_index_of);
    DEF("dealloc", a_dealloc);
    K = native_class("NSMutableArray", "NSArray", 16); cls_marray = native_class_addr(K);
    DEF("addObject:", a_add); DEF("init", a_init); DEF("+arrayWithCapacity:", a_with_capacity);
    DEF("initWithCapacity:", a_init_capacity); DEF("removeObject:", a_remove); DEF("removeObjectAtIndex:", a_remove_at);
    DEF("removeLastObject", a_remove_last); DEF("removeAllObjects", a_remove_all); DEF("insertObject:atIndex:", a_insert_at);
    K = native_class("NSValue", "NSObject", 8);
    DEF("+valueWithPointer:", v_with_pointer); DEF("pointerValue", v_pointer); DEF("isEqual:", v_is_equal);
    DEF("nonretainedObjectValue", v_pointer); DEF("+valueWithNonretainedObject:", v_with_pointer);
    K = native_class("NSSet", "NSObject", 16); cls_set = native_class_addr(K);
    DEF("count", a_count); DEF("anyObject", a_any); DEF("allObjects", a_all);
    DEF("countByEnumeratingWithState:objects:count:", a_enumerate); DEF("dealloc", a_dealloc);
    K = native_class("NSDictionary", "NSObject", 16); cls_dict = native_class_addr(K);
    DEF("+dictionaryWithObjectsAndKeys:", d_with_objects_and_keys); DEF("objectForKey:", d_object_for_key);
    DEF("count", d_count); DEF("dealloc", d_dealloc); DEF("valueForKey:", d_object_for_key_safe);
    DEF("allKeys", d_all_keys); DEF("allValues", d_all_values); DEF("countByEnumeratingWithState:objects:count:", d_enumerate);
    DEF("+dictionaryWithObject:forKey:", d_with_object_for_key); DEF("fileSize", d_file_size);
    DEF("fileModificationDate", d_file_date);
    K = native_class("NSMutableDictionary", "NSDictionary", 16);
    DEF("init", md_init); DEF("+dictionary", md_new); DEF("+dictionaryWithCapacity:", md_new);
    DEF("initWithCapacity:", md_init); DEF("setObject:forKey:", md_set); DEF("setValue:forKey:", md_set);
    DEF("removeObjectForKey:", md_remove); DEF("removeAllObjects", md_remove_all);
    DEF("objectForKey:", d_object_for_key_safe); DEF("valueForKey:", d_object_for_key_safe);
    K = native_class("NSNumber", "NSObject", 8); cls_number = native_class_addr(K);
    DEF("+numberWithBool:", n_with_bool); DEF("+numberWithInt:", n_with_int); DEF("boolValue", n_value);
    DEF("intValue", n_value); DEF("isEqual:", n_is_equal); DEF("integerValue", n_value); DEF("unsignedIntValue", n_value);
    DEF("unsignedIntegerValue", n_value); DEF("floatValue", n_float); DEF("doubleValue", n_double);
    DEF("longLongValue", n_long_long); DEF("unsignedLongLongValue", n_long_long); DEF("description", n_description);
    DEF("stringValue", n_description); DEF("+numberWithInteger:", n_with_int); DEF("+numberWithUnsignedInt:", n_with_int);
    DEF("+numberWithFloat:", n_with_float);
    K = native_class("NSDate", "NSObject", 16); cls_date = native_class_addr(K);
    DEF("+distantFuture", dt_distant_future); DEF("+date", dt_date);
    K = native_class("NSTimer", "NSObject", 8); cls_timer = native_class_addr(K);
    DEF("+scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:", tm_scheduled);
    DEF("invalidate", tm_invalidate); DEF("userInfo", tm_userinfo);
    K = native_class("NSRunLoop", "NSObject", 8);
    DEF("+currentRunLoop", rl_current); DEF("+mainRunLoop", rl_current); DEF("runMode:beforeDate:", rl_run_mode);
    K = native_class("NSBundle", "NSObject", 8);
    DEF("+mainBundle", b_main); DEF("resourcePath", b_resource_path); DEF("bundlePath", b_resource_path);
    DEF("pathForResource:ofType:", b_path_for_resource); DEF("infoDictionary", b_info);
    DEF("objectForInfoDictionaryKey:", b_info_key);
    K = native_class("__PPNInfoDictionary", "NSObject", 8);
    DEF("objectForKey:", id_object); DEF("valueForKey:", id_object);
    K = native_class("NSFileManager", "NSObject", 8);
    DEF("+defaultManager", fm_default); DEF("changeCurrentDirectoryPath:", fm_chdir);
    DEF("fileExistsAtPath:", fm_exists); DEF("removeFileAtPath:handler:", fm_remove);
    DEF("copyPath:toPath:handler:", fm_copy); DEF("contentsAtPath:", fm_contents);
    DEF("attributesOfItemAtPath:error:", fm_attributes); DEF("fileAttributesAtPath:traverseLink:", fm_attributes);
    DEF("createDirectoryAtPath:withIntermediateDirectories:attributes:error:", fm_create_dir);
    K = native_class("NSURL", "NSObject", 8); cls_url = native_class_addr(K);
    DEF("+URLWithString:", u_with_string); DEF("dealloc", u_dealloc);
    K = native_class("CADisplayLink", "NSObject", 8);
    DEF("+displayLinkWithTarget:selector:", dl_create); DEF("addToRunLoop:forMode:", dl_add);
    DEF("removeFromRunLoop:forMode:", dl_invalidate); DEF("invalidate", dl_invalidate);
    DEF("setFrameInterval:", dl_set_interval); DEF("frameInterval", dl_interval); DEF("setPaused:", dl_set_paused);
    DEF("timestamp", dl_timestamp); DEF("duration", dl_duration);
    K = native_class("NSUserDefaults", "NSObject", 8); cls_defaults = native_class_addr(K);
    DEF("+standardUserDefaults", ud_standard); DEF("retain", o_self); DEF("release", o_init);
    DEF("objectForKey:", ud_object); DEF("valueForKey:", ud_object); DEF("stringForKey:", ud_string);
    DEF("integerForKey:", ud_int); DEF("boolForKey:", ud_bool); DEF("floatForKey:", ud_float);
    DEF("setObject:forKey:", ud_set_object); DEF("setValue:forKey:", ud_set_object);
    DEF("setInteger:forKey:", ud_set_int); DEF("setBool:forKey:", ud_set_bool); DEF("setFloat:forKey:", ud_set_float);
    DEF("removeObjectForKey:", ud_remove); DEF("synchronize", ud_sync); DEF("registerDefaults:", ud_register);
    (void)cls_mstring; (void)cls_marray;
}
