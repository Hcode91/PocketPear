/* The C library, for the guest: strings, memory, stdio, files, maths, time. */
#include "rt.h"
#include <ctype.h>
#include <math.h>
#include <strings.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <utime.h>

#define IMP(n) void IMP_##n(CPU *c)

/* ------------------------------------------------------------------ errno */
static __thread uint32_t errno_slot;
static void set_errno(int e) {
    if (!errno_slot) errno_slot = gmalloc(4);
    /* host and guest (Darwin) agree on the common values below 35 */
    ST32(errno_slot, (uint32_t)e);
}
IMP(___error) { if (!errno_slot) errno_slot = gmalloc(4); RET(c, errno_slot); }

/* ------------------------------------------------------------------ memory and strings */
IMP(_malloc) { RET(c, gmalloc(ARG(c, 0))); }
IMP(_calloc) { RET(c, gcalloc(ARG(c, 0), ARG(c, 1))); }
IMP(_realloc) { RET(c, grealloc(ARG(c, 0), ARG(c, 1))); }
IMP(_free) { gfree(ARG(c, 0)); }
IMP(_memcpy) { memmove(PTR(ARG(c, 0)), PTR(ARG(c, 1)), ARG(c, 2)); }
IMP(_memmove) { memmove(PTR(ARG(c, 0)), PTR(ARG(c, 1)), ARG(c, 2)); }
IMP(_memset) { memset(PTR(ARG(c, 0)), (int)ARG(c, 1), ARG(c, 2)); }
IMP(_memcmp) { RET(c, (uint32_t)memcmp(PTR(ARG(c, 0)), PTR(ARG(c, 1)), ARG(c, 2))); }
IMP(_strlen) { RET(c, (uint32_t)strlen(STR(ARG(c, 0)))); }
IMP(_strcmp) { RET(c, (uint32_t)strcmp(STR(ARG(c, 0)), STR(ARG(c, 1)))); }
IMP(_strncmp) { RET(c, (uint32_t)strncmp(STR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2))); }
IMP(_strncasecmp) { RET(c, (uint32_t)strncasecmp(STR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2))); }
IMP(_strcpy) { strcpy((char *)PTR(ARG(c, 0)), STR(ARG(c, 1))); }
IMP(_strncpy) { strncpy((char *)PTR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2)); }
IMP(_strcat) { strcat((char *)PTR(ARG(c, 0)), STR(ARG(c, 1))); }
IMP(_strncat) { strncat((char *)PTR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2)); }
static size_t my_strlcpy(char *d, const char *s, size_t n) {
    size_t l = strlen(s);
    if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; }
    return l;
}
IMP(_strlcpy) { RET(c, (uint32_t)my_strlcpy((char *)PTR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2))); }
IMP(_strlcat) {
    char *d = (char *)PTR(ARG(c, 0)); size_t n = ARG(c, 2), l = strnlen(d, n);
    RET(c, (uint32_t)(l + (l < n ? my_strlcpy(d + l, STR(ARG(c, 1)), n - l) : strlen(STR(ARG(c, 1))))));
}
static uint32_t sresult(const char *base, uint32_t gbase, const char *p) { return p ? gbase + (uint32_t)(p - base) : 0; }
IMP(_strchr) { const char *s = STR(ARG(c, 0)); RET(c, sresult(s, ARG(c, 0), strchr(s, (int)ARG(c, 1)))); }
IMP(_strrchr) { const char *s = STR(ARG(c, 0)); RET(c, sresult(s, ARG(c, 0), strrchr(s, (int)ARG(c, 1)))); }
IMP(_strstr) { const char *s = STR(ARG(c, 0)); RET(c, sresult(s, ARG(c, 0), strstr(s, STR(ARG(c, 1))))); }
IMP(_strcspn) { RET(c, (uint32_t)strcspn(STR(ARG(c, 0)), STR(ARG(c, 1)))); }
static __thread uint32_t strtok_next;
IMP(_strtok) {
    uint32_t s = ARG(c, 0) ? ARG(c, 0) : strtok_next;
    const char *delim = STR(ARG(c, 1));
    if (!s) { RET(c, 0); return; }
    while (M[s] && strchr(delim, M[s])) s++;
    if (!M[s]) { strtok_next = 0; RET(c, 0); return; }
    uint32_t e = s;
    while (M[e] && !strchr(delim, M[e])) e++;
    if (M[e]) { M[e] = 0; strtok_next = e + 1; } else strtok_next = 0;
    RET(c, s);
}
static uint32_t errbuf;
IMP(_strerror) {
    if (!errbuf) errbuf = gmalloc(256);
    my_strlcpy((char *)PTR(errbuf), strerror((int)ARG(c, 0)), 256);
    RET(c, errbuf);
}
IMP(_atoi) { RET(c, (uint32_t)atoi(STR(ARG(c, 0)))); }
IMP(_atof) { RETD(c, atof(STR(ARG(c, 0)))); }
IMP(_strtod) {
    const char *s = STR(ARG(c, 0)); char *e;
    double d = strtod(s, &e);
    if (ARG(c, 1)) ST32(ARG(c, 1), ARG(c, 0) + (uint32_t)(e - s));
    RETD(c, d);
}
IMP(___tolower) { RET(c, (uint32_t)tolower((int)ARG(c, 0))); }
IMP(___toupper) { RET(c, (uint32_t)toupper((int)ARG(c, 0))); }
/* Darwin ctype rune flags */
#define CT_A 0x100u
#define CT_C 0x200u
#define CT_D 0x400u
#define CT_G 0x800u
#define CT_L 0x1000u
#define CT_P 0x2000u
#define CT_S 0x4000u
#define CT_U 0x8000u
#define CT_X 0x10000u
#define CT_B 0x20000u
#define CT_R 0x40000u
static uint32_t rune_flags(int ch) {
    uint32_t f = 0;
    if (ch < 0 || ch > 255) return 0;
    if (isalpha(ch)) f |= CT_A; if (iscntrl(ch)) f |= CT_C; if (isdigit(ch)) f |= CT_D;
    if (isgraph(ch)) f |= CT_G; if (islower(ch)) f |= CT_L; if (ispunct(ch)) f |= CT_P;
    if (isspace(ch)) f |= CT_S; if (isupper(ch)) f |= CT_U; if (isxdigit(ch)) f |= CT_X;
    if (isblank(ch)) f |= CT_B; if (isprint(ch)) f |= CT_R;
    return f;
}
IMP(___maskrune) { RET(c, rune_flags((int)ARG(c, 0)) & ARG(c, 1)); }

/* _DefaultRuneLocale: the game indexes __runetype[ch] directly (offset 52) for ch < 256 */
uint32_t make_rune_locale(void) {
    uint32_t loc = gcalloc(1, 52 + 4 * 256 + 4 * 256 * 2 + 64);
    memcpy(M + loc, "RuneMagA", 8);
    for (int ch = 0; ch < 256; ch++) {
        ST32(loc + 52 + 4 * ch, rune_flags(ch));
        ST32(loc + 52 + 1024 + 4 * ch, (uint32_t)tolower(ch));
        ST32(loc + 52 + 2048 + 4 * ch, (uint32_t)toupper(ch));
    }
    return loc;
}

