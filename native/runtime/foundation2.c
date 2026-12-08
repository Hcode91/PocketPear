/* More of Foundation (first needed by Battlefield): locales, dates, time zones, date formatting,
 * scanning numbers out of strings, and notifications. */
#include "objc.h"
#include <ctype.h>
#include <time.h>
#include <math.h>

uint32_t ns_array(const uint32_t *items, uint32_t n);
uint32_t ns_string_new(const char *s);
static uint32_t S(const char *s) { return objc_sel(s); }
static void ret_double(CPU *c, double d) { uint64_t u; memcpy(&u, &d, 8); c->r[0] = (uint32_t)u; c->r[1] = (uint32_t)(u >> 32); }
static double arg_double(uint32_t lo, uint32_t hi) { uint64_t u = lo | (uint64_t)hi << 32; double d; memcpy(&d, &u, 8); return d; }

/* ------------------------------------------------------------------ NSLocale */
NM(lc_languages) { uint32_t en = ns_string("en"); c->r[0] = autorelease(ns_array(&en, 1)); }
NM(lc_current) { static uint32_t l; if (!l) l = objc_alloc(objc_class("NSLocale")); c->r[0] = l; }
NM(lc_object) {   /* objectForKey: the country and language codes */
    const char *k = c->r[2] ? ns_cstr(c->r[2]) : "";
    c->r[0] = strstr(k, "Country") ? ns_string("US") : strstr(k, "Language") ? ns_string("en")
            : strstr(k, "Identifier") ? ns_string("en_US") : 0;
}
NM(lc_identifier) { c->r[0] = ns_string("en_US"); }

/* ------------------------------------------------------------------ NSDate: isa, (pad), seconds since 2001 at +8 */
#define REF_1970 978307200.0
static double wall(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec + t.tv_nsec * 1e-9 - REF_1970; }
static double date_of(uint32_t d) { double v = 0; if (d) memcpy(&v, M + d + 8, 8); return v; }
static uint32_t date_new(double v) { uint32_t o = objc_alloc(objc_class("NSDate")); memcpy(M + o + 8, &v, 8); return autorelease(o); }
NM(dd_date) { c->r[0] = date_new(wall()); }
NM(dd_init) { double v = wall(); memcpy(M + SELF + 8, &v, 8); }
NM(dd_since_ref) { ret_double(c, date_of(SELF)); }
NM(dd_ref_now) { ret_double(c, wall()); }
NM(dd_since_1970) { ret_double(c, date_of(SELF) + REF_1970); }
NM(dd_since_now) { ret_double(c, date_of(SELF) - wall()); }
NM(dd_since_date) { ret_double(c, date_of(SELF) - date_of(c->r[2])); }
NM(dd_add) { c->r[0] = date_new(date_of(SELF) + arg_double(c->r[2], c->r[3])); }
NM(dd_with_1970) { c->r[0] = date_new(arg_double(c->r[2], c->r[3]) - REF_1970); }
NM(dd_with_ref) { c->r[0] = date_new(arg_double(c->r[2], c->r[3])); }
NM(dd_from_now) { c->r[0] = date_new(wall() + arg_double(c->r[2], c->r[3])); }
NM(dd_compare) { double a = date_of(SELF), b = date_of(c->r[2]); c->r[0] = (uint32_t)(a < b ? -1 : a > b ? 1 : 0); }
NM(dd_description) {
    time_t t = (time_t)(date_of(SELF) + REF_1970); struct tm tm; gmtime_r(&t, &tm);
    char b[64]; strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S +0000", &tm); c->r[0] = ns_string(b);
}

/* ------------------------------------------------------------------ NSTimeZone: isa, seconds from GMT */
static uint32_t zone_new(int secs) { uint32_t o = objc_alloc(objc_class("NSTimeZone")); ST32(o + 4, (uint32_t)secs); return autorelease(o); }
NM(tz_local) { time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); c->r[0] = zone_new((int)tm.tm_gmtoff); }
NM(tz_named) { c->r[0] = zone_new(0); }   /* GMT/UTC: what games name */
NM(tz_offset) { c->r[0] = LD32(SELF + 4); }
NM(tz_name) { c->r[0] = ns_string(LD32(SELF + 4) ? "Local" : "GMT"); }

