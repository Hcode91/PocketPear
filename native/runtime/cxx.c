/* The parts of the GNU C++ library (libstdc++, as iOS 3-4 shipped it) that games call rather than
 * inline: the copy-on-write std::string, the red-black tree and list node helpers, and enough of
 * std::stringstream to format numbers and strings.
 *
 * std::string is the old libstdc++ layout, which the game's own inline code reads directly: the object
 * is one pointer to the characters, and 12 bytes before them sit length, capacity and a reference
 * count (0: one owner, -1: "leaked", i.e. not shareable). The empty string is a shared static rep. */
#include "rt.h"
#include <string.h>

#define IMP(n) void IMP_##n(CPU *c)

/* ------------------------------------------------------------------ std::string */
static uint32_t empty_rep;      /* the _Rep of every empty string (_S_empty_rep_storage) */

#define REP(p) ((p) - 12)
static uint32_t s_len(uint32_t p) { return LD32(p - 12); }
static uint32_t s_cap(uint32_t p) { return LD32(p - 8); }

static uint32_t rep_new(uint32_t len, uint32_t cap) {
    if (cap < len) cap = len;
    uint32_t r = gmalloc(12 + cap + 1);
    ST32(r, len); ST32(r + 4, cap); ST32(r + 8, 0);
    M[r + 12 + len] = 0;
    return r + 12;
}

static void rep_release(uint32_t p) {
    if (!p || REP(p) == empty_rep) return;
    int32_t *rc = (int32_t *)(M + p - 4);
    if (__atomic_fetch_add(rc, -1, __ATOMIC_ACQ_REL) <= 0) gfree(REP(p));
}

static uint32_t make_str(const char *s, uint32_t n) {
    if (!n) return empty_rep + 12;
    uint32_t p = rep_new(n, n);
    memcpy(M + p, s, n);
    return p;
}

/* a copy that shares the characters when it may */
static uint32_t share(uint32_t p) {
    if (REP(p) == empty_rep) return p;
    int32_t *rc = (int32_t *)(M + p - 4);
    if (*rc >= 0) { __atomic_fetch_add(rc, 1, __ATOMIC_ACQ_REL); return p; }
    return make_str((const char *)M + p, s_len(p));
}

/* makes this string's characters its own, with room for cap, and returns them */
static uint32_t unshare(uint32_t self, uint32_t cap) {
    uint32_t p = LD32(self), len = s_len(p);
    int shared = REP(p) == empty_rep || *(int32_t *)(M + p - 4) > 0;
    if (!shared && s_cap(p) >= cap) return p;
    uint32_t grow = cap > s_cap(p) && cap < 2 * s_cap(p) ? 2 * s_cap(p) : cap;      /* grow geometrically */
    uint32_t q = rep_new(len, grow);
    memcpy(M + q, M + p, len + 1);
    rep_release(p);
    ST32(self, q);
    return q;
}

static void set_len(uint32_t p, uint32_t n) {
    if (REP(p) == empty_rep) return;
    ST32(p - 12, n); ST32(p - 4, 0); M[p + n] = 0;
}

static void s_assign(uint32_t self, const char *s, uint32_t n) {
    char *tmp = malloc(n + 1); memcpy(tmp, s, n);       /* s may be inside this string */
    uint32_t old = LD32(self);
    ST32(self, make_str(tmp, n));
    rep_release(old);
    free(tmp);
}

static void s_append(uint32_t self, const char *s, uint32_t n) {
    if (!n) return;
    char *tmp = malloc(n); memcpy(tmp, s, n);
    uint32_t p = LD32(self), len = s_len(p);
    p = unshare(self, len + n);
    memcpy(M + p + len, tmp, n);
    set_len(p, len + n);
    free(tmp);
}