/* ------------------------------------------------------------------ formatted output */
typedef struct { CPU *c; int reg; uint32_t mem; } ArgCursor;   /* reg < 4: in registers */
static uint32_t next32(ArgCursor *a) {
    if (a->reg >= 0 && a->reg < 4) return a->c->r[a->reg++];
    uint32_t v = LD32(a->mem); a->mem += 4; return v;
}
static double nextd(ArgCursor *a) {
    uint64_t lo = next32(a), hi = next32(a);
    uint64_t v = lo | hi << 32; double d; memcpy(&d, &v, 8); return d;
}
static ArgCursor regs_from(CPU *c, int first) {
    ArgCursor a = {c, first, c->r[13]};
    if (first >= 4) { a.reg = -1; a.mem = c->r[13] + 4 * (first - 4); }
    return a;
}
static ArgCursor va_from(uint32_t va) { ArgCursor a = {NULL, -1, va}; return a; }

/* formats into a growing host buffer */
typedef struct { char *s; size_t n, cap; } Buf;
static void bput(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->s = realloc(b->s, b->cap); }
    memcpy(b->s + b->n, s, n); b->n += n; b->s[b->n] = 0;
}

char *guest_format(const char *fmt, ArgCursor *a) {
    Buf b = {0};
    bput(&b, "", 0);
    char spec[64], tmp[512];
    while (*fmt) {
        if (*fmt != '%') { const char *p = strchr(fmt, '%'); size_t n = p ? (size_t)(p - fmt) : strlen(fmt); bput(&b, fmt, n); fmt += n; continue; }
        if (fmt[1] == '%') { bput(&b, "%", 1); fmt += 2; continue; }
        /* copy the spec, dropping length modifiers, then add our own */
        size_t k = 0; spec[k++] = *fmt++;
        int longs = 0, half = 0;
        while (*fmt && strchr("-+ #0123456789.*", *fmt) && k < 40) {
            if (*fmt == '*') { k += (size_t)snprintf(spec + k, 12, "%d", (int)next32(a)); fmt++; continue; }
            spec[k++] = *fmt++;
        }
        while (*fmt && strchr("hlqLjzt", *fmt)) {
            if (*fmt == 'l' || *fmt == 'q' || *fmt == 'j') longs++;
            if (*fmt == 'q') longs++;
            if (*fmt == 'h') half++;
            fmt++;
        }
        char conv = *fmt ? *fmt++ : 0;
        int n = 0;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
            if (longs >= 2) {
                uint64_t v = next32(a); v |= (uint64_t)next32(a) << 32;
                spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = conv; spec[k] = 0;
                n = snprintf(tmp, sizeof tmp, spec, v);
            } else {
                uint32_t v = next32(a);
                spec[k++] = conv; spec[k] = 0;
                if (conv == 'd' || conv == 'i') n = snprintf(tmp, sizeof tmp, spec, (int)v);
                else n = snprintf(tmp, sizeof tmp, spec, v);
            }
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double d = nextd(a);
            spec[k++] = conv; spec[k] = 0;
            n = snprintf(tmp, sizeof tmp, spec, d);
            break;
        }
        case 's': {
            uint32_t p = next32(a);
            spec[k++] = 's'; spec[k] = 0;
            const char *s = p ? STR(p) : "(null)";
            int need = snprintf(NULL, 0, spec, s);
            char *big = malloc((size_t)need + 1);
            snprintf(big, (size_t)need + 1, spec, s);
            bput(&b, big, (size_t)need); free(big);
            continue;
        }
        case 'p':
            n = snprintf(tmp, sizeof tmp, "0x%x", next32(a));
            break;
        case 'n': next32(a); break;
        case '@': {   /* an object: its description */
            uint32_t o = next32(a);
            extern const char *object_text(uint32_t o);
            const char *t = object_text(o);
            bput(&b, t, strlen(t));
            continue;
        }
        default: tmp[0] = conv; n = 1; break;
        }
        (void)half;
        if (n > 0) bput(&b, tmp, (size_t)(n < (int)sizeof tmp ? n : (int)sizeof tmp - 1));
    }
    return b.s;
}

#ifdef __ANDROID__
#include <android/log.h>
static void out_console(const char *s) { __android_log_write(ANDROID_LOG_INFO, "PocketPearNative.game", s); }
#else
static void out_console(const char *s) { fputs(s, stdout); fflush(stdout); }
#endif

IMP(_printf) { ArgCursor a = regs_from(c, 1); char *s = guest_format(STR(ARG(c, 0)), &a); out_console(s); RET(c, (uint32_t)strlen(s)); free(s); }
IMP(_vprintf) { ArgCursor a = va_from(ARG(c, 1)); char *s = guest_format(STR(ARG(c, 0)), &a); out_console(s); RET(c, (uint32_t)strlen(s)); free(s); }
IMP(_puts) { out_console(STR(ARG(c, 0))); RET(c, 1); }
IMP(_perror) { rt_log("perror: %s", STR(ARG(c, 0))); }
static void store_str(uint32_t dst, uint32_t n, const char *s) {
    if (n) { size_t l = strlen(s); if (l >= n) l = n - 1; memcpy(M + dst, s, l); M[dst + l] = 0; }
}
IMP(___sprintf_chk) { ArgCursor a = regs_from(c, 4); char *s = guest_format(STR(ARG(c, 3)), &a); strcpy((char *)PTR(ARG(c, 0)), s); RET(c, (uint32_t)strlen(s)); free(s); }
IMP(_sprintf) { ArgCursor a = regs_from(c, 2); char *s = guest_format(STR(ARG(c, 1)), &a); strcpy((char *)PTR(ARG(c, 0)), s); RET(c, (uint32_t)strlen(s)); free(s); }
IMP(_snprintf) { ArgCursor a = regs_from(c, 3); char *s = guest_format(STR(ARG(c, 2)), &a); store_str(ARG(c, 0), ARG(c, 1), s); RET(c, (uint32_t)strlen(s)); free(s); }
IMP(_vsnprintf) { ArgCursor a = va_from(ARG(c, 3)); char *s = guest_format(STR(ARG(c, 2)), &a); store_str(ARG(c, 0), ARG(c, 1), s); RET(c, (uint32_t)strlen(s)); free(s); }