/* ------------------------------------------------------------------ NSDateFormatter: isa, format, zone offset (+8), zone set (+12) */
NM(df_set_format) { uint32_t f = c->r[2]; if (f) obj_retain(f); ST32(SELF + 4, f); }
NM(df_format) { c->r[0] = LD32(SELF + 4); }
NM(df_set_zone) { uint32_t z = c->r[2]; ST32(SELF + 8, z ? LD32(z + 4) : 0); ST32(SELF + 12, 1); }
NM(df_set_locale) { (void)c; }
NM(df_string) {   /* stringFromDate: the Unicode pattern letters games use */
    uint32_t self = SELF, d = c->r[2];
    const char *f = LD32(self + 4) ? ns_cstr(LD32(self + 4)) : "yyyy-MM-dd HH:mm:ss";
    time_t t = (time_t)(date_of(d) + REF_1970); struct tm tm;
    if (LD32(self + 12)) { t += (int32_t)LD32(self + 8); gmtime_r(&t, &tm); } else localtime_r(&t, &tm);
    static const char *months[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    static const char *days[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    char out[256]; size_t o = 0;
    for (const char *p = f; *p && o < sizeof out - 16;) {
        if (*p == '\'') { p++; while (*p && *p != '\'') out[o++] = *p++; if (*p) p++; continue; }
        if (!isalpha((unsigned char)*p)) { out[o++] = *p++; continue; }
        char ch = *p; int n = 0; while (p[n] == ch) n++; p += n;
        char tmp[32] = "";
        switch (ch) {
        case 'y': snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%04d", n == 2 ? tm.tm_year % 100 : tm.tm_year + 1900); break;
        case 'M': if (n >= 3) snprintf(tmp, sizeof tmp, "%s", months[tm.tm_mon]); else snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%d", tm.tm_mon + 1); break;
        case 'd': snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%d", tm.tm_mday); break;
        case 'H': snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%d", tm.tm_hour); break;
        case 'h': snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12); break;
        case 'm': snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%d", tm.tm_min); break;
        case 's': snprintf(tmp, sizeof tmp, n == 2 ? "%02d" : "%d", tm.tm_sec); break;
        case 'S': snprintf(tmp, sizeof tmp, "%0*d", n, 0); break;
        case 'a': snprintf(tmp, sizeof tmp, "%s", tm.tm_hour < 12 ? "AM" : "PM"); break;
        case 'E': snprintf(tmp, sizeof tmp, "%s", days[tm.tm_wday]); break;
        case 'z': case 'Z': snprintf(tmp, sizeof tmp, "+0000"); break;
        default: break;
        }
        size_t l = strlen(tmp); memcpy(out + o, tmp, l); o += l;
    }
    out[o] = 0;
    c->r[0] = ns_string(out);
}

/* ------------------------------------------------------------------ NSScanner: isa, string, position */
NM(sc_with_string) {
    uint32_t o = objc_alloc(SELF), s = c->r[2];
    if (s) obj_retain(s);
    ST32(o + 4, s); ST32(o + 8, 0);
    c->r[0] = autorelease(o);
}
static const char *scan_at(uint32_t sc) { const char *s = LD32(sc + 4) ? ns_cstr(LD32(sc + 4)) : ""; size_t n = strlen(s), p = LD32(sc + 8); return s + (p < n ? p : n); }
static void scan_skip(uint32_t sc) { const char *p = scan_at(sc), *q = p; while (*q && isspace((unsigned char)*q)) q++; ST32(sc + 8, LD32(sc + 8) + (uint32_t)(q - p)); }
NM(sc_int) {
    uint32_t sc = SELF; scan_skip(sc);
    const char *p = scan_at(sc); char *e; long v = strtol(p, &e, 10);
    if (e == p) { c->r[0] = 0; return; }
    if (c->r[2]) ST32(c->r[2], (uint32_t)v);
    ST32(sc + 8, LD32(sc + 8) + (uint32_t)(e - p)); c->r[0] = 1;
}
NM(sc_hex) {
    uint32_t sc = SELF; scan_skip(sc);
    const char *p = scan_at(sc); char *e; unsigned long v = strtoul(p, &e, 16);
    if (e == p) { c->r[0] = 0; return; }
    if (c->r[2]) ST32(c->r[2], (uint32_t)v);
    ST32(sc + 8, LD32(sc + 8) + (uint32_t)(e - p)); c->r[0] = 1;
}
NM(sc_float) {
    uint32_t sc = SELF; scan_skip(sc);
    const char *p = scan_at(sc); char *e; float v = strtof(p, &e);
    if (e == p) { c->r[0] = 0; return; }
    if (c->r[2]) ST32(c->r[2], f2u(v));
    ST32(sc + 8, LD32(sc + 8) + (uint32_t)(e - p)); c->r[0] = 1;
}
NM(sc_string) {   /* scanString:intoString: */
    uint32_t sc = SELF; scan_skip(sc);
    const char *p = scan_at(sc), *want = c->r[2] ? ns_cstr(c->r[2]) : "";
    size_t n = strlen(want);
    if (!n || strncmp(p, want, n)) { c->r[0] = 0; return; }
    if (c->r[3]) ST32(c->r[3], ns_string(want));
    ST32(sc + 8, LD32(sc + 8) + (uint32_t)n); c->r[0] = 1;
}
NM(sc_at_end) { uint32_t sc = SELF; scan_skip(sc); c->r[0] = *scan_at(sc) == 0; }
NM(sc_location) { c->r[0] = LD32(SELF + 8); }
NM(sc_set_location) { ST32(SELF + 8, c->r[2]); }
NM(sc_nothing) { (void)c; }

/* ------------------------------------------------------------------ NSNotificationCenter: observers in a table */
typedef struct { uint32_t observer, sel, name, object; } Observer;
static Observer observers[512];
static int nobservers;
static uint32_t the_center;
NM(nc_default) { if (!the_center) the_center = objc_alloc(objc_class("NSNotificationCenter")); c->r[0] = the_center; }
NM(nc_add) {   /* addObserver:selector:name:object: */
    uint32_t name = LD32(c->r[13]);
    for (int i = 0; i < nobservers; i++) if (!observers[i].observer) { observers[i] = (Observer){c->r[2], c->r[3], name, LD32(c->r[13] + 4)}; if (name) obj_retain(name); return; }
    if (nobservers < 512) { observers[nobservers++] = (Observer){c->r[2], c->r[3], name, LD32(c->r[13] + 4)}; if (name) obj_retain(name); }
}
NM(nc_remove) { for (int i = 0; i < nobservers; i++) if (observers[i].observer == c->r[2]) observers[i].observer = 0; }
NM(nc_remove_named) {   /* removeObserver:name:object: */
    for (int i = 0; i < nobservers; i++)
        if (observers[i].observer == c->r[2] && (!c->r[3] || (observers[i].name && !strcmp(ns_cstr(observers[i].name), ns_cstr(c->r[3])))))
            observers[i].observer = 0;
}
static void post(CPU *c, uint32_t name, uint32_t object, uint32_t info) {
    uint32_t note = objc_alloc(objc_class("NSNotification"));
    obj_retain(name); ST32(note + 4, name); ST32(note + 8, object); ST32(note + 12, info);
    for (int i = 0; i < nobservers; i++) {
        Observer o = observers[i];
        if (!o.observer) continue;
        if (o.name && (!name || strcmp(ns_cstr(o.name), ns_cstr(name)))) continue;
        if (o.object && o.object != object) continue;
        objc_send(c, o.observer, o.sel, 1, note);
    }
    autorelease(note);
}
NM(nc_post_name) { post(c, c->r[2], c->r[3], 0); }
NM(nc_post_name_info) { post(c, c->r[2], c->r[3], LD32(c->r[13])); }
NM(nc_post) { uint32_t n = c->r[2]; if (n) post(c, LD32(n + 4), LD32(n + 8), LD32(n + 12)); }
NM(nt_name) { c->r[0] = LD32(SELF + 4); }
NM(nt_object) { c->r[0] = LD32(SELF + 8); }
NM(nt_info) { c->r[0] = LD32(SELF + 12); }

/* file manager, the newer names (with an error out-parameter, left nil) */
NM(fm2_remove) { char p[1024]; c->r[0] = c->r[2] && remove(host_path(ns_cstr(c->r[2]), p, sizeof p)) == 0; }
NM(fm2_copy) {
    char a[1024], b[1024];
    FILE *in = c->r[2] ? fopen(host_path(ns_cstr(c->r[2]), a, sizeof a), "rb") : NULL;
    FILE *out = in && c->r[3] ? fopen(host_path(ns_cstr(c->r[3]), b, sizeof b), "wb") : NULL;
    if (in && out) { char buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof buf, in))) fwrite(buf, 1, n, out); }
    if (in) fclose(in); if (out) fclose(out);
    c->r[0] = in && out;
}

