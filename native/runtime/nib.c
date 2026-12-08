/* Loading a compiled .nib (the binary "NIBArchive" format): the app's main window file named by
 * NSMainNibFile in Info.plist, which many 2009-2011 games use to create their app delegate, window and
 * first view controller instead of naming the delegate in UIApplicationMain.
 *
 * As UIKit does: a plain object ("UICustomObject") is made with -init, anything else with
 * -initWithCoder: and a decoder over its stored values, so a game's own initWithCoder: runs (an OpenGL
 * view sets itself up there). Then the outlets are connected, -awakeFromNib is sent and the windows
 * marked visible are shown. Actions (button targets) are not wired yet. */
#include "objc.h"
#include <stdarg.h>
#include <ctype.h>

uint32_t ns_array(const uint32_t *items, uint32_t n);

static uint32_t S(const char *s) { return objc_sel(s); }

typedef struct { int key; uint8_t type; uint64_t i; double d; const uint8_t *data; uint32_t len; } Val;
typedef struct { int cls; uint32_t first, count; } Obj;

static const uint8_t *nb;
static size_t nb_len;
static char **keys, **classes;
static Val *vals;
static Obj *objs;
static uint32_t nobjs, *made;
static uint8_t *state;          /* 0 not made, 1 being made, 2 made */
static uint32_t owner, decoder, current = ~0u;

static uint32_t varint(size_t *o) {
    uint32_t v = 0; int s = 0;
    while (*o < nb_len) {
        uint8_t b = nb[(*o)++];
        v |= (uint32_t)(b & 0x7f) << s; s += 7;
        if (b & 0x80) break;
    }
    return v;
}
static uint32_t rd32(size_t o) { uint32_t v; memcpy(&v, nb + o, 4); return v; }

static int parse(const uint8_t *d, size_t len) {
    if (len < 50 || memcmp(d, "NIBArchive", 10)) return 0;
    nb = d; nb_len = len;
    uint32_t no = rd32(18), oo = rd32(22), nk = rd32(26), ko = rd32(30), nv = rd32(34), vo = rd32(38),
             nc = rd32(42), co = rd32(46);
    keys = calloc(nk, sizeof *keys); classes = calloc(nc, sizeof *classes);
    vals = calloc(nv, sizeof *vals); objs = calloc(no, sizeof *objs);
    made = calloc(no, 4); state = calloc(no, 1); nobjs = no;
    size_t o = ko;
    for (uint32_t i = 0; i < nk; i++) { uint32_t n = varint(&o); keys[i] = strndup((const char *)d + o, n); o += n; }
    o = co;
    for (uint32_t i = 0; i < nc; i++) {
        uint32_t n = varint(&o), x = varint(&o); o += 4 * x;
        classes[i] = strndup((const char *)d + o, n); o += n;
    }
    o = vo;
    for (uint32_t i = 0; i < nv && o < len; i++) {
        Val *v = &vals[i];
        v->key = (int)varint(&o); v->type = d[o++];
        switch (v->type) {
        case 0: v->i = (uint64_t)(int8_t)d[o]; o += 1; break;
        case 1: { int16_t x; memcpy(&x, d + o, 2); v->i = (uint64_t)x; o += 2; break; }
        case 2: { int32_t x; memcpy(&x, d + o, 4); v->i = (uint64_t)x; o += 4; break; }
        case 3: memcpy(&v->i, d + o, 8); o += 8; break;
        case 4: v->i = 1; break;
        case 5: v->i = 0; break;
        case 6: { float f; memcpy(&f, d + o, 4); v->d = f; o += 4; break; }
        case 7: memcpy(&v->d, d + o, 8); o += 8; break;
        case 8: v->len = varint(&o); v->data = d + o; o += v->len; break;
        case 9: break;
        case 10: v->i = rd32(o); o += 4; break;
        default: rt_log("[nib] unknown value type %d", v->type); return 0;
        }
        if (v->type == 6 || v->type == 7) v->i = (uint64_t)v->d;
        else if (v->type <= 5) v->d = (double)(int64_t)v->i;
    }
    o = oo;
    for (uint32_t i = 0; i < no; i++) { objs[i].cls = (int)varint(&o); objs[i].first = varint(&o); objs[i].count = varint(&o); }
    return 1;
}