/* ------------------------------------------------------------------ scanf: pointer args only */
static int guest_scan(const char *str, const char *fmt, ArgCursor *a) {
    /* rewrite %l<int> (32-bit long on the guest) to %<int>; count the pointers */
    char f2[1024]; size_t k = 0; int nptr = 0;
    for (const char *p = fmt; *p && k < sizeof f2 - 4; p++) {
        f2[k++] = *p;
        if (*p != '%') continue;
        p++;
        if (*p == '%') { f2[k++] = '%'; continue; }
        int suppress = 0;
        if (*p == '*') { suppress = 1; f2[k++] = *p++; }
        while (isdigit((unsigned char)*p)) f2[k++] = *p++;
        int l = 0;
        while (*p == 'l' || *p == 'h' || *p == 'q') { if (*p == 'l') l++; else if (*p == 'q') l += 2; else f2[k++] = *p; p++; }
        if (*p == '[') { while (*p && *p != ']') f2[k++] = *p++; if (*p) f2[k++] = *p; }
        else {
            if (strchr("eEfgG", *p) && l) f2[k++] = 'l';
            else if (l >= 2) { f2[k++] = 'l'; f2[k++] = 'l'; }
            f2[k++] = *p;
        }
        if (!suppress) nptr++;
    }
    f2[k] = 0;
    void *ptrs[24] = {0};
    for (int i = 0; i < nptr && i < 24; i++) ptrs[i] = PTR(next32(a));
    return sscanf(str, f2, ptrs[0], ptrs[1], ptrs[2], ptrs[3], ptrs[4], ptrs[5], ptrs[6], ptrs[7],
                  ptrs[8], ptrs[9], ptrs[10], ptrs[11], ptrs[12], ptrs[13], ptrs[14], ptrs[15],
                  ptrs[16], ptrs[17], ptrs[18], ptrs[19], ptrs[20], ptrs[21], ptrs[22], ptrs[23]);
}
IMP(_sscanf) { ArgCursor a = regs_from(c, 2); RET(c, (uint32_t)guest_scan(STR(ARG(c, 0)), STR(ARG(c, 1)), &a)); }
IMP(_vsscanf) { ArgCursor a = va_from(ARG(c, 2)); RET(c, (uint32_t)guest_scan(STR(ARG(c, 0)), STR(ARG(c, 1)), &a)); }

/* ------------------------------------------------------------------ files */
char rt_bundle_path[1024], rt_documents_path[1024];

/* Guest paths are host paths: the bundle and Documents folders are given to the game as they are. */
const char *host_path(const char *guest, char *buf, size_t n) {
    my_strlcpy(buf, guest, n);
    static int verbose = -1;
    if (verbose < 0) verbose = getenv("PPN_FILES") != NULL;
    if (verbose) rt_log("[file] %s", guest);
    return buf;
}

#define MAXFILES 256
static FILE *files[MAXFILES];
static uint32_t file_handles[MAXFILES];      /* guest FILE* for each slot */
static pthread_mutex_t file_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *host_file(uint32_t g) {
    for (int i = 0; i < MAXFILES; i++) if (file_handles[i] == g && g) return files[i];
    return NULL;
}
uint32_t guest_stdin, guest_stdout, guest_stderr;
static uint32_t wrap_file(FILE *f) {
    pthread_mutex_lock(&file_lock);
    for (int i = 0; i < MAXFILES; i++) if (!file_handles[i]) {
        files[i] = f; file_handles[i] = gcalloc(1, 88);
        uint32_t g = file_handles[i];
        pthread_mutex_unlock(&file_lock);
        return g;
    }
    pthread_mutex_unlock(&file_lock);
    return 0;
}
void libc_setup_stdio(void) {
    guest_stdin = wrap_file(stdin); guest_stdout = wrap_file(stdout); guest_stderr = wrap_file(stderr);
}
IMP(_fopen) {
    char p[1024];
    FILE *f = fopen(host_path(STR(ARG(c, 0)), p, sizeof p), STR(ARG(c, 1)));
    if (!f) { set_errno(errno); RET(c, 0); return; }
    RET(c, wrap_file(f));
}
IMP(_fclose) {
    uint32_t g = ARG(c, 0);
    pthread_mutex_lock(&file_lock);
    for (int i = 0; i < MAXFILES; i++) if (file_handles[i] == g && g) {
        fclose(files[i]); files[i] = NULL; file_handles[i] = 0; gfree(g);
    }
    pthread_mutex_unlock(&file_lock);
    RET(c, 0);
}
IMP(_fread) { FILE *f = host_file(ARG(c, 3)); RET(c, f ? (uint32_t)fread(PTR(ARG(c, 0)), ARG(c, 1), ARG(c, 2), f) : 0); }
IMP(_fwrite) { FILE *f = host_file(ARG(c, 3)); RET(c, f ? (uint32_t)fwrite(PTR(ARG(c, 0)), ARG(c, 1), ARG(c, 2), f) : 0); }
IMP(_fseek) { FILE *f = host_file(ARG(c, 0)); RET(c, f ? (uint32_t)fseek(f, (int32_t)ARG(c, 1), (int)ARG(c, 2)) : (uint32_t)-1); }
IMP(_ftell) { FILE *f = host_file(ARG(c, 0)); RET(c, f ? (uint32_t)ftell(f) : (uint32_t)-1); }
IMP(_feof) { FILE *f = host_file(ARG(c, 0)); RET(c, f ? (uint32_t)feof(f) : 1); }
IMP(_ferror) { FILE *f = host_file(ARG(c, 0)); RET(c, f ? (uint32_t)ferror(f) : 1); }
IMP(_clearerr) { FILE *f = host_file(ARG(c, 0)); if (f) clearerr(f); }
IMP(_fflush) { FILE *f = host_file(ARG(c, 0)); if (f) fflush(f); else fflush(NULL); RET(c, 0); }
IMP(_fgetc) { FILE *f = host_file(ARG(c, 0)); RET(c, f ? (uint32_t)fgetc(f) : (uint32_t)-1); }
IMP(_fputc) { FILE *f = host_file(ARG(c, 1)); RET(c, f ? (uint32_t)fputc((int)ARG(c, 0), f) : (uint32_t)-1); }
IMP(_fputs) { FILE *f = host_file(ARG(c, 1)); RET(c, f ? (uint32_t)fputs(STR(ARG(c, 0)), f) : (uint32_t)-1); }
IMP(_fileno) { FILE *f = host_file(ARG(c, 0)); RET(c, f ? (uint32_t)fileno(f) : (uint32_t)-1); }
IMP(_fprintf) {
    ArgCursor a = regs_from(c, 2); char *s = guest_format(STR(ARG(c, 1)), &a);
    FILE *f = host_file(ARG(c, 0)); if (f) fputs(s, f);
    RET(c, (uint32_t)strlen(s)); free(s);
}