/* ------------------------------------------------------------------ UIDevice identifier */
NM(dev_unique) { c->r[0] = ns_string("0123456789abcdef0123456789abcdef01234567"); }

/* ------------------------------------------------------------------ more NSString */
NM(st_with_string) { c->r[0] = c->r[2] ? ns_string(ns_cstr(c->r[2])) : ns_string(""); }
NM(st_replace) {   /* stringByReplacingOccurrencesOfString:withString: */
    const char *s = ns_cstr(SELF), *f = c->r[2] ? ns_cstr(c->r[2]) : "", *r = c->r[3] ? ns_cstr(c->r[3]) : "";
    size_t fl = strlen(f), rl = strlen(r);
    if (!fl) { c->r[0] = ns_string(s); return; }
    size_t cap = strlen(s) + 1, o = 0; char *out = malloc(cap);
    for (const char *p = s; *p;) {
        if (!strncmp(p, f, fl)) {
            if (o + rl + 1 > cap) { cap = (o + rl + 1) * 2; out = realloc(out, cap); }
            memcpy(out + o, r, rl); o += rl; p += fl;
        } else { if (o + 2 > cap) { cap *= 2; out = realloc(out, cap); } out[o++] = *p++; }
    }
    out[o] = 0; c->r[0] = ns_string(out); free(out);
}
NM(st_range) {   /* rangeOfString: an NSRange back through r0 (r1 self, r3 the string); NSNotFound 0x7fffffff */
    const char *s = ns_cstr(c->r[1]), *f = c->r[3] ? ns_cstr(c->r[3]) : "";
    const char *p = *f ? strstr(s, f) : NULL;
    ST32(c->r[0], p ? (uint32_t)(p - s) : 0x7fffffffu); ST32(c->r[0] + 4, p ? (uint32_t)strlen(f) : 0);
}
NM(st_has_prefix) { const char *f = c->r[2] ? ns_cstr(c->r[2]) : ""; c->r[0] = *f && !strncmp(ns_cstr(SELF), f, strlen(f)); }
NM(st_has_suffix) {
    const char *s = ns_cstr(SELF), *f = c->r[2] ? ns_cstr(c->r[2]) : ""; size_t a = strlen(s), b = strlen(f);
    c->r[0] = b && b <= a && !strcmp(s + a - b, f);
}
static void case_map(CPU *c, int upper) {
    const char *s = ns_cstr(SELF); char *t = strdup(s);
    for (char *p = t; *p; p++) *p = (char)(upper ? toupper((unsigned char)*p) : tolower((unsigned char)*p));
    c->r[0] = ns_string(t); free(t);
}
NM(st_lower) { case_map(c, 0); }
NM(st_upper) { case_map(c, 1); }
NM(st_last_component) { const char *s = ns_cstr(SELF), *p = strrchr(s, '/'); c->r[0] = ns_string(p ? p + 1 : s); }
NM(st_extension) { const char *s = ns_cstr(SELF), *sl = strrchr(s, '/'), *d = strrchr(s, '.'); c->r[0] = ns_string(d && (!sl || d > sl) ? d + 1 : ""); }
NM(st_delete_component) {
    char *t = strdup(ns_cstr(SELF)); char *p = strrchr(t, '/');
    if (p) { if (p == t) p[1] = 0; else *p = 0; } else t[0] = 0;
    c->r[0] = ns_string(t); free(t);
}
NM(st_delete_extension) {
    char *t = strdup(ns_cstr(SELF)); char *d = strrchr(t, '.'), *sl = strrchr(t, '/');
    if (d && (!sl || d > sl)) *d = 0;
    c->r[0] = ns_string(t); free(t);
}
NM(st_trim) {   /* stringByTrimmingCharactersInSet: (whitespace) */
    const char *s = ns_cstr(SELF); while (isspace((unsigned char)*s)) s++;
    size_t n = strlen(s); while (n && isspace((unsigned char)s[n - 1])) n--;
    char *t = strndup(s, n); c->r[0] = ns_string(t); free(t);
}