/* ------------------------------------------------------------------ the older format: a keyed archive
 * (NSKeyedArchiver, in a binary property list), as Interface Builder wrote nibs for iPhone OS 3.
 * It is turned into the same tables as a NIBArchive: object 0 is the archive's $top, object k the
 * archive's object k; strings become NSString objects, NS.objects arrays become
 * UINibEncoderEmptyKey lists, and the "{x, y}" strings of UIBounds / UICenter become float data. */
typedef struct BNode { uint8_t kind; uint64_t i; double d; const uint8_t *s; uint32_t len; int utf16;
                       uint32_t n; uint32_t *refs; } BNode;   /* kind: the high nibble of the marker */
static BNode *bn; static uint32_t bn_count;
static int bp_ref_size; static const uint8_t *bp;
static uint64_t be(const uint8_t *p, int n) { uint64_t v = 0; for (int k = 0; k < n; k++) v = v << 8 | p[k]; return v; }
static int bp_parse(const uint8_t *d, size_t len, uint32_t *top) {
    if (len < 40 || memcmp(d, "bplist00", 8)) return 0;
    const uint8_t *t = d + len - 32;
    int osz = t[6]; bp_ref_size = t[7];
    uint64_t n = be(t + 8, 8), root = be(t + 16, 8), toff = be(t + 24, 8);
    if (osz < 1 || osz > 8 || bp_ref_size < 1 || bp_ref_size > 8 || n > 1000000 || toff + n * (uint64_t)osz > len) return 0;
    bp = d; bn_count = (uint32_t)n; bn = calloc(n, sizeof *bn);
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t *o = d + be(d + toff + (uint64_t)k * osz, osz);
        BNode *b = &bn[k];
        uint8_t m = o[0], hi = m >> 4, lo = m & 15;
        b->kind = hi;
        uint32_t cnt = lo; const uint8_t *body = o + 1;
        if ((hi == 4 || hi == 5 || hi == 6 || hi == 0xa || hi == 0xd) && lo == 15) {
            int sz = 1 << (o[1] & 15); cnt = (uint32_t)be(o + 2, sz); body = o + 2 + sz;
        }
        switch (hi) {
        case 0: b->i = lo == 9; break;                           /* false 8, true 9, null 0 */
        case 1: b->i = be(o + 1, 1 << lo); if ((1 << lo) == 8) b->i = (uint64_t)(int64_t)b->i; b->d = (double)(int64_t)b->i; break;
        case 2: if (lo == 2) { uint32_t v = (uint32_t)be(o + 1, 4); float f; memcpy(&f, &v, 4); b->d = f; }
                else { uint64_t v = be(o + 1, 8); memcpy(&b->d, &v, 8); }
                b->i = (uint64_t)(int64_t)b->d; break;
        case 4: case 5: b->s = body; b->len = cnt; break;
        case 6: b->s = body; b->len = cnt; b->utf16 = 1; break;
        case 8: b->i = be(o + 1, lo + 1); break;                 /* UID */
        case 0xa: b->n = cnt; b->refs = calloc(cnt + 1, 4);
                  for (uint32_t e = 0; e < cnt; e++) b->refs[e] = (uint32_t)be(body + (size_t)e * bp_ref_size, bp_ref_size);
                  break;
        case 0xd: b->n = cnt; b->refs = calloc(2 * cnt + 1, 4);
                  for (uint32_t e = 0; e < 2 * cnt; e++) b->refs[e] = (uint32_t)be(body + (size_t)e * bp_ref_size, bp_ref_size);
                  break;
        }
    }
    *top = (uint32_t)root;
    return 1;
}
static char *bn_string(uint32_t k) {   /* a host copy of a string node (UTF-16 narrowed) */
    BNode *b = &bn[k];
    char *r = malloc(b->len * 3 + 1); size_t o = 0;
    if (b->kind == 6) for (uint32_t e = 0; e < b->len; e++) { uint32_t ch = (uint32_t)be(b->s + 2 * e, 2); r[o++] = ch < 128 ? (char)ch : '?'; }
    else { memcpy(r, b->s, b->len); o = b->len; }
    r[o] = 0; return r;
}
static const char *dict_get_key(uint32_t dict, uint32_t e) { return (bn[bn[dict].refs[e]].kind == 5 || bn[bn[dict].refs[e]].kind == 6) ? bn_string(bn[dict].refs[e]) : ""; }
static uint32_t dict_lookup(uint32_t dict, const char *key) {   /* a value node, or ~0 */
    for (uint32_t e = 0; e < bn[dict].n; e++) { char *k = (char *)dict_get_key(dict, e); int eq = !strcmp(k, key); if (*k) free(k); if (eq) return bn[dict].refs[bn[dict].n + e]; }
    return ~0u;
}
static int intern(char ***tab, uint32_t *n, uint32_t *cap, const char *s) {
    for (uint32_t k = 0; k < *n; k++) if (!strcmp((*tab)[k], s)) return (int)k;
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 64; *tab = realloc(*tab, *cap * sizeof **tab); }
    (*tab)[*n] = strdup(s); return (int)(*n)++;
}
static int parse_keyed(const uint8_t *d, size_t len) {
    uint32_t root;
    if (!bp_parse(d, len, &root) || bn[root].kind != 0xd) return 0;
    uint32_t arch_objs = dict_lookup(root, "$objects"), top = dict_lookup(root, "$top");
    if (arch_objs == ~0u || top == ~0u || bn[arch_objs].kind != 0xa || bn[top].kind != 0xd) return 0;
    uint32_t no = bn[arch_objs].n;
    uint32_t nk = 0, kc = 0, ncl = 0, cc = 0, nv = 0, vc = 0;
    keys = NULL; classes = NULL; vals = NULL;
    objs = calloc(no, sizeof *objs); made = calloc(no, 4); state = calloc(no, 1); nobjs = no;
    #define ADDV(KEY) (nv == vc ? (vc = vc ? vc * 2 : 256, vals = realloc(vals, vc * sizeof *vals)) : 0, \
                       memset(&vals[nv], 0, sizeof *vals), vals[nv].key = intern(&keys, &nk, &kc, KEY), &vals[nv++])
    for (uint32_t i = 0; i < no; i++) {
        uint32_t node = i == 0 ? top : bn[arch_objs].refs[i];
        BNode *b = &bn[node];
        objs[i].first = nv;
        if (i == 0) objs[i].cls = intern(&classes, &ncl, &cc, "NSObject");
        if (b->kind == 5 || b->kind == 6) {            /* a string */
            objs[i].cls = intern(&classes, &ncl, &cc, "NSString");
            char *str = bn_string(node);
            Val *v = ADDV("NS.bytes"); v->type = 8; v->data = (const uint8_t *)str; v->len = (uint32_t)strlen(str);
        } else if (b->kind == 0xd) {
            if (i) {
                uint32_t cr = dict_lookup(node, "$class"), cname = cr != ~0u ? (uint32_t)bn[cr].i : 0;
                uint32_t cd = cname < no ? bn[arch_objs].refs[cname] : ~0u, cn = cd != ~0u ? dict_lookup(cd, "$classname") : ~0u;
                char *name = cn != ~0u ? bn_string(cn) : strdup("NSObject");
                objs[i].cls = intern(&classes, &ncl, &cc, name); free(name);
            }
            for (uint32_t e = 0; e < b->n; e++) {
                char *key = (char *)dict_get_key(node, e);
                uint32_t vn = b->refs[b->n + e];
                if (!*key || !strcmp(key, "$class")) { if (*key) free(key); continue; }
                BNode *x = &bn[vn];
                if (!strcmp(key, "NS.objects") && x->kind == 0xa) {     /* array items */
                    for (uint32_t q = 0; q < x->n; q++) {
                        Val *v = ADDV("UINibEncoderEmptyKey");
                        uint32_t u = (uint32_t)bn[x->refs[q]].i;
                        if (u) { v->type = 10; v->i = u; } else v->type = 9;
                    }
                    free(key); continue;
                }
                Val *v = ADDV(key);
                if (x->kind == 8) {                              /* a reference */
                    uint32_t u = (uint32_t)x->i;
                    if (!u) v->type = 9;
                    else if ((!strcmp(key, "UIBounds") || !strcmp(key, "UICenter") || !strcmp(key, "UIFrame"))
                             && u < no && (bn[bn[arch_objs].refs[u]].kind == 5)) {
                        char *str = bn_string(bn[arch_objs].refs[u]);
                        float f[4] = {0, 0, 0, 0}; int nf = 0;
                        for (char *p = str; *p && nf < 4; p++) if (isdigit((unsigned char)*p) || *p == '-' || *p == '.') { f[nf++] = strtof(p, &p); p--; }
                        free(str);
                        uint8_t *blob = calloc(1, 1 + 4 * 4); blob[0] = 0; memcpy(blob + 1, f, 4 * 4);
                        v->type = 8; v->data = blob; v->len = 1 + 4 * (uint32_t)(nf > 2 ? 4 : 2);
                    } else { v->type = 10; v->i = u; }
                } else if (x->kind == 0) { v->type = x->i ? 4 : 5; v->i = x->i; v->d = (double)x->i; }
                else if (x->kind == 1) { v->type = 3; v->i = x->i; v->d = x->d; }
                else if (x->kind == 2) { v->type = 7; v->d = x->d; v->i = x->i; }
                else if (x->kind == 4) { v->type = 8; v->data = x->s; v->len = x->len; }
                else if (x->kind == 5 || x->kind == 6) { char *str = bn_string(vn); v->type = 8; v->data = (const uint8_t *)str; v->len = (uint32_t)strlen(str); }
                else v->type = 9;
                free(key);
            }
        } else objs[i].cls = intern(&classes, &ncl, &cc, "NSObject");
        objs[i].count = nv - objs[i].first;
    }
    #undef ADDV
    return 1;
}