/* iOS struct stat (64-bit inodes, as iOS always had): 108 bytes */
static void put_stat(uint32_t g, struct stat *st) {
    memset(M + g, 0, 108);
    ST32(g + 0, (uint32_t)st->st_dev);
    ST16(g + 4, st->st_mode);
    ST16(g + 6, (uint32_t)st->st_nlink);
    ST32(g + 8, (uint32_t)st->st_ino); ST32(g + 12, (uint32_t)((uint64_t)st->st_ino >> 32));
    ST32(g + 16, st->st_uid);
    ST32(g + 20, st->st_gid);
    ST32(g + 28, (uint32_t)st->st_atime);
    ST32(g + 36, (uint32_t)st->st_mtime);
    ST32(g + 44, (uint32_t)st->st_ctime);
    ST32(g + 52, (uint32_t)st->st_mtime);
    ST32(g + 60, (uint32_t)st->st_size);
    ST32(g + 64, (uint32_t)((uint64_t)st->st_size >> 32));
    ST32(g + 68, (uint32_t)st->st_blocks);
    ST32(g + 76, (uint32_t)st->st_blksize);
}
IMP(_stat) {
    char p[1024]; struct stat st;
    if (stat(host_path(STR(ARG(c, 0)), p, sizeof p), &st)) { set_errno(errno); RET(c, (uint32_t)-1); return; }
    put_stat(ARG(c, 1), &st); RET(c, 0);
}
IMP(_fstat) {
    struct stat st;
    if (fstat((int)ARG(c, 0), &st)) { set_errno(errno); RET(c, (uint32_t)-1); return; }
    put_stat(ARG(c, 1), &st); RET(c, 0);
}
IMP(_mkdir) { char p[1024]; int r = mkdir(host_path(STR(ARG(c, 0)), p, sizeof p), ARG(c, 1)); if (r) set_errno(errno); RET(c, (uint32_t)r); }
IMP(_chdir) { char p[1024]; int r = chdir(host_path(STR(ARG(c, 0)), p, sizeof p)); if (r) set_errno(errno); RET(c, (uint32_t)r); }
IMP(_remove) { char p[1024]; RET(c, (uint32_t)remove(host_path(STR(ARG(c, 0)), p, sizeof p))); }
IMP(_utimes) { RET(c, 0); }
IMP(_read) { long r = read((int)ARG(c, 0), PTR(ARG(c, 1)), ARG(c, 2)); if (r < 0) set_errno(errno); RET(c, (uint32_t)r); }
IMP(_write) { long r = write((int)ARG(c, 0), PTR(ARG(c, 1)), ARG(c, 2)); if (r < 0) set_errno(errno); RET(c, (uint32_t)r); }
IMP(_close) { RET(c, (uint32_t)close((int)ARG(c, 0))); }
IMP(_open) {        /* Darwin's O_CREAT/O_TRUNC/O_EXCL/O_APPEND bits differ from Linux's */
    char p[1024]; uint32_t f = ARG(c, 1);
    int fl = (int)(f & 3) | (f & 0x200 ? O_CREAT : 0) | (f & 0x400 ? O_TRUNC : 0) | (f & 0x800 ? O_EXCL : 0) | (f & 8 ? O_APPEND : 0);
    int r = open(host_path(STR(ARG(c, 0)), p, sizeof p), fl, (int)(ARG(c, 2) & 0777));
    if (r < 0) set_errno(errno);
    RET(c, (uint32_t)r);
}
IMP(_lseek) { long r = lseek((int)ARG(c, 0), (off_t)(int64_t)ARG64(c, 1), (int)ARG(c, 3)); if (r < 0) set_errno(errno); RET64(c, (uint64_t)r); }
IMP(_mktemp) { RET(c, ARG(c, 0)); }

/* directories: guest DIR* holds a Darwin struct dirent */
#define MAXDIRS 64
static DIR *dirs[MAXDIRS];
static uint32_t dir_handles[MAXDIRS];
IMP(_opendir) {
    char p[1024];
    DIR *d = opendir(host_path(STR(ARG(c, 0)), p, sizeof p));
    if (!d) { set_errno(errno); RET(c, 0); return; }
    for (int i = 0; i < MAXDIRS; i++) if (!dir_handles[i]) {
        dirs[i] = d; dir_handles[i] = gcalloc(1, 1048 + 32); RET(c, dir_handles[i]); return;
    }
    closedir(d); RET(c, 0);
}
IMP(_readdir) {
    uint32_t g = ARG(c, 0);
    for (int i = 0; i < MAXDIRS; i++) if (dir_handles[i] == g && g) {
        struct dirent *e = readdir(dirs[i]);
        if (!e) { RET(c, 0); return; }
        uint32_t de = g + 16;
        /* iOS: d_ino u64, d_seekoff u64, d_reclen u16, d_namlen u16, d_type u8, d_name[1024] */
        ST32(de, (uint32_t)e->d_ino); ST32(de + 4, 0); ST32(de + 8, 0); ST32(de + 12, 0);
        ST16(de + 16, 1048);
        size_t l = strlen(e->d_name); if (l > 1023) l = 1023;
        ST16(de + 18, (uint32_t)l);
        M[de + 20] = e->d_type == DT_DIR ? 4 : e->d_type == DT_REG ? 8 : e->d_type;
        memcpy(M + de + 21, e->d_name, l); M[de + 21 + l] = 0;
        RET(c, de); return;
    }
    RET(c, 0);
}
IMP(_closedir) {
    uint32_t g = ARG(c, 0);
    for (int i = 0; i < MAXDIRS; i++) if (dir_handles[i] == g && g) { closedir(dirs[i]); gfree(g); dir_handles[i] = 0; }
    RET(c, 0);
}
IMP(_getenv) { RET(c, 0); }

/* ------------------------------------------------------------------ process */
IMP(_exit) { exit((int)ARG(c, 0)); }
IMP(_abort) { rt_fatal(c, "the game called abort() from %08x", c->r[14]); }
IMP(___cxa_atexit) { RET(c, 0); }
IMP(_srand) { srand(ARG(c, 0)); }
IMP(_rand) { RET(c, (uint32_t)(rand() & 0x7fffffff)); }

/* qsort, calling the guest comparator */
IMP(_qsort) {
    uint32_t base = ARG(c, 0), n = ARG(c, 1), sz = ARG(c, 2), cmp = ARG(c, 3);
    uint8_t *tmp = malloc(sz);
    for (uint32_t i = 1; i < n; i++) {
        memcpy(tmp, M + base + i * sz, sz);
        uint32_t j = i;
        /* binary insertion: the comparator sees guest pointers, so the key is kept in guest memory */
        uint32_t key = gmalloc(sz); memcpy(M + key, tmp, sz);
        uint32_t lo = 0, hi = i;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            int r = (int)call_guest4(c, cmp, key, base + mid * sz, 0, 0);
            if (r < 0) hi = mid; else lo = mid + 1;
        }
        j = lo;
        memmove(M + base + (j + 1) * sz, M + base + j * sz, (i - j) * sz);
        memcpy(M + base + j * sz, tmp, sz);
        gfree(key);
    }
    free(tmp);
}

/* ------------------------------------------------------------------ time */
IMP(_time) { uint32_t t = (uint32_t)time(NULL); if (ARG(c, 0)) ST32(ARG(c, 0), t); RET(c, t); }
IMP(_localtime_r) {
    time_t t = (time_t)LD32(ARG(c, 0)); struct tm tm; localtime_r(&t, &tm);
    uint32_t g = ARG(c, 1);
    int v[9] = {tm.tm_sec, tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon, tm.tm_year, tm.tm_wday, tm.tm_yday, tm.tm_isdst};
    for (int i = 0; i < 9; i++) ST32(g + 4 * i, (uint32_t)v[i]);
    ST32(g + 36, (uint32_t)tm.tm_gmtoff); ST32(g + 40, 0);
    RET(c, g);
}
IMP(_mach_absolute_time) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    RET64(c, (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec);
}
IMP(_mach_timebase_info) { ST32(ARG(c, 0), 1); ST32(ARG(c, 0) + 4, 1); RET(c, 0); }
IMP(_usleep) { usleep(ARG(c, 0)); RET(c, 0); }
IMP(_sysctlbyname) {
    const char *name = STR(ARG(c, 0));
    if (!strcmp(name, "hw.machine")) {
        const char *v = "iPhone1,2";
        uint32_t lenp = ARG(c, 2);
        if (ARG(c, 1)) store_str(ARG(c, 1), LD32(lenp), v);
        ST32(lenp, (uint32_t)strlen(v) + 1);
        RET(c, 0); return;
    }
    RET(c, (uint32_t)-1);
}