/* string(const char *, const allocator &) */
IMP(__ZNSsC1EPKcRKSaIcE) { const char *s = STR(ARG(c, 1)); ST32(ARG(c, 0), make_str(s ? s : "", s ? (uint32_t)strlen(s) : 0)); }
IMP(__ZNSsC2EPKcRKSaIcE) { IMP___ZNSsC1EPKcRKSaIcE(c); }
/* string(const char *, size_type, const allocator &) */
IMP(__ZNSsC1EPKcmRKSaIcE) { ST32(ARG(c, 0), make_str(STR(ARG(c, 1)), ARG(c, 2))); }
IMP(__ZNSsC2EPKcmRKSaIcE) { IMP___ZNSsC1EPKcmRKSaIcE(c); }
/* string(const string &) */
IMP(__ZNSsC1ERKSs) { ST32(ARG(c, 0), share(LD32(ARG(c, 1)))); }
IMP(__ZNSsC2ERKSs) { IMP___ZNSsC1ERKSs(c); }
IMP(__ZNSsC1Ev) { ST32(ARG(c, 0), empty_rep + 12); }
IMP(__ZNSsC2Ev) { IMP___ZNSsC1Ev(c); }
IMP(__ZNSsD1Ev) { rep_release(LD32(ARG(c, 0))); }
IMP(__ZNSsD2Ev) { rep_release(LD32(ARG(c, 0))); }

IMP(__ZNSs6assignEPKcm) { uint32_t self = ARG(c, 0); s_assign(self, STR(ARG(c, 1)), ARG(c, 2)); RET(c, self); }
IMP(__ZNSs6assignERKSs) {
    uint32_t self = ARG(c, 0), other = LD32(ARG(c, 1)), old = LD32(self);
    if (other != old) { ST32(self, share(other)); rep_release(old); }
    RET(c, self);
}
IMP(__ZNSs6assignEPKc) { uint32_t self = ARG(c, 0); const char *s = STR(ARG(c, 1)); s_assign(self, s, (uint32_t)strlen(s)); RET(c, self); }
IMP(__ZNSsaSERKSs) { IMP___ZNSs6assignERKSs(c); }
IMP(__ZNSsaSEPKc) { IMP___ZNSs6assignEPKc(c); }
IMP(__ZNSs6appendEPKcm) { uint32_t self = ARG(c, 0); s_append(self, STR(ARG(c, 1)), ARG(c, 2)); RET(c, self); }
IMP(__ZNSs6appendEPKc) { uint32_t self = ARG(c, 0); const char *s = STR(ARG(c, 1)); s_append(self, s, (uint32_t)strlen(s)); RET(c, self); }
IMP(__ZNSs6appendERKSs) {
    uint32_t self = ARG(c, 0), o = LD32(ARG(c, 1));
    s_append(self, (const char *)M + o, s_len(o));
    RET(c, self);
}
IMP(__ZNSs9push_backEc) { char ch = (char)ARG(c, 1); s_append(ARG(c, 0), &ch, 1); }

/* makes the characters unshareable: the game is about to hand out a pointer or reference into them */
IMP(__ZNSs12_M_leak_hardEv) {
    uint32_t self = ARG(c, 0), p = LD32(self);
    if (REP(p) == empty_rep) return;
    p = unshare(self, s_len(p));
    ST32(p - 4, (uint32_t)-1);
}

/* replaces len1 characters at pos with room for len2 (the caller fills them in) */
IMP(__ZNSs9_M_mutateEmmm) {
    uint32_t self = ARG(c, 0), pos = ARG(c, 1), len1 = ARG(c, 2), len2 = ARG(c, 3);
    uint32_t p = LD32(self), old = s_len(p), nlen = old - len1 + len2, tail = old - pos - len1;
    if (!nlen && REP(p) != empty_rep) { rep_release(p); ST32(self, empty_rep + 12); return; }
    p = unshare(self, nlen);
    memmove(M + p + pos + len2, M + p + pos + len1, tail);
    set_len(p, nlen);
}