static const char *cls_of(uint32_t i) { return classes[objs[i].cls]; }
static Val *find(uint32_t i, const char *key) {
    if (i >= nobjs) return NULL;
    for (uint32_t k = 0; k < objs[i].count; k++) {
        Val *v = &vals[objs[i].first + k];
        if (!strcmp(keys[v->key], key)) return v;
    }
    return NULL;
}
static const char *string_of(uint32_t i, char *buf, size_t n) {
    Val *v = find(i, "NS.bytes");
    if (!v || v->type != 8) return NULL;
    size_t l = v->len < n - 1 ? v->len : n - 1;
    memcpy(buf, v->data, l); buf[l] = 0;
    return buf;
}

static uint32_t make(CPU *c, uint32_t i);

/* the object a value refers to, or 0 */
static uint32_t ref(CPU *c, Val *v) { return v && v->type == 10 ? make(c, (uint32_t)v->i) : 0; }

static uint32_t make_array(CPU *c, uint32_t i) {
    uint32_t items[256], n = 0;
    for (uint32_t k = 0; k < objs[i].count && n < 256; k++) {
        Val *v = &vals[objs[i].first + k];
        if (!strcmp(keys[v->key], "UINibEncoderEmptyKey")) { uint32_t o = ref(c, v); if (o) items[n++] = o; }
    }
    uint32_t a = ns_array(items, n);
    obj_retain(a);
    return a;
}