/* ------------------------------------------------------------------ maths (softfp) */
#define MATH1(n, f) IMP(_##n) { RETD(c, f(ARGD(c, 0))); }
#define MATH1F(n, f) IMP(_##n) { RETF(c, f(ARGF(c, 0))); }
MATH1(acos, acos) MATH1(cos, cos) MATH1(sin, sin) MATH1(tan, tan) MATH1(ceil, ceil) MATH1(floor, floor)
MATH1F(acosf, acosf) MATH1F(asinf, asinf) MATH1F(cosf, cosf) MATH1F(sinf, sinf) MATH1F(tanf, tanf)
MATH1F(ceilf, ceilf) MATH1F(floorf, floorf) MATH1F(logf, logf) MATH1F(roundf, roundf)
IMP(_atan2) { RETD(c, atan2(ARGD(c, 0), ARGD(c, 2))); }
IMP(_pow) { RETD(c, pow(ARGD(c, 0), ARGD(c, 2))); }
IMP(_fmod) { RETD(c, fmod(ARGD(c, 0), ARGD(c, 2))); }

/* compiler runtime */
IMP(___divsi3) { int32_t b = (int32_t)ARG(c, 1); RET(c, b ? (uint32_t)((int32_t)ARG(c, 0) / b) : 0); }
IMP(___modsi3) { int32_t b = (int32_t)ARG(c, 1); RET(c, b ? (uint32_t)((int32_t)ARG(c, 0) % b) : 0); }
IMP(___udivsi3) { uint32_t b = ARG(c, 1); RET(c, b ? ARG(c, 0) / b : 0); }
IMP(___umodsi3) { uint32_t b = ARG(c, 1); RET(c, b ? ARG(c, 0) % b : 0); }
IMP(___divdi3) { int64_t b = (int64_t)ARG64(c, 2); RET64(c, b ? (uint64_t)((int64_t)ARG64(c, 0) / b) : 0); }
IMP(___moddi3) { int64_t b = (int64_t)ARG64(c, 2); RET64(c, b ? (uint64_t)((int64_t)ARG64(c, 0) % b) : 0); }
IMP(___udivdi3) { uint64_t b = ARG64(c, 2); RET64(c, b ? ARG64(c, 0) / b : 0); }
IMP(___cmpdi2) { int64_t a = (int64_t)ARG64(c, 0), b = (int64_t)ARG64(c, 2); RET(c, a < b ? 0 : a == b ? 1 : 2); }
IMP(___fixdfdi) { RET64(c, (uint64_t)(int64_t)ARGD(c, 0)); }
IMP(___fixunssfdi) { float f = ARGF(c, 0); RET64(c, f <= 0 ? 0 : (uint64_t)f); }
IMP(___floatdidf) { RETD(c, (double)(int64_t)ARG64(c, 0)); }
IMP(___floatdisf) { RETF(c, (float)(int64_t)ARG64(c, 0)); }
/* The VFP helpers old ARMv6 code calls for float and double maths (Apple's libgcc *vfp variants):
 * soft-float arguments and results in core registers; comparisons answer 1 or 0. */
IMP(___addsf3vfp) { RETF(c, ARGF(c, 0) + ARGF(c, 1)); }
IMP(___subsf3vfp) { RETF(c, ARGF(c, 0) - ARGF(c, 1)); }
IMP(___mulsf3vfp) { RETF(c, ARGF(c, 0) * ARGF(c, 1)); }
IMP(___divsf3vfp) { RETF(c, ARGF(c, 0) / ARGF(c, 1)); }
IMP(___adddf3vfp) { RETD(c, ARGD(c, 0) + ARGD(c, 2)); }
IMP(___subdf3vfp) { RETD(c, ARGD(c, 0) - ARGD(c, 2)); }
IMP(___muldf3vfp) { RETD(c, ARGD(c, 0) * ARGD(c, 2)); }
IMP(___divdf3vfp) { RETD(c, ARGD(c, 0) / ARGD(c, 2)); }
IMP(___extendsfdf2vfp) { RETD(c, (double)ARGF(c, 0)); }
IMP(___truncdfsf2vfp) { RETF(c, (float)ARGD(c, 0)); }
static int32_t to_i32(double v) { return v != v ? 0 : v >= 2147483647.0 ? INT32_MAX : v <= -2147483648.0 ? INT32_MIN : (int32_t)v; }
static uint32_t to_u32(double v) { return v != v || v <= 0 ? 0 : v >= 4294967295.0 ? UINT32_MAX : (uint32_t)v; }
IMP(___fixsfsivfp) { RET(c, (uint32_t)to_i32(ARGF(c, 0))); }
IMP(___fixdfsivfp) { RET(c, (uint32_t)to_i32(ARGD(c, 0))); }
IMP(___fixunssfsivfp) { RET(c, to_u32(ARGF(c, 0))); }
IMP(___fixunsdfsivfp) { RET(c, to_u32(ARGD(c, 0))); }
IMP(___floatsisfvfp) { RETF(c, (float)(int32_t)ARG(c, 0)); }
IMP(___floatsidfvfp) { RETD(c, (double)(int32_t)ARG(c, 0)); }
IMP(___floatunssisfvfp) { RETF(c, (float)ARG(c, 0)); }
IMP(___floatunssidfvfp) { RETD(c, (double)ARG(c, 0)); }
#define CMP_F(name, op) IMP(name) { float a = ARGF(c, 0), b = ARGF(c, 1); RET(c, (uint32_t)(op)); }
#define CMP_D(name, op) IMP(name) { double a = ARGD(c, 0), b = ARGD(c, 2); RET(c, (uint32_t)(op)); }
CMP_F(___eqsf2vfp, a == b) CMP_F(___nesf2vfp, a != b) CMP_F(___ltsf2vfp, a < b) CMP_F(___lesf2vfp, a <= b)
CMP_F(___gtsf2vfp, a > b) CMP_F(___gesf2vfp, a >= b) CMP_F(___unordsf2vfp, a != a || b != b)
CMP_D(___eqdf2vfp, a == b) CMP_D(___nedf2vfp, a != b) CMP_D(___ltdf2vfp, a < b) CMP_D(___ledf2vfp, a <= b)
CMP_D(___gtdf2vfp, a > b) CMP_D(___gedf2vfp, a >= b) CMP_D(___unorddf2vfp, a != a || b != b)