/* ------------------------------------------------------------------ MPMusicPlayerController: nothing playing */
NM(mp_player) { static uint32_t p; if (!p) p = objc_alloc(objc_class("MPMusicPlayerController")); c->r[0] = p; }
NM(mp_zero) { c->r[0] = 0; }
NM(mp_nothing) { (void)c; }

/* ------------------------------------------------------------------ SQLite: no databases (they fail to open,
 * which is what a game sees when its file can't be made: SQLITE_CANTOPEN) */
#define IMP(n) void IMP_##n(CPU *c)
static uint32_t sqlite_msg;
IMP(_sqlite3_open) { if (ARG(c, 1)) ST32(ARG(c, 1), 0); RET(c, 14); }
IMP(_sqlite3_close) { RET(c, 0); }
IMP(_sqlite3_errmsg) { if (!sqlite_msg) sqlite_msg = gstrdup("unable to open database file"); RET(c, sqlite_msg); }
IMP(_sqlite3_prepare) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); RET(c, 1); }
IMP(_sqlite3_prepare_v2) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); RET(c, 1); }
IMP(_sqlite3_step) { RET(c, 1); }          /* SQLITE_ERROR */
IMP(_sqlite3_reset) { RET(c, 0); }
IMP(_sqlite3_finalize) { RET(c, 0); }
IMP(_sqlite3_bind_int) { RET(c, 1); }
IMP(_sqlite3_bind_text) { RET(c, 1); }
IMP(_sqlite3_changes) { RET(c, 0); }
IMP(_sqlite3_column_int) { RET(c, 0); }
IMP(_sqlite3_column_text) { RET(c, 0); }
IMP(_sqlite3_last_insert_rowid) { RET64(c, 0); }