static uint32_t make(CPU *c, uint32_t i) {
    if (i >= nobjs) return 0;
    if (state[i]) return made[i];          /* made, or being made (a reference back up the tree) */
    state[i] = 1;
    const char *k = cls_of(i);
    char buf[256], name[256];
    uint32_t o = 0;
    if (!strcmp(k, "NSString") || !strcmp(k, "NSMutableString")) {
        extern uint32_t ns_string_new(const char *s);
        o = string_of(i, buf, sizeof buf) ? ns_string_new(buf) : 0;
    } else if (!strcmp(k, "NSArray") || !strcmp(k, "NSMutableArray") || !strcmp(k, "NSSet") || !strcmp(k, "NSMutableSet")) {
        o = make_array(c, i);
    } else if (!strcmp(k, "UIProxyObject")) {
        Val *v = find(i, "UIProxiedObjectIdentifier");
        const char *id = v && v->type == 10 ? string_of((uint32_t)v->i, buf, sizeof buf) : NULL;
        o = id && !strcmp(id, "IBFilesOwner") ? owner : 0;
    } else if (!strcmp(k, "UIColor") || !strcmp(k, "UIRuntimeOutletConnection") || !strcmp(k, "UIRuntimeEventConnection")
               || !strcmp(k, "NSObject")) {
        o = 0;                              /* not objects the game gets */
    } else {
        const char *cname = k, *kind = k;
        if (!strcmp(k, "UIClassSwapper")) {
            Val *a = find(i, "UIClassName"), *b = find(i, "UIOriginalClassName");
            cname = a && a->type == 10 ? string_of((uint32_t)a->i, name, sizeof name) : NULL;
            kind = b && b->type == 10 ? string_of((uint32_t)b->i, buf, sizeof buf) : NULL;
            if (!cname) cname = kind;
        }
        uint32_t cls = cname ? objc_class(cname) : 0;
        if (!cls && kind && strcmp(kind, "UICustomObject")) cls = objc_class(kind);
        if (!cls) {
            rt_log("[nib] no class %s (a %s); left out", cname ? cname : "?", kind ? kind : "?");
        } else if (kind && !strcmp(kind, "UICustomObject")) {
            o = objc_send(c, objc_alloc(cls), S("init"), 0);
        } else {
            o = objc_alloc(cls);
            made[i] = o;
            uint32_t saved = current;
            current = i;
            o = objc_send(c, o, S("initWithCoder:"), 1, decoder);
            current = saved;
        }
        if (o) rt_log("[nib] %s", class_name(object_class(o)));
    }
    made[i] = o; state[i] = 2;
    return o;
}