/* find(const char *s, size_type pos) const */
IMP(__ZNKSs4findEPKcm) {
    uint32_t p = LD32(ARG(c, 0)), len = s_len(p), pos = ARG(c, 2);
    const char *s = STR(ARG(c, 1)); size_t n = strlen(s);
    uint32_t r = (uint32_t)-1;
    if (n == 0) r = pos <= len ? pos : (uint32_t)-1;
    else for (uint32_t i = pos; i + n <= len; i++)
        if (!memcmp(M + p + i, s, n)) { r = i; break; }
    RET(c, r);
}
/* find(const char *s, size_type pos, size_type n) const */
IMP(__ZNKSs4findEPKcmm) {
    uint32_t p = LD32(ARG(c, 0)), len = s_len(p), pos = ARG(c, 2), n = ARG(c, 3);
    const char *s = STR(ARG(c, 1));
    uint32_t r = (uint32_t)-1;
    if (n == 0) r = pos <= len ? pos : (uint32_t)-1;
    else for (uint32_t i = pos; i + n <= len; i++)
        if (!memcmp(M + p + i, s, n)) { r = i; break; }
    RET(c, r);
}
IMP(__ZNKSs4findEcm) {
    uint32_t p = LD32(ARG(c, 0)), len = s_len(p), r = (uint32_t)-1;
    for (uint32_t i = ARG(c, 2); i < len; i++) if (M[p + i] == (uint8_t)ARG(c, 1)) { r = i; break; }
    RET(c, r);
}
IMP(__ZNKSs5rfindEcm) {
    uint32_t p = LD32(ARG(c, 0)), len = s_len(p), r = (uint32_t)-1;
    if (len) for (int64_t i = ARG(c, 2) < len ? ARG(c, 2) : len - 1; i >= 0; i--) if (M[p + i] == (uint8_t)ARG(c, 1)) { r = (uint32_t)i; break; }
    RET(c, r);
}

/* substr(pos, n): the result is returned in the memory r0 points to */
IMP(__ZNKSs6substrEmm) {
    uint32_t out = ARG(c, 0), p = LD32(ARG(c, 1)), len = s_len(p), pos = ARG(c, 2), n = ARG(c, 3);
    if (pos > len) rt_fatal(c, "std::string::substr: position %u past the end (%u)", pos, len);
    if (n > len - pos) n = len - pos;
    ST32(out, make_str((const char *)M + p + pos, n));
}

static int s_compare(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb) {
    int r = memcmp(a, b, na < nb ? na : nb);
    return r ? r : (int)(na - nb);
}
IMP(__ZNKSs7compareERKSs) {
    uint32_t a = LD32(ARG(c, 0)), b = LD32(ARG(c, 1));
    RET(c, (uint32_t)s_compare(M + a, s_len(a), M + b, s_len(b)));
}
IMP(__ZNKSs7compareEPKc) {
    uint32_t a = LD32(ARG(c, 0)); const char *s = STR(ARG(c, 1));
    RET(c, (uint32_t)s_compare(M + a, s_len(a), (const uint8_t *)s, (uint32_t)strlen(s)));
}

IMP(__ZSt20__throw_length_errorPKc) { rt_fatal(c, "std::length_error: %s", STR(ARG(c, 0))); }
IMP(__ZSt17__throw_bad_allocv) { rt_fatal(c, "std::bad_alloc"); }
IMP(__ZSt20__throw_out_of_rangePKc) { rt_fatal(c, "std::out_of_range: %s", STR(ARG(c, 0))); }

/* ------------------------------------------------------------------ list nodes: {next, prev} */
IMP(__ZNSt15_List_node_base4hookEPS_) {      /* inserts this before position */
    uint32_t self = ARG(c, 0), pos = ARG(c, 1), prev = LD32(pos + 4);
    ST32(self, pos); ST32(self + 4, prev);
    ST32(prev, self); ST32(pos + 4, self);
}
IMP(__ZNSt15_List_node_base6unhookEv) {
    uint32_t self = ARG(c, 0), next = LD32(self), prev = LD32(self + 4);
    ST32(prev, next); ST32(next + 4, prev);
}