/* ------------------------------------------------------------------ networking: none */
#define NONET(n) IMP(_##n) { set_errno(ENETDOWN); RET(c, (uint32_t)-1); }
NONET(socket) NONET(bind) NONET(connect) NONET(listen) NONET(accept) NONET(send) NONET(sendto)
NONET(recv) NONET(recvfrom) NONET(setsockopt) NONET(getsockopt) NONET(getsockname) NONET(ioctl)
NONET(getifaddrs) NONET(select) NONET(poll)
IMP(_freeifaddrs) { }
IMP(_gethostbyname) { RET(c, 0); }
IMP(_herror) { }
IMP(_inet_addr) { RET(c, 0xffffffffu); }
IMP(_inet_aton) { RET(c, 0); }
static uint32_t inet_buf;
IMP(_inet_ntoa) {
    if (!inet_buf) inet_buf = gmalloc(32);
    uint32_t a = ARG(c, 0);
    snprintf((char *)PTR(inet_buf), 32, "%u.%u.%u.%u", a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24);
    RET(c, inet_buf);
}
IMP(_inet_ntop) { RET(c, 0); }

/* ------------------------------------------------------------------ more of libc (Glyder 2) */
IMP(_memchr) {
    uint32_t s = ARG(c, 0), n = ARG(c, 2); uint8_t ch = (uint8_t)ARG(c, 1);
    const uint8_t *p = n ? memchr(PTR(s), ch, n) : NULL;
    RET(c, p ? s + (uint32_t)(p - (const uint8_t *)PTR(s)) : 0);
}
IMP(_strcasecmp) { RET(c, (uint32_t)strcasecmp(STR(ARG(c, 0)), STR(ARG(c, 1)))); }
IMP(_sqrtf) { RETF(c, sqrtf(ARGF(c, 0))); }
IMP(_atan) { RETD(c, atan(ARGD(c, 0))); }
IMP(_gettimeofday) {
    struct timeval tv; gettimeofday(&tv, NULL);
    if (ARG(c, 0)) { ST32(ARG(c, 0), (uint32_t)tv.tv_sec); ST32(ARG(c, 0) + 4, (uint32_t)tv.tv_usec); }
    RET(c, 0);
}
IMP(_rename) {
    char a[1024], b[1024];
    int r = rename(host_path(STR(ARG(c, 0)), a, sizeof a), host_path(STR(ARG(c, 1)), b, sizeof b));
    if (r) set_errno(errno);
    RET(c, (uint32_t)r);
}
IMP(_shutdown) { RET(c, 0); }
IMP(_gethostbyaddr) { RET(c, 0); }
IMP(___muldi3) { RET64(c, ARG64(c, 0) * ARG64(c, 2)); }

/* C++ new[] / delete / delete[] */
IMP(__Znwm) { RET(c, gmalloc(ARG(c, 0) ? ARG(c, 0) : 1)); }
IMP(__Znam) { RET(c, gmalloc(ARG(c, 0) ? ARG(c, 0) : 1)); }
IMP(__ZdlPv) { gfree(ARG(c, 0)); }
IMP(__ZdaPv) { gfree(ARG(c, 0)); }
IMP(___cxa_pure_virtual) { rt_fatal(c, "a pure virtual C++ function was called (from %08x)", c->r[14]); }
IMP(___gxx_personality_sj0) { rt_fatal(c, "C++ exception handling is not supported yet (from %08x)", c->r[14]); }
IMP(_dyld_stub_binder) { rt_fatal(c, "dyld_stub_binder called (from %08x)", c->r[14]); }

/* setjmp answers 0; a longjmp back to it isn't supported yet (it would cross recompiled C frames) */
IMP(_setjmp) { RET(c, 0); }
IMP(__setjmp) { RET(c, 0); }
IMP(_longjmp) { rt_fatal(c, "longjmp (from %08x) is not supported yet", c->r[14]); }
IMP(__longjmp) { rt_fatal(c, "longjmp (from %08x) is not supported yet", c->r[14]); }

/* wide strings: iOS's wchar_t is 4 bytes, like the host's; the code points are UTF-32 */
static uint32_t wlen(uint32_t s) { uint32_t n = 0; while (LD32(s + 4 * n)) n++; return n; }
IMP(_wcslen) { RET(c, wlen(ARG(c, 0))); }
IMP(_wcscpy) { uint32_t d = ARG(c, 0), s = ARG(c, 1), k = 0; do ST32(d + 4 * k, LD32(s + 4 * k)); while (LD32(s + 4 * k++)); RET(c, d); }
IMP(_wcsncpy) {
    uint32_t d = ARG(c, 0), s = ARG(c, 1), n = ARG(c, 2), k = 0;
    for (; k < n && LD32(s + 4 * k); k++) ST32(d + 4 * k, LD32(s + 4 * k));
    for (; k < n; k++) ST32(d + 4 * k, 0);
    RET(c, d);
}
IMP(_wcscat) { uint32_t d = ARG(c, 0), s = ARG(c, 1), e = d + 4 * wlen(d), k = 0; do ST32(e + 4 * k, LD32(s + 4 * k)); while (LD32(s + 4 * k++)); RET(c, d); }
IMP(_wcscmp) {
    uint32_t a = ARG(c, 0), b = ARG(c, 1);
    for (;; a += 4, b += 4) { int32_t x = (int32_t)LD32(a), y = (int32_t)LD32(b); if (x != y || !x) { RET(c, (uint32_t)(x < y ? -1 : x > y)); return; } }
}
IMP(_wcsncmp) {
    uint32_t a = ARG(c, 0), b = ARG(c, 1), n = ARG(c, 2);
    for (; n; n--, a += 4, b += 4) { int32_t x = (int32_t)LD32(a), y = (int32_t)LD32(b); if (x != y || !x) { RET(c, (uint32_t)(x < y ? -1 : x > y)); return; } }
    RET(c, 0);
}
IMP(_wcschr) { uint32_t s = ARG(c, 0), ch = ARG(c, 1); for (;; s += 4) { uint32_t v = LD32(s); if (v == ch) { RET(c, s); return; } if (!v) { RET(c, 0); return; } } }
IMP(_wcsrchr) { uint32_t s = ARG(c, 0), ch = ARG(c, 1), r = 0; for (;; s += 4) { uint32_t v = LD32(s); if (v == ch) r = s; if (!v) break; } RET(c, ch ? r : s); }
/* the C locale: bytes are code points (UTF-8 would need a locale the games don't set) */
IMP(_mbstowcs) {
    uint32_t d = ARG(c, 0), s = ARG(c, 1), n = ARG(c, 2), k = 0;
    const uint8_t *p = PTR(s);
    for (; (!d || k < n) && p[k]; k++) if (d) ST32(d + 4 * k, p[k]);
    if (d && k < n) ST32(d + 4 * k, 0);
    RET(c, k);
}
IMP(_wcstombs) {
    uint32_t d = ARG(c, 0), s = ARG(c, 1), n = ARG(c, 2), k = 0;
    for (; (!d || k < n); k++) {
        uint32_t v = LD32(s + 4 * k);
        if (!v) { if (d) *(uint8_t *)PTR(d + k) = 0; break; }
        if (d) *(uint8_t *)PTR(d + k) = v < 256 ? (uint8_t)v : '?';
    }
    RET(c, k);
}