/* ------------------------------------------------------------------ the decoder handed to initWithCoder: */
static Val *cur(CPU *c) { return find(current, ns_cstr(c->r[2])); }
NM(d_object) { c->r[0] = ref(c, cur(c)); }
NM(d_int) { Val *v = cur(c); c->r[0] = v ? (uint32_t)v->i : 0; }
NM(d_int64) { Val *v = cur(c); uint64_t x = v ? v->i : 0; c->r[0] = (uint32_t)x; c->r[1] = (uint32_t)(x >> 32); }
NM(d_float) { Val *v = cur(c); c->r[0] = f2u(v ? (float)v->d : 0); }
NM(d_double) { Val *v = cur(c); double x = v ? v->d : 0; uint64_t u; memcpy(&u, &x, 8); c->r[0] = (uint32_t)u; c->r[1] = (uint32_t)(u >> 32); }
NM(d_contains) { c->r[0] = cur(c) != NULL; }

/* geometry of the object being made: its frame, from UIBounds and UICenter (each a type byte, then floats) */
int nib_frame(float r[4]) {
    Val *b = find(current, "UIBounds"), *p = find(current, "UICenter");
    if (!b || b->type != 8 || b->len < 17) return 0;
    float f[4], ctr[2] = {0, 0};
    memcpy(f, b->data + 1, 16);
    if (p && p->type == 8 && p->len >= 9) memcpy(ctr, p->data + 1, 8);
    else { ctr[0] = f[2] / 2; ctr[1] = f[3] / 2; }
    r[0] = ctr[0] - f[2] / 2; r[1] = ctr[1] - f[3] / 2; r[2] = f[2]; r[3] = f[3];
    return 1;
}
/* the rest of a view's stored state, once it exists */
void nib_view_finish(CPU *c, uint32_t view) {
    Val *v = find(current, "UISubviews");
    uint32_t i = current;
    if (v && v->type == 10) {
        uint32_t a = (uint32_t)v->i;
        for (uint32_t k = 0; k < objs[a].count; k++) {
            Val *e = &vals[objs[a].first + k];
            if (strcmp(keys[e->key], "UINibEncoderEmptyKey")) continue;
            uint32_t sub = ref(c, e);
            current = i;
            if (sub) objc_send(c, view, S("addSubview:"), 1, sub);
        }
    }
    current = i;
    if ((v = find(i, "UIHidden")) && v->i) objc_send(c, view, S("setHidden:"), 1, 1);
    if ((v = find(i, "UIMultipleTouchEnabled")) && v->i) objc_send(c, view, S("setMultipleTouchEnabled:"), 1, 1);
}
uint32_t nib_view_of_controller(CPU *c) {
    Val *v = find(current, "UIView");
    uint32_t i = current, o = ref(c, v);
    current = i;
    return o;
}