/* ------------------------------------------------------------------ red-black trees
 * A node is {color (0 red, 1 black), parent, left, right}; the header holds the root in parent and
 * the leftmost and rightmost nodes in left and right, and the root's parent is the header. */
enum { RED = 0, BLACK = 1 };
#define COL(n) LD32(n)
#define PAR(n) LD32((n) + 4)
#define LEFT(n) LD32((n) + 8)
#define RIGHT(n) LD32((n) + 12)
#define SCOL(n, v) ST32(n, v)
#define SPAR(n, v) ST32((n) + 4, v)
#define SLEFT(n, v) ST32((n) + 8, v)
#define SRIGHT(n, v) ST32((n) + 12, v)

static uint32_t tree_min(uint32_t x) { while (LEFT(x)) x = LEFT(x); return x; }
static uint32_t tree_max(uint32_t x) { while (RIGHT(x)) x = RIGHT(x); return x; }

static uint32_t tree_increment(uint32_t x) {
    if (RIGHT(x)) return tree_min(RIGHT(x));
    uint32_t y = PAR(x);
    while (x == RIGHT(y)) { x = y; y = PAR(y); }
    if (RIGHT(x) != y) x = y;           /* past the end: x is the header */
    return x;
}

static uint32_t tree_decrement(uint32_t x) {
    if (COL(x) == RED && PAR(PAR(x)) == x) return RIGHT(x);      /* the header: the rightmost node */
    if (LEFT(x)) return tree_max(LEFT(x));
    uint32_t y = PAR(x);
    while (x == LEFT(y)) { x = y; y = PAR(y); }
    return y;
}

IMP(__ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base) { RET(c, tree_increment(ARG(c, 0))); }
IMP(__ZSt18_Rb_tree_incrementPKSt18_Rb_tree_node_base) { RET(c, tree_increment(ARG(c, 0))); }
IMP(__ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base) { RET(c, tree_decrement(ARG(c, 0))); }
IMP(__ZSt18_Rb_tree_decrementPKSt18_Rb_tree_node_base) { RET(c, tree_decrement(ARG(c, 0))); }

/* root is the address of the header's parent field */
static void rotate_left(uint32_t x, uint32_t root) {
    uint32_t y = RIGHT(x);
    SRIGHT(x, LEFT(y));
    if (LEFT(y)) SPAR(LEFT(y), x);
    SPAR(y, PAR(x));
    if (x == LD32(root)) ST32(root, y);
    else if (x == LEFT(PAR(x))) SLEFT(PAR(x), y);
    else SRIGHT(PAR(x), y);
    SLEFT(y, x);
    SPAR(x, y);
}

static void rotate_right(uint32_t x, uint32_t root) {
    uint32_t y = LEFT(x);
    SLEFT(x, RIGHT(y));
    if (RIGHT(y)) SPAR(RIGHT(y), x);
    SPAR(y, PAR(x));
    if (x == LD32(root)) ST32(root, y);
    else if (x == RIGHT(PAR(x))) SRIGHT(PAR(x), y);
    else SLEFT(PAR(x), y);
    SRIGHT(y, x);
    SPAR(x, y);
}