/* CC_MD5 (CommonCrypto) */
static void md5(const uint8_t *msg, size_t len, uint8_t out[16]) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const uint8_t R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20,
        5, 9, 14, 20, 5, 9, 14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21,
        6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    size_t total = ((len + 8) / 64 + 1) * 64;
    uint8_t *m = calloc(total, 1);
    memcpy(m, msg, len); m[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8; memcpy(m + total - 8, &bits, 8);
    for (size_t o = 0; o < total; o += 64) {
        uint32_t w[16]; memcpy(w, m + o, 64);
        uint32_t a = h[0], b = h[1], cc = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f; int g;
            if (i < 16) { f = (b & cc) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & cc); g = (5 * i + 1) & 15; }
            else if (i < 48) { f = b ^ cc ^ d; g = (3 * i + 5) & 15; }
            else { f = cc ^ (b | ~d); g = (7 * i) & 15; }
            uint32_t t = d; d = cc; cc = b;
            uint32_t x = a + f + K[i] + w[g];
            b = b + (x << R[i] | x >> (32 - R[i])); a = t;
        }
        h[0] += a; h[1] += b; h[2] += cc; h[3] += d;
    }
    memcpy(out, h, 16); free(m);
}
IMP(_CC_MD5) { uint8_t d[16]; md5(PTR(ARG(c, 0)), ARG(c, 1), d); memcpy(PTR(ARG(c, 2)), d, 16); RET(c, ARG(c, 2)); }

/* ------------------------------------------------------------------ more of libc (Battlefield) */
#include <sys/mman.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <signal.h>

/* the _chk variants: the size checks are dropped (the game's own code passed them on the iPhone) */
IMP(___memcpy_chk) { memmove(PTR(ARG(c, 0)), PTR(ARG(c, 1)), ARG(c, 2)); }
IMP(___memmove_chk) { memmove(PTR(ARG(c, 0)), PTR(ARG(c, 1)), ARG(c, 2)); }
IMP(___memset_chk) { memset(PTR(ARG(c, 0)), (int)ARG(c, 1), ARG(c, 2)); }
IMP(___strcpy_chk) { strcpy((char *)PTR(ARG(c, 0)), STR(ARG(c, 1))); }
IMP(___strncpy_chk) { strncpy((char *)PTR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2)); }
IMP(___vsnprintf_chk) {   /* (dst, n, flag, dstlen, fmt, va) */
    ArgCursor a = va_from(ARG(c, 5)); char *s = guest_format(STR(ARG(c, 4)), &a);
    store_str(ARG(c, 0), ARG(c, 1), s); RET(c, (uint32_t)strlen(s)); free(s);
}
IMP(_vsprintf) { ArgCursor a = va_from(ARG(c, 2)); char *s = guest_format(STR(ARG(c, 1)), &a); strcpy((char *)PTR(ARG(c, 0)), s); RET(c, (uint32_t)strlen(s)); free(s); }
IMP(___assert_rtn) {   /* (function, file, line, expression) */
    rt_fatal(c, "assertion failed: %s (%s, %s:%u)", STR(ARG(c, 3)), STR(ARG(c, 0)), STR(ARG(c, 1)), ARG(c, 2));
}
IMP(_bzero) { memset(PTR(ARG(c, 0)), 0, ARG(c, 1)); }
IMP(_strcasestr) { const char *s = STR(ARG(c, 0)); RET(c, sresult(s, ARG(c, 0), strcasestr(s, STR(ARG(c, 1))))); }
IMP(_strtol) {
    const char *s = STR(ARG(c, 0)); char *e;
    long v = strtol(s, &e, (int)ARG(c, 2));
    if (ARG(c, 1)) ST32(ARG(c, 1), ARG(c, 0) + (uint32_t)(e - s));
    RET(c, (uint32_t)(int32_t)(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v));
}
IMP(_strtoul) {
    const char *s = STR(ARG(c, 0)); char *e;
    unsigned long v = strtoul(s, &e, (int)ARG(c, 2));
    if (ARG(c, 1)) ST32(ARG(c, 1), ARG(c, 0) + (uint32_t)(e - s));
    RET(c, (uint32_t)(v > UINT32_MAX && s[strspn(s, " \t")] != '-' ? UINT32_MAX : v));
}
IMP(_arc4random) { RET(c, (uint32_t)rand() ^ ((uint32_t)rand() << 16)); }

/* maths */
IMP(_atanf) { RETF(c, atanf(ARGF(c, 0))); }
IMP(_log) { RETD(c, log(ARGD(c, 0))); }
IMP(_log10) { RETD(c, log10(ARGD(c, 0))); }
IMP(_ldexp) { RETD(c, ldexp(ARGD(c, 0), (int)ARG(c, 2))); }
IMP(_modf) { double ip, f = modf(ARGD(c, 0), &ip); memcpy(PTR(ARG(c, 2)), &ip, 8); RETD(c, f); }
IMP(___fixunsdfdi) { double d = ARGD(c, 0); RET64(c, d <= 0 || d != d ? 0 : (uint64_t)d); }
IMP(___floatundisf) { RETF(c, (float)ARG64(c, 0)); }
IMP(___floatundidf) { RETD(c, (double)ARG64(c, 0)); }
IMP(___umoddi3) { uint64_t b = ARG64(c, 2); RET64(c, b ? ARG64(c, 0) % b : 0); }

/* stdio */
IMP(_fgets) {
    FILE *f = host_file(ARG(c, 2));
    RET(c, f && fgets((char *)PTR(ARG(c, 0)), (int)ARG(c, 1), f) ? ARG(c, 0) : 0);
}
IMP(_ungetc) { FILE *f = host_file(ARG(c, 1)); RET(c, f ? (uint32_t)ungetc((int)ARG(c, 0), f) : (uint32_t)-1); }
IMP(_freopen) {   /* only used to send stdout/stderr to a log file: the stream stays where it is */
    RET(c, ARG(c, 2));
}
IMP(_fwide) { RET(c, ARG(c, 1)); }