/* ------------------------------------------------------------------ outlets */
static uint32_t ivar_offset(uint32_t cls, const char *name) {
    for (uint32_t k = cls; k; k = LD32(k + 4)) {
        uint32_t ro = LD32(k + 16) & ~3u, il = LD32(ro + 28);
        if (!il) continue;
        uint32_t es = LD32(il), n = LD32(il + 4);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t iv = il + 8 + es * i;
            if (!strcmp(STR(LD32(iv + 4)), name)) return LD32(LD32(iv));
        }
    }
    return 0;
}

static void connect(CPU *c, uint32_t i) {
    char label[128], setter[160];
    Val *l = find(i, "UILabel"), *s = find(i, "UISource"), *d = find(i, "UIDestination");
    if (!l || l->type != 10 || !string_of((uint32_t)l->i, label, sizeof label)) return;
    uint32_t src = ref(c, s), dst = ref(c, d);
    if (!src) { rt_log("[nib] outlet %s: no source", label); return; }
    snprintf(setter, sizeof setter, "set%c%s:", toupper((unsigned char)label[0]), label + 1);
    if (responds(src, S(setter))) {
        objc_send(c, src, S(setter), 1, dst);
    } else {
        char under[130];
        snprintf(under, sizeof under, "_%s", label);
        uint32_t off = ivar_offset(object_class(src), label);
        if (!off) off = ivar_offset(object_class(src), under);
        if (!off) { rt_log("[nib] outlet %s on %s: nowhere to put it", label, class_name(object_class(src))); return; }
        if (dst) obj_retain(dst);
        ST32(src + off, dst);
    }
    rt_log("[nib] outlet %s.%s = %s", class_name(object_class(src)), label, dst ? class_name(object_class(dst)) : "nil");
}

/* ------------------------------------------------------------------ the main nib */
static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (n < 0 || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f); b[n] = 0; *len = (size_t)n;
    return b;
}

/* a string value of the top-level dictionary in an XML or binary property list */
static int bp_int(const uint8_t *p, int n) { uint64_t v = 0; for (int k = 0; k < n; k++) v = v << 8 | p[k]; return (int)v; }
int plist_string(const char *data, size_t len, const char *key, char *out, size_t n) {
    const uint8_t *d = (const uint8_t *)data;
    if (len > 40 && !memcmp(d, "bplist00", 8)) {
        const uint8_t *t = d + len - 32;
        int osz = t[6], rsz = t[7], nobj = bp_int(t + 8, 8), top = bp_int(t + 16, 8), toff = bp_int(t + 24, 8);
        if (osz < 1 || osz > 8 || rsz < 1 || rsz > 8 || toff < 8 || (size_t)toff + (size_t)nobj * osz > len - 32) return 0;
        #define OFF(k) bp_int(d + toff + (size_t)(k) * osz, osz)
        const uint8_t *o = d + OFF(top);
        if ((o[0] >> 4) != 0xd) return 0;
        int cnt = o[0] & 15; const uint8_t *refs = o + 1;
        if (cnt == 15) { int sz = 1 << (o[1] & 15); cnt = bp_int(o + 2, sz); refs = o + 2 + sz; }
        for (int k = 0; k < cnt; k++) {
            int kr = bp_int(refs + (size_t)k * rsz, rsz), vr = bp_int(refs + (size_t)(cnt + k) * rsz, rsz);
            if (kr >= nobj || vr >= nobj || (size_t)OFF(kr) >= len || (size_t)OFF(vr) >= len) continue;
            const uint8_t *ko = d + OFF(kr), *vo = d + OFF(vr);
            for (int pass = 0; pass < 2; pass++) {
                const uint8_t *s = pass ? vo : ko;
                if ((s[0] >> 4) != 5) goto next;          /* ASCII strings only */
            }
            {
                int kl = ko[0] & 15, ks = 1; if (kl == 15) { int sz = 1 << (ko[1] & 15); kl = bp_int(ko + 2, sz); ks = 2 + sz; }
                if ((size_t)kl != strlen(key) || memcmp(ko + ks, key, (size_t)kl)) continue;
                int vl = vo[0] & 15, vs = 1; if (vl == 15) { int sz = 1 << (vo[1] & 15); vl = bp_int(vo + 2, sz); vs = 2 + sz; }
                if ((size_t)vl >= n) return 0;
                memcpy(out, vo + vs, (size_t)vl); out[vl] = 0;
                return 1;
            }
        next:;
        }
        #undef OFF
        return 0;
    }
    char pat[160];
    snprintf(pat, sizeof pat, "<key>%s</key>", key);
    const char *p = strstr(data, pat);
    if (!p) return 0;
    p = strstr(p + strlen(pat), "<string>");
    if (!p) return 0;
    p += 8;
    const char *e = strstr(p, "</string>");
    if (!e || (size_t)(e - p) >= n) return 0;
    memcpy(out, p, (size_t)(e - p)); out[e - p] = 0;
    return 1;
}