/* NSArray allObjects (sets have it already) */
NM(ar_all) { c->r[0] = autorelease(ns_array((uint32_t *)PTR(LD32(SELF + 8)), LD32(SELF + 4))); }

static NClass *K;
#define DEF(sel, fn) native_method(K, sel, fn)
void foundation2_setup(void) {
    K = native_class("NSLocale", "NSObject", 8);
    DEF("+preferredLanguages", lc_languages); DEF("+currentLocale", lc_current); DEF("+systemLocale", lc_current);
    DEF("+autoupdatingCurrentLocale", lc_current); DEF("objectForKey:", lc_object); DEF("localeIdentifier", lc_identifier);
    K = native_class("NSDate", "NSObject", 16);
    DEF("+date", dd_date); DEF("init", dd_init); DEF("timeIntervalSinceReferenceDate", dd_since_ref);
    DEF("+timeIntervalSinceReferenceDate", dd_ref_now); DEF("timeIntervalSince1970", dd_since_1970);
    DEF("timeIntervalSinceNow", dd_since_now); DEF("timeIntervalSinceDate:", dd_since_date);
    DEF("addTimeInterval:", dd_add); DEF("dateByAddingTimeInterval:", dd_add);
    DEF("+dateWithTimeIntervalSince1970:", dd_with_1970); DEF("+dateWithTimeIntervalSinceReferenceDate:", dd_with_ref);
    DEF("+dateWithTimeIntervalSinceNow:", dd_from_now); DEF("compare:", dd_compare); DEF("description", dd_description);
    K = native_class("NSTimeZone", "NSObject", 8);
    DEF("+localTimeZone", tz_local); DEF("+systemTimeZone", tz_local); DEF("+defaultTimeZone", tz_local);
    DEF("+timeZoneWithName:", tz_named); DEF("+timeZoneWithAbbreviation:", tz_named); DEF("+timeZoneForSecondsFromGMT:", tz_named);
    DEF("secondsFromGMT", tz_offset); DEF("name", tz_name);
    K = native_class("NSDateFormatter", "NSObject", 16);
    DEF("setDateFormat:", df_set_format); DEF("dateFormat", df_format); DEF("setTimeZone:", df_set_zone);
    DEF("setLocale:", df_set_locale); DEF("setDateStyle:", df_set_locale); DEF("setTimeStyle:", df_set_locale);
    DEF("stringFromDate:", df_string);
    K = native_class("NSScanner", "NSObject", 12);
    DEF("+scannerWithString:", sc_with_string); DEF("scanInt:", sc_int); DEF("scanInteger:", sc_int);
    DEF("scanHexInt:", sc_hex); DEF("scanFloat:", sc_float); DEF("scanString:intoString:", sc_string);
    DEF("isAtEnd", sc_at_end); DEF("scanLocation", sc_location); DEF("setScanLocation:", sc_set_location);
    DEF("setCharactersToBeSkipped:", sc_nothing);
    K = native_class("NSNotificationCenter", "NSObject", 8);
    DEF("+defaultCenter", nc_default); DEF("addObserver:selector:name:object:", nc_add); DEF("removeObserver:", nc_remove);
    DEF("removeObserver:name:object:", nc_remove_named); DEF("postNotificationName:object:", nc_post_name);
    DEF("postNotificationName:object:userInfo:", nc_post_name_info); DEF("postNotification:", nc_post);
    K = native_class("NSNotification", "NSObject", 16);
    DEF("name", nt_name); DEF("object", nt_object); DEF("userInfo", nt_info);
    K = native_class("NSString", "NSObject", 16);
    DEF("+stringWithString:", st_with_string); DEF("initWithString:", st_with_string);
    DEF("stringByReplacingOccurrencesOfString:withString:", st_replace); DEF("rangeOfString:", st_range);
    DEF("hasPrefix:", st_has_prefix); DEF("hasSuffix:", st_has_suffix); DEF("lowercaseString", st_lower);
    DEF("uppercaseString", st_upper); DEF("lastPathComponent", st_last_component); DEF("pathExtension", st_extension);
    DEF("stringByDeletingLastPathComponent", st_delete_component); DEF("stringByDeletingPathExtension", st_delete_extension);
    DEF("stringByTrimmingCharactersInSet:", st_trim);
    K = native_class("NSArray", "NSObject", 16);
    DEF("allObjects", ar_all);
    K = native_class("NSFileManager", "NSObject", 8);
    DEF("removeItemAtPath:error:", fm2_remove); DEF("copyItemAtPath:toPath:error:", fm2_copy);
    K = native_class("MPMusicPlayerController", "NSObject", 8);
    DEF("+iPodMusicPlayer", mp_player); DEF("+applicationMusicPlayer", mp_player); DEF("playbackState", mp_zero);
    DEF("nowPlayingItem", mp_zero); DEF("beginGeneratingPlaybackNotifications", mp_nothing);
    DEF("endGeneratingPlaybackNotifications", mp_nothing); DEF("stop", mp_nothing); DEF("pause", mp_nothing);
    K = native_class("UIDevice", "NSObject", 8);
    DEF("uniqueIdentifier", dev_unique);
}