/* files and directories */
IMP(_unlink) { char p[1024]; int r = unlink(host_path(STR(ARG(c, 0)), p, sizeof p)); if (r) set_errno(errno); RET(c, (uint32_t)r); }
IMP(_rmdir) { char p[1024]; int r = rmdir(host_path(STR(ARG(c, 0)), p, sizeof p)); if (r) set_errno(errno); RET(c, (uint32_t)r); }
IMP(_getcwd) {
    char p[1024];
    if (!getcwd(p, sizeof p)) { set_errno(errno); RET(c, 0); return; }
    uint32_t d = ARG(c, 0), n = ARG(c, 1);
    if (!d) { RET(c, gstrdup(p)); return; }
    if (strlen(p) + 1 > n) { set_errno(ERANGE); RET(c, 0); return; }
    strcpy((char *)PTR(d), p); RET(c, d);
}
IMP(_statfs) {   /* Darwin struct statfs: block size, counts; the rest zero */
    uint32_t g = ARG(c, 1);
    memset(PTR(g), 0, 348);
    struct statvfs v; char p[1024];
    if (statvfs(host_path(STR(ARG(c, 0)), p, sizeof p), &v)) memset(&v, 0, sizeof v);
    ST32(g, (uint32_t)v.f_bsize); ST32(g + 4, (uint32_t)v.f_frsize);
    uint64_t vals[3] = {v.f_blocks, v.f_bfree, v.f_bavail};
    for (int i = 0; i < 3; i++) { ST32(g + 8 + 8 * i, (uint32_t)vals[i]); ST32(g + 12 + 8 * i, (uint32_t)(vals[i] >> 32)); }
    RET(c, 0);
}
/* fcntl: the commands games use; Darwin's O_NONBLOCK is 4 */
IMP(_fcntl) {
    int fd = (int)ARG(c, 0), cmd = (int)ARG(c, 1); uint32_t arg = ARG(c, 2);
    if (cmd == 3) { int fl = fcntl(fd, F_GETFL); RET(c, fl < 0 ? (uint32_t)-1 : (uint32_t)((fl & O_NONBLOCK) ? 4 : 0) | (uint32_t)(fl & 3)); return; }
    if (cmd == 4) { int fl = fcntl(fd, F_GETFL); if (fl < 0) fl = 0; RET(c, (uint32_t)fcntl(fd, F_SETFL, (arg & 4) ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK))); return; }
    if (cmd == 1 || cmd == 2) { RET(c, 0); return; }   /* F_GETFD / F_SETFD */
    RET(c, (uint32_t)-1);
}

/* memory mappings: anonymous ones are heap blocks; a file mapping is a copy of the file */
static struct { uint32_t addr, block; } maps[256];
IMP(_mmap) {
    uint32_t len = ARG(c, 1), flags = ARG(c, 3); int fd = (int)ARG(c, 4); uint32_t off = ARG(c, 5);
    uint32_t block = gcalloc(1, len + 4096);
    if (!block) { RET(c, 0xffffffffu); return; }
    uint32_t a = (block + 4095) & ~4095u;
    if (!(flags & 0x1000) && fd >= 0) {     /* MAP_ANON is 0x1000 on Darwin */
        if (pread(fd, PTR(a), len, off) < 0) { gfree(block); set_errno(errno); RET(c, 0xffffffffu); return; }
    }
    for (int i = 0; i < 256; i++) if (!maps[i].addr) { maps[i].addr = a; maps[i].block = block; break; }
    RET(c, a);
}
IMP(_munmap) {
    for (int i = 0; i < 256; i++) if (maps[i].addr == ARG(c, 0)) { gfree(maps[i].block); maps[i].addr = 0; break; }
    RET(c, 0);
}

/* process and system */
IMP(_getpid) { RET(c, (uint32_t)getpid()); }
IMP(_getgid) { RET(c, 501); }
IMP(_kill) { RET(c, 0); }
IMP(_getpagesize) { RET(c, 4096); }
IMP(_sysconf) {   /* Darwin names: _SC_PAGESIZE 29, _SC_NPROCESSORS_CONF 57, _SC_NPROCESSORS_ONLN 58 */
    int n = (int)ARG(c, 0);
    RET(c, n == 29 ? 4096 : n == 57 || n == 58 ? 2 : (uint32_t)-1);
}
IMP(_gethostname) { my_strlcpy((char *)PTR(ARG(c, 0)), "iPhone", ARG(c, 1)); RET(c, 0); }
IMP(_uname) {   /* five 256-byte fields */
    uint32_t g = ARG(c, 0);
    const char *v[5] = {"Darwin", "iPhone", "11.0.0", "Darwin Kernel Version 11.0.0", "iPhone3,1"};
    for (int i = 0; i < 5; i++) my_strlcpy((char *)PTR(g + 256 * i), v[i], 256);
    RET(c, 0);
}
IMP(_backtrace) { RET(c, 0); }
IMP(_backtrace_symbols) { RET(c, 0); }
IMP(_sleep) { sleep(ARG(c, 0)); RET(c, 0); }
IMP(_nanosleep) {
    uint32_t r = ARG(c, 0);
    struct timespec t = {(time_t)LD32(r), (long)LD32(r + 4)};
    nanosleep(&t, NULL); RET(c, 0);
}
IMP(_clock) { RET(c, (uint32_t)clock()); }

/* time: struct tm is 44 bytes on iOS (gmtoff and zone at the end) */
static void put_tm(uint32_t g, struct tm *tm) {
    int v[9] = {tm->tm_sec, tm->tm_min, tm->tm_hour, tm->tm_mday, tm->tm_mon, tm->tm_year, tm->tm_wday, tm->tm_yday, tm->tm_isdst};
    for (int i = 0; i < 9; i++) ST32(g + 4 * i, (uint32_t)v[i]);
    ST32(g + 36, (uint32_t)tm->tm_gmtoff); ST32(g + 40, 0);
}
static void get_tm(uint32_t g, struct tm *tm) {
    memset(tm, 0, sizeof *tm);
    tm->tm_sec = (int)LD32(g); tm->tm_min = (int)LD32(g + 4); tm->tm_hour = (int)LD32(g + 8);
    tm->tm_mday = (int)LD32(g + 12); tm->tm_mon = (int)LD32(g + 16); tm->tm_year = (int)LD32(g + 20);
    tm->tm_wday = (int)LD32(g + 24); tm->tm_yday = (int)LD32(g + 28); tm->tm_isdst = (int)LD32(g + 32);
}
static __thread uint32_t tm_buf, time_text;
static uint32_t the_tm(void) { if (!tm_buf) tm_buf = gcalloc(1, 48); return tm_buf; }
IMP(_gmtime) { time_t t = (time_t)LD32(ARG(c, 0)); struct tm tm; gmtime_r(&t, &tm); put_tm(the_tm(), &tm); RET(c, tm_buf); }
IMP(_localtime) { time_t t = (time_t)LD32(ARG(c, 0)); struct tm tm; localtime_r(&t, &tm); put_tm(the_tm(), &tm); RET(c, tm_buf); }
IMP(_mktime) { struct tm tm; get_tm(ARG(c, 0), &tm); time_t t = mktime(&tm); put_tm(ARG(c, 0), &tm); RET(c, (uint32_t)t); }
static uint32_t text_of(const char *s) { if (!time_text) time_text = gmalloc(64); my_strlcpy((char *)PTR(time_text), s ? s : "", 64); return time_text; }
IMP(_asctime) { struct tm tm; char b[64]; get_tm(ARG(c, 0), &tm); RET(c, text_of(asctime_r(&tm, b))); }
IMP(_ctime) { time_t t = (time_t)LD32(ARG(c, 0)); char b[64]; RET(c, text_of(ctime_r(&t, b))); }

/* name lookups: there is no network for the game (EAI_NONAME is 8 on Darwin) */
IMP(_getaddrinfo) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); RET(c, 8); }
IMP(_freeaddrinfo) { (void)c; }
static uint32_t gai_text;
IMP(_gai_strerror) { if (!gai_text) gai_text = gstrdup("no network"); RET(c, gai_text); }
IMP(_getnameinfo) { RET(c, 8); }
IMP(_getpeername) { set_errno(ENOTCONN); RET(c, (uint32_t)-1); }
IMP(_if_indextoname) { RET(c, 0); }