/* UIDeviceFamily as a bit mask (bit 1: iPhone, bit 2: iPad); 0 when absent */
int app_device_family(void) {
    char path[1100]; size_t len;
    snprintf(path, sizeof path, "%s/Info.plist", rt_bundle_path);
    char *data = read_file(path, &len);
    if (!data) return 0;
    int mask = 0;
    const uint8_t *d = (const uint8_t *)data;
    if (len > 40 && !memcmp(d, "bplist00", 8)) {
        const uint8_t *t = d + len - 32;
        int osz = t[6], rsz = t[7], nobj = bp_int(t + 8, 8), top = bp_int(t + 16, 8), toff = bp_int(t + 24, 8);
        if (osz >= 1 && osz <= 8 && rsz >= 1 && rsz <= 8 && toff >= 8 && (size_t)toff + (size_t)nobj * osz <= len - 32) {
            #define OFF(k) bp_int(d + toff + (size_t)(k) * osz, osz)
            const uint8_t *o = d + OFF(top);
            int cnt = o[0] & 15; const uint8_t *refs = o + 1;
            if (cnt == 15) { int sz = 1 << (o[1] & 15); cnt = bp_int(o + 2, sz); refs = o + 2 + sz; }
            for (int k = 0; (o[0] >> 4) == 0xd && k < cnt; k++) {
                int kr = bp_int(refs + (size_t)k * rsz, rsz), vr = bp_int(refs + (size_t)(cnt + k) * rsz, rsz);
                if (kr >= nobj || vr >= nobj) continue;
                const uint8_t *ko = d + OFF(kr), *vo = d + OFF(vr);
                if (ko[0] != 0x5e || memcmp(ko + 1, "UIDeviceFamily", 14)) continue;
                if ((vo[0] >> 4) == 1) mask |= 1 << bp_int(vo + 1, 1 << (vo[0] & 15));
                else if ((vo[0] >> 4) == 0xa) {
                    int n = vo[0] & 15;
                    for (int e = 0; e < n && e < 14; e++) {
                        int er = bp_int(vo + 1 + (size_t)e * rsz, rsz);
                        const uint8_t *eo = er < nobj ? d + OFF(er) : NULL;
                        if (eo && (eo[0] >> 4) == 1) mask |= 1 << bp_int(eo + 1, 1 << (eo[0] & 15));
                        if (eo && (eo[0] >> 4) == 5 && (eo[0] & 15) == 1) mask |= 1 << (eo[1] - '0');
                    }
                }
            }
            #undef OFF
        }
    } else {
        const char *p = strstr(data, "<key>UIDeviceFamily</key>");
        if (p) {
            const char *e = strstr(p + 25, "</array>"), *q = p + 25;
            const char *stop = e ? e : q + 64;
            while ((q = strstr(q, "<integer>")) && q < stop) { mask |= 1 << atoi(q + 9); q += 9; }
            if (!mask && (q = strstr(p + 25, "<string>")) && q < stop) mask |= 1 << atoi(q + 8);
        }
    }
    free(data);
    return mask;
}