/* (bool insert_left, node x, node p, header &): links x as p's left or right child and rebalances */
IMP(__ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_) {
    int left = ARG(c, 0) & 0xff;
    uint32_t x = ARG(c, 1), p = ARG(c, 2), header = ARG(c, 3), root = header + 4;
    SPAR(x, p); SLEFT(x, 0); SRIGHT(x, 0); SCOL(x, RED);
    if (left) {
        SLEFT(p, x);
        if (p == header) { SPAR(header, x); SRIGHT(header, x); }
        else if (p == LEFT(header)) SLEFT(header, x);
    } else {
        SRIGHT(p, x);
        if (p == RIGHT(header)) SRIGHT(header, x);
    }
    while (x != LD32(root) && COL(PAR(x)) == RED) {
        uint32_t xp = PAR(x), xpp = PAR(xp);
        if (xp == LEFT(xpp)) {
            uint32_t y = RIGHT(xpp);
            if (y && COL(y) == RED) {
                SCOL(xp, BLACK); SCOL(y, BLACK); SCOL(xpp, RED); x = xpp;
            } else {
                if (x == RIGHT(xp)) { x = xp; rotate_left(x, root); xp = PAR(x); }
                SCOL(xp, BLACK); SCOL(xpp, RED);
                rotate_right(xpp, root);
            }
        } else {
            uint32_t y = LEFT(xpp);
            if (y && COL(y) == RED) {
                SCOL(xp, BLACK); SCOL(y, BLACK); SCOL(xpp, RED); x = xpp;
            } else {
                if (x == LEFT(xp)) { x = xp; rotate_right(x, root); xp = PAR(x); }
                SCOL(xp, BLACK); SCOL(xpp, RED);
                rotate_left(xpp, root);
            }
        }
    }
    SCOL(LD32(root), BLACK);
}

/* (node z, header &): unlinks z, rebalances and returns the node to free (z) */
IMP(__ZSt28_Rb_tree_rebalance_for_erasePSt18_Rb_tree_node_baseRS_) {
    uint32_t z = ARG(c, 0), header = ARG(c, 1), root = header + 4;
    uint32_t leftmost = header + 8, rightmost = header + 12;
    uint32_t y = z, x, xp;
    if (!LEFT(y)) x = RIGHT(y);
    else if (!RIGHT(y)) x = LEFT(y);
    else { y = tree_min(RIGHT(y)); x = RIGHT(y); }
    if (y != z) {
        /* y, z's successor, takes z's place */
        SPAR(LEFT(z), y);
        SLEFT(y, LEFT(z));
        if (y != RIGHT(z)) {
            xp = PAR(y);
            if (x) SPAR(x, PAR(y));
            SLEFT(PAR(y), x);
            SRIGHT(y, RIGHT(z));
            SPAR(RIGHT(z), y);
        } else xp = y;
        if (LD32(root) == z) ST32(root, y);
        else if (LEFT(PAR(z)) == z) SLEFT(PAR(z), y);
        else SRIGHT(PAR(z), y);
        SPAR(y, PAR(z));
        uint32_t t = COL(y); SCOL(y, COL(z)); SCOL(z, t);
        y = z;          /* y is now the node actually removed */
    } else {
        xp = PAR(y);
        if (x) SPAR(x, PAR(y));
        if (LD32(root) == z) ST32(root, x);
        else if (LEFT(PAR(z)) == z) SLEFT(PAR(z), x);
        else SRIGHT(PAR(z), x);
        if (LD32(leftmost) == z) ST32(leftmost, !RIGHT(z) ? PAR(z) : tree_min(x));
        if (LD32(rightmost) == z) ST32(rightmost, !LEFT(z) ? PAR(z) : tree_max(x));
    }
    if (COL(y) != RED) {
        while (x != LD32(root) && (!x || COL(x) == BLACK)) {
            if (x == LEFT(xp)) {
                uint32_t w = RIGHT(xp);
                if (COL(w) == RED) { SCOL(w, BLACK); SCOL(xp, RED); rotate_left(xp, root); w = RIGHT(xp); }
                if ((!LEFT(w) || COL(LEFT(w)) == BLACK) && (!RIGHT(w) || COL(RIGHT(w)) == BLACK)) {
                    SCOL(w, RED); x = xp; xp = PAR(xp);
                } else {
                    if (!RIGHT(w) || COL(RIGHT(w)) == BLACK) {
                        SCOL(LEFT(w), BLACK); SCOL(w, RED); rotate_right(w, root); w = RIGHT(xp);
                    }
                    SCOL(w, COL(xp)); SCOL(xp, BLACK);
                    if (RIGHT(w)) SCOL(RIGHT(w), BLACK);
                    rotate_left(xp, root);
                    break;
                }
            } else {
                uint32_t w = LEFT(xp);
                if (COL(w) == RED) { SCOL(w, BLACK); SCOL(xp, RED); rotate_right(xp, root); w = LEFT(xp); }
                if ((!RIGHT(w) || COL(RIGHT(w)) == BLACK) && (!LEFT(w) || COL(LEFT(w)) == BLACK)) {
                    SCOL(w, RED); x = xp; xp = PAR(xp);
                } else {
                    if (!LEFT(w) || COL(LEFT(w)) == BLACK) {
                        SCOL(RIGHT(w), BLACK); SCOL(w, RED); rotate_left(w, root); w = LEFT(xp);
                    }
                    SCOL(w, COL(xp)); SCOL(xp, BLACK);
                    if (LEFT(w)) SCOL(LEFT(w), BLACK);
                    rotate_right(xp, root);
                    break;
                }
            }
        }
        if (x) SCOL(x, BLACK);
    }
    RET(c, y);
}