int nib_load_main(CPU *c, uint32_t app) {
    char path[1200], name[256];
    size_t len;
    snprintf(path, sizeof path, "%s/Info.plist", rt_bundle_path);
    char *info = read_file(path, &len);
    if (!info) return 0;
    int found = plist_string(info, len, "NSMainNibFile~ipad", name, sizeof name)
             || plist_string(info, len, "NSMainNibFile", name, sizeof name);
    free(info);
    if (!found) return 0;
    snprintf(path, sizeof path, "%s/%s.nib", rt_bundle_path, name);
    char *data = read_file(path, &len);
    if (!data) {                         /* a nib can be a folder holding runtime.nib */
        snprintf(path, sizeof path, "%s/%s.nib/runtime.nib", rt_bundle_path, name);
        data = read_file(path, &len);
    }
    if (!data || !(parse((const uint8_t *)data, len) || parse_keyed((const uint8_t *)data, len))) {
        rt_log("[nib] main window file %s.nib: %s", name, data ? "not a compiled nib this player reads" : "not found");
        return 0;
    }
    rt_log("[nib] loading the main window file %s.nib (%u objects)", name, nobjs);
    owner = app;
    decoder = objc_send(c, objc_alloc(objc_class("UINibDecoder")), S("init"), 0);
    Val *all = find(0, "UINibObjectsKey"), *conns = find(0, "UINibConnectionsKey"), *vis = find(0, "UINibVisibleWindowsKey");
    uint32_t list[512], n = 0;
    if (all && all->type == 10) {
        uint32_t a = (uint32_t)all->i;
        for (uint32_t k = 0; k < objs[a].count && n < 512; k++) {
            Val *v = &vals[objs[a].first + k];
            if (v->type == 10) { list[n++] = (uint32_t)v->i; make(c, (uint32_t)v->i); }
        }
    }
    if (conns && conns->type == 10) {
        uint32_t a = (uint32_t)conns->i;
        for (uint32_t k = 0; k < objs[a].count; k++) {
            Val *v = &vals[objs[a].first + k];
            if (v->type != 10) continue;
            uint32_t ci = (uint32_t)v->i;
            if (!strcmp(cls_of(ci), "UIRuntimeOutletConnection")) connect(c, ci);
            else rt_log("[nib] %s not wired (only outlets are)", cls_of(ci));
        }
    }
    for (uint32_t k = 0; k < n; k++) {
        uint32_t o = made[list[k]];
        if (o && o != owner && responds(o, S("awakeFromNib"))) objc_send(c, o, S("awakeFromNib"), 0);
    }
    if (vis && vis->type == 10) {
        uint32_t a = (uint32_t)vis->i;
        for (uint32_t k = 0; k < objs[a].count; k++) {
            Val *v = &vals[objs[a].first + k];
            uint32_t w = v->type == 10 ? make(c, (uint32_t)v->i) : 0;
            if (w && responds(w, S("makeKeyAndVisible"))) objc_send(c, w, S("makeKeyAndVisible"), 0);
        }
    }
    return 1;
}

static NClass *K;
#define DEF(sel, fn) native_method(K, sel, fn)
void nib_setup(void) {
    K = native_class("NSCoder", "NSObject", 8);
    K = native_class("UINibDecoder", "NSCoder", 8);
    DEF("decodeObjectForKey:", d_object); DEF("decodeBoolForKey:", d_int); DEF("decodeIntForKey:", d_int);
    DEF("decodeIntegerForKey:", d_int); DEF("decodeInt32ForKey:", d_int); DEF("decodeInt64ForKey:", d_int64);
    DEF("decodeFloatForKey:", d_float); DEF("decodeDoubleForKey:", d_double); DEF("containsValueForKey:", d_contains);
    DEF("allowsKeyedCoding", d_contains);
}

/* the orientation the app starts in (Info.plist UIInterfaceOrientation): 1 landscape with the home
 * button on the right, -1 on the left, 0 portrait */
int app_start_landscape(void) {
    char path[1100], v[128]; size_t len;
    snprintf(path, sizeof path, "%s/Info.plist", rt_bundle_path);
    char *data = read_file(path, &len);
    if (!data) return 0;
    int found = plist_string(data, len, "UIInterfaceOrientation~ipad", v, sizeof v)
             || plist_string(data, len, "UIInterfaceOrientation", v, sizeof v);
    free(data);
    if (!found) return 0;
    if (strstr(v, "LandscapeRight")) return 1;
    if (strstr(v, "LandscapeLeft")) return -1;
    return 0;
}