/* ------------------------------------------------------------------ std::stringstream (for formatting)
 * The object's real layout is the library's own business: the game only constructs it, writes to it
 * through the stream operators and reads it back with str(). So each one is a host buffer, found by
 * the address range of the object (the operators get the ostream inside it, not its start). */
#define SS_SIZE 0x100
typedef struct { uint32_t addr; char *buf; size_t len; } SStream;
static SStream sstreams[64];
static pthread_mutex_t ss_lock = PTHREAD_MUTEX_INITIALIZER;

static SStream *ss_find(uint32_t a) {
    for (int i = 0; i < 64; i++)
        if (sstreams[i].addr && sstreams[i].addr <= a && a < sstreams[i].addr + SS_SIZE) return &sstreams[i];
    return NULL;
}

static void ss_write(CPU *c, uint32_t at, const char *s, size_t n) {
    pthread_mutex_lock(&ss_lock);
    SStream *ss = ss_find(at);
    if (!ss) { pthread_mutex_unlock(&ss_lock); rt_fatal(c, "a stream write to %08x, which is not a stringstream", at); }
    ss->buf = realloc(ss->buf, ss->len + n + 1);
    memcpy(ss->buf + ss->len, s, n);
    ss->len += n; ss->buf[ss->len] = 0;
    pthread_mutex_unlock(&ss_lock);
}

IMP(__ZNSt18basic_stringstreamIcSt11char_traitsIcESaIcEEC1ESt13_Ios_Openmode) {
    uint32_t a = ARG(c, 0);
    pthread_mutex_lock(&ss_lock);
    SStream *ss = ss_find(a);
    if (!ss) for (int i = 0; i < 64; i++) if (!sstreams[i].addr) { ss = &sstreams[i]; break; }
    if (!ss) { pthread_mutex_unlock(&ss_lock); rt_fatal(c, "too many stringstreams"); }
    free(ss->buf);
    *ss = (SStream){a, NULL, 0};
    pthread_mutex_unlock(&ss_lock);
}
IMP(__ZNSt18basic_stringstreamIcSt11char_traitsIcESaIcEEC2ESt13_Ios_Openmode) { IMP___ZNSt18basic_stringstreamIcSt11char_traitsIcESaIcEEC1ESt13_Ios_Openmode(c); }
IMP(__ZNSt19basic_ostringstreamIcSt11char_traitsIcESaIcEEC1ESt13_Ios_Openmode) { IMP___ZNSt18basic_stringstreamIcSt11char_traitsIcESaIcEEC1ESt13_Ios_Openmode(c); }

static void ss_destroy(uint32_t a) {
    pthread_mutex_lock(&ss_lock);
    SStream *ss = ss_find(a);
    if (ss) { free(ss->buf); *ss = (SStream){0}; }
    pthread_mutex_unlock(&ss_lock);
}
IMP(__ZNSt18basic_stringstreamIcSt11char_traitsIcESaIcEED1Ev) { ss_destroy(ARG(c, 0)); }
IMP(__ZNSt18basic_stringstreamIcSt11char_traitsIcESaIcEED2Ev) { ss_destroy(ARG(c, 0)); }
IMP(__ZNSt19basic_ostringstreamIcSt11char_traitsIcESaIcEED1Ev) { ss_destroy(ARG(c, 0)); }

/* stringbuf::str() const, or the stream's str(): a new string in the memory r0 points to */
static void ss_str(CPU *c) {
    uint32_t out = ARG(c, 0), self = ARG(c, 1);
    pthread_mutex_lock(&ss_lock);
    SStream *ss = ss_find(self);
    ST32(out, ss && ss->len ? make_str(ss->buf, (uint32_t)ss->len) : empty_rep + 12);
    pthread_mutex_unlock(&ss_lock);
}
IMP(__ZNKSt15basic_stringbufIcSt11char_traitsIcESaIcEE3strEv) { ss_str(c); }
IMP(__ZNKSt18basic_stringstreamIcSt11char_traitsIcESaIcEE3strEv) { ss_str(c); }
IMP(__ZNKSt19basic_ostringstreamIcSt11char_traitsIcESaIcEE3strEv) { ss_str(c); }

/* operator<<(ostream &, const char *) */
IMP(__ZStlsISt11char_traitsIcEERSt13basic_ostreamIcT_ES5_PKc) {
    uint32_t os = ARG(c, 0); const char *s = STR(ARG(c, 1));
    if (s) ss_write(c, os, s, strlen(s));
    RET(c, os);
}
IMP(__ZNSolsEi) { char b[16]; uint32_t os = ARG(c, 0); ss_write(c, os, b, (size_t)snprintf(b, sizeof b, "%d", (int32_t)ARG(c, 1))); RET(c, os); }
IMP(__ZNSolsEj) { char b[16]; uint32_t os = ARG(c, 0); ss_write(c, os, b, (size_t)snprintf(b, sizeof b, "%u", ARG(c, 1))); RET(c, os); }
IMP(__ZNSo9_M_insertImEERSoT_) { char b[16]; uint32_t os = ARG(c, 0); ss_write(c, os, b, (size_t)snprintf(b, sizeof b, "%u", ARG(c, 1))); RET(c, os); }
IMP(__ZNSo9_M_insertIlEERSoT_) { char b[16]; uint32_t os = ARG(c, 0); ss_write(c, os, b, (size_t)snprintf(b, sizeof b, "%d", (int32_t)ARG(c, 1))); RET(c, os); }
IMP(__ZNSo9_M_insertIdEERSoT_) { char b[40]; uint32_t os = ARG(c, 0); ss_write(c, os, b, (size_t)snprintf(b, sizeof b, "%g", ARGD(c, 2))); RET(c, os); }

/* ------------------------------------------------------------------ exceptions
 * Recompiled code has no unwinder yet, so a C++ throw ends the game with the exception's type named. */
IMP(___cxa_allocate_exception) { RET(c, gcalloc(1, ARG(c, 0) + 128) + 128); }
IMP(___cxa_free_exception) { gfree(ARG(c, 0) - 128); }
IMP(___cxa_throw) {
    uint32_t ti = ARG(c, 1), name = ti ? LD32(ti + 4) : 0;
    rt_fatal(c, "the game threw a C++ exception (%s), which the native player cannot catch yet", name ? STR(name) : "?");
}
IMP(___cxa_rethrow) { rt_fatal(c, "the game rethrew a C++ exception, which the native player cannot catch yet"); }
IMP(___cxa_begin_catch) { RET(c, ARG(c, 0)); }
IMP(___cxa_end_catch) { (void)c; }

void cxx_setup(void) {
    extern void rt_define_data(const char *name, uint32_t addr);
    empty_rep = gcalloc(1, 16);
    rt_define_data("__ZNSs4_Rep20_S_empty_rep_storageE", empty_rep);
}
