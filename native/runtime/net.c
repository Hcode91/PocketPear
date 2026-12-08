/* Networking (first needed by Battlefield: Bad Company 2). Games here have no network: their servers
 * are long gone, so reachability says "not reachable", and sockets, streams, host lookups and
 * Bonjour services fail as they would with the phone offline. Also NSData / CFData, CFBoolean and the
 * rest of the Core Foundation calls that came with it. */
#include "objc.h"
#include <ctype.h>
#include <sys/stat.h>
#define IMP(n) void IMP_##n(CPU *c)

uint32_t ns_string_new(const char *s);
uint32_t url_with(const char *path);
static uint32_t S(const char *s) { return objc_sel(s); }

/* ------------------------------------------------------------------ reachability: never reachable */
static uint32_t reach_obj(void) { static uint32_t o; if (!o) o = objc_alloc(objc_class("NSObject")); obj_retain(o); return o; }
IMP(_SCNetworkReachabilityCreateWithAddress) { RET(c, reach_obj()); }
IMP(_SCNetworkReachabilityCreateWithName) { RET(c, reach_obj()); }
IMP(_SCNetworkReachabilityGetFlags) { if (ARG(c, 1)) ST32(ARG(c, 1), 0); RET(c, 1); }
IMP(_SCNetworkReachabilitySetCallback) { RET(c, 1); }
IMP(_SCNetworkReachabilityScheduleWithRunLoop) { RET(c, 1); }
IMP(_SCNetworkReachabilityUnscheduleFromRunLoop) { RET(c, 1); }

/* ------------------------------------------------------------------ CFSocket, CFStream, CFHost, CFNetService */
IMP(_CFSocketCreate) { RET(c, 0); }
IMP(_CFSocketCreateWithNative) { RET(c, 0); }
IMP(_CFSocketConnectToAddress) { RET(c, (uint32_t)-1); }      /* kCFSocketError */
IMP(_CFSocketSetAddress) { RET(c, (uint32_t)-1); }
IMP(_CFSocketSendData) { RET(c, (uint32_t)-1); }
IMP(_CFSocketCopyAddress) { RET(c, 0); }
IMP(_CFSocketCopyPeerAddress) { RET(c, 0); }
IMP(_CFSocketCreateRunLoopSource) { RET(c, 0); }
IMP(_CFSocketEnableCallBacks) { (void)c; }
IMP(_CFSocketGetNative) { RET(c, (uint32_t)-1); }
IMP(_CFSocketInvalidate) { (void)c; }
IMP(_CFSocketIsValid) { RET(c, 0); }
IMP(_CFSocketSetSocketFlags) { (void)c; }
IMP(_CFStreamCreatePairWithSocket) { if (ARG(c, 2)) ST32(ARG(c, 2), 0); if (ARG(c, 3)) ST32(ARG(c, 3), 0); }
IMP(_CFStreamCreatePairWithSocketToHost) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); if (ARG(c, 4)) ST32(ARG(c, 4), 0); }
IMP(_CFHTTPMessageCreateRequest) { RET(c, 0); }
IMP(_CFReadStreamCreateForHTTPRequest) { RET(c, 0); }
IMP(_CFReadStreamOpen) { RET(c, 0); }
IMP(_CFReadStreamClose) { (void)c; }
IMP(_CFReadStreamGetStatus) { RET(c, 7); }                   /* kCFStreamStatusError */
/* CFStreamError is returned through a hidden pointer (r0) */
IMP(_CFReadStreamGetError) { if (ARG(c, 0)) { ST32(ARG(c, 0), 0); ST32(ARG(c, 0) + 4, 0); } }
IMP(_CFReadStreamHasBytesAvailable) { RET(c, 0); }
IMP(_CFReadStreamRead) { RET(c, (uint32_t)-1); }
IMP(_CFReadStreamCopyProperty) { RET(c, 0); }
IMP(_CFReadStreamSetProperty) { RET(c, 0); }
IMP(_CFReadStreamSetClient) { RET(c, 0); }
IMP(_CFReadStreamScheduleWithRunLoop) { (void)c; }
IMP(_CFReadStreamUnscheduleFromRunLoop) { (void)c; }
IMP(_CFWriteStreamWrite) { RET(c, (uint32_t)-1); }
IMP(_CFWriteStreamCanAcceptBytes) { RET(c, 0); }
IMP(_CFWriteStreamGetError) { if (ARG(c, 0)) { ST32(ARG(c, 0), 0); ST32(ARG(c, 0) + 4, 0); } }
IMP(_CFWriteStreamSetProperty) { RET(c, 0); }
IMP(_CFWriteStreamSetClient) { RET(c, 0); }
IMP(_CFWriteStreamScheduleWithRunLoop) { (void)c; }
IMP(_CFWriteStreamUnscheduleFromRunLoop) { (void)c; }
IMP(_CFHostStartInfoResolution) { RET(c, 0); }
IMP(_CFHostGetAddressing) { if (ARG(c, 1)) ST32(ARG(c, 1), 0); RET(c, 0); }
IMP(_CFNetServiceCreate) { RET(c, 0); }
IMP(_CFNetServiceBrowserCreate) { RET(c, 0); }
IMP(_CFNetServiceBrowserInvalidate) { (void)c; }
IMP(_CFNetServiceBrowserScheduleWithRunLoop) { (void)c; }
IMP(_CFNetServiceBrowserUnscheduleFromRunLoop) { (void)c; }
IMP(_CFNetServiceBrowserSearchForServices) { RET(c, 0); }
IMP(_CFNetServiceBrowserStopSearch) { (void)c; }
IMP(_CFNetServiceCancel) { (void)c; }
IMP(_CFNetServiceGetAddressing) { RET(c, 0); }
IMP(_CFNetServiceGetName) { RET(c, 0); }
IMP(_CFNetServiceRegisterWithOptions) { RET(c, 0); }
IMP(_CFNetServiceResolveWithTimeout) { RET(c, 0); }
IMP(_CFNetServiceScheduleWithRunLoop) { (void)c; }
IMP(_CFNetServiceUnscheduleFromRunLoop) { (void)c; }
IMP(_CFNetServiceSetClient) { RET(c, 0); }
IMP(_CFRunLoopAddSource) { (void)c; }
IMP(_CFRunLoopRemoveSource) { (void)c; }
IMP(_CFRunLoopRemoveTimer) {   /* stops the timer: it's an NSTimer underneath */
    if (ARG(c, 1)) objc_send(c, ARG(c, 1), S("invalidate"), 0);
}

/* ------------------------------------------------------------------ NSData / CFData: isa, length, bytes, capacity */
static uint32_t cls_data, cls_mdata, cls_bool;
static uint32_t data_new(uint32_t cls, const void *bytes, uint32_t n, uint32_t cap) {
    uint32_t o = objc_alloc(cls);
    if (cap < n) cap = n;
    uint32_t p = gmalloc(cap ? cap : 1);
    if (bytes && n) memcpy(PTR(p), bytes, n);
    ST32(o + 4, n); ST32(o + 8, p); ST32(o + 12, cap ? cap : 1);
    return o;
}
static void data_append(uint32_t d, const void *bytes, uint32_t n) {
    uint32_t len = LD32(d + 4), cap = LD32(d + 12), p = LD32(d + 8);
    if (len + n > cap) {
        uint32_t nc = (len + n) * 2, np = gmalloc(nc);
        if (len) memcpy(PTR(np), PTR(p), len);
        gfree(p); p = np; ST32(d + 8, p); ST32(d + 12, nc);
    }
    memcpy(PTR(p + len), bytes, n); ST32(d + 4, len + n);
}
IMP(_CFDataCreate) { RET(c, data_new(cls_data, PTR(ARG(c, 1)), ARG(c, 2), 0)); }
IMP(_CFDataCreateWithBytesNoCopy) { RET(c, data_new(cls_data, PTR(ARG(c, 1)), ARG(c, 2), 0)); }
IMP(_CFDataCreateMutable) { RET(c, data_new(cls_mdata, NULL, 0, ARG(c, 1) ? ARG(c, 1) : 64)); }
IMP(_CFDataGetBytePtr) { RET(c, ARG(c, 0) ? LD32(ARG(c, 0) + 8) : 0); }
IMP(_CFDataGetLength) { RET(c, ARG(c, 0) ? LD32(ARG(c, 0) + 4) : 0); }
IMP(_CFDataGetBytes) {   /* (data, CFRange{loc, len}, buffer) */
    uint32_t d = ARG(c, 0), loc = ARG(c, 1), n = ARG(c, 2), buf = ARG(c, 3);
    if (d && loc + n <= LD32(d + 4)) memcpy(PTR(buf), PTR(LD32(d + 8) + loc), n);
}
IMP(_CFDataAppendBytes) { data_append(ARG(c, 0), PTR(ARG(c, 1)), ARG(c, 2)); }

NM(dt_length) { c->r[0] = LD32(SELF + 4); }
NM(dt_bytes) { c->r[0] = LD32(SELF + 8); }
NM(dt_with_bytes) { c->r[0] = autorelease(data_new(SELF, PTR(c->r[2]), c->r[3], 0)); }
NM(dt_init_bytes) {
    uint32_t self = SELF, n = c->r[3], p = gmalloc(n ? n : 1);
    if (n) memcpy(PTR(p), PTR(c->r[2]), n);
    ST32(self + 4, n); ST32(self + 8, p); ST32(self + 12, n ? n : 1);
}
NM(dt_init) { uint32_t self = SELF; ST32(self + 4, 0); ST32(self + 8, gmalloc(16)); ST32(self + 12, 16); }
NM(dt_data) { c->r[0] = autorelease(data_new(SELF, NULL, 0, 16)); }
NM(dt_with_capacity) { c->r[0] = autorelease(data_new(SELF, NULL, 0, c->r[2] ? c->r[2] : 16)); }
NM(dt_with_file) {
    char p[1024]; FILE *f = c->r[2] ? fopen(host_path(ns_cstr(c->r[2]), p, sizeof p), "rb") : NULL;
    if (!f) { c->r[0] = 0; return; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t o = data_new(SELF, NULL, (uint32_t)n, (uint32_t)n);
    if (n > 0 && fread(PTR(LD32(o + 8)), 1, (size_t)n, f) != (size_t)n) ST32(o + 4, 0);
    fclose(f);
    c->r[0] = autorelease(o);
}
NM(dt_write_file) {
    char p[1024]; FILE *f = c->r[2] ? fopen(host_path(ns_cstr(c->r[2]), p, sizeof p), "wb") : NULL;
    if (!f) { c->r[0] = 0; return; }
    uint32_t n = LD32(SELF + 4);
    c->r[0] = fwrite(PTR(LD32(SELF + 8)), 1, n, f) == n;
    fclose(f);
}
NM(dt_append_bytes) { data_append(SELF, PTR(c->r[2]), c->r[3]); }
NM(dt_append_data) { uint32_t o = c->r[2]; if (o) data_append(SELF, PTR(LD32(o + 8)), LD32(o + 4)); }
NM(dt_set_length) {
    uint32_t self = SELF, n = c->r[2], len = LD32(self + 4);
    if (n > len) { uint8_t *z = calloc(1, n - len); data_append(self, z, n - len); free(z); } else ST32(self + 4, n);
}
NM(dt_dealloc) { uint32_t self = SELF; gfree(LD32(self + 8)); gfree(self); }
NM(dt_copy) { c->r[0] = data_new(cls_data, PTR(LD32(SELF + 8)), LD32(SELF + 4), 0); }

/* ------------------------------------------------------------------ CFBoolean, CFGetTypeID */
static uint32_t bool_true, bool_false;
IMP(_CFBooleanGetTypeID) { RET(c, 21); }
IMP(_CFBooleanGetValue) { RET(c, ARG(c, 0) ? LD32(ARG(c, 0) + 4) != 0 : 0); }
IMP(_CFGetTypeID) {
    uint32_t o = ARG(c, 0);
    if (!o) { RET(c, 0); return; }
    uint32_t k = object_class(o);
    RET(c, k == cls_bool ? 21 : is_kind_of(o, objc_class("NSString")) ? 7 : is_kind_of(o, objc_class("NSNumber")) ? 22
         : is_kind_of(o, objc_class("NSArray")) ? 19 : is_kind_of(o, objc_class("NSDictionary")) ? 18
         : is_kind_of(o, cls_data) ? 20 : 1);
}
IMP(_CFMakeCollectable) { RET(c, ARG(c, 0)); }

/* ------------------------------------------------------------------ CFString, CFURL */
IMP(_CFStringAppendCharacters) {   /* (mutable string, UniChar *, count): UTF-16 narrowed to bytes */
    uint32_t s = ARG(c, 0), chars = ARG(c, 1), n = ARG(c, 2);
    if (!s) return;
    uint32_t len = LD32(s + 12), old = LD32(s + 8), p = gmalloc(len + n + 1);
    if (len) memcpy(PTR(p), PTR(old), len);
    for (uint32_t k = 0; k < n; k++) { uint16_t ch = (uint16_t)(M[chars + 2 * k] | M[chars + 2 * k + 1] << 8); M[p + len + k] = ch < 256 ? (uint8_t)ch : '?'; }
    M[p + len + n] = 0;
    ST32(s + 8, p); ST32(s + 12, len + n);
    if (old) gfree(old);
}
IMP(_CFStringCompare) { RET(c, objc_send(c, ARG(c, 0), S("compare:options:"), 2, ARG(c, 1), ARG(c, 2))); }
IMP(_CFURLCreateWithString) { RET(c, ARG(c, 1) ? url_with(ns_cstr(ARG(c, 1))) : 0); }
IMP(_NSTemporaryDirectory) {
    char p[1100]; snprintf(p, sizeof p, "%s/tmp/", rt_documents_path);
    char d[1100]; snprintf(d, sizeof d, "%s/tmp", rt_documents_path); mkdir(d, 0755);
    RET(c, ns_string(p));
}

static NClass *K;
#define DEF(sel, fn) native_method(K, sel, fn)
void net_setup(void) {
    K = native_class("NSData", "NSObject", 16); cls_data = native_class_addr(K);
    DEF("length", dt_length); DEF("bytes", dt_bytes); DEF("+dataWithBytes:length:", dt_with_bytes);
    DEF("initWithBytes:length:", dt_init_bytes); DEF("init", dt_init); DEF("+data", dt_data);
    DEF("+dataWithContentsOfFile:", dt_with_file); DEF("writeToFile:atomically:", dt_write_file);
    DEF("dealloc", dt_dealloc); DEF("copy", dt_copy);
    K = native_class("NSMutableData", "NSData", 16); cls_mdata = native_class_addr(K);
    DEF("mutableBytes", dt_bytes); DEF("appendBytes:length:", dt_append_bytes); DEF("appendData:", dt_append_data);
    DEF("setLength:", dt_set_length); DEF("+dataWithCapacity:", dt_with_capacity); DEF("initWithCapacity:", dt_init);
    K = native_class("__NSCFBoolean", "NSNumber", 8); cls_bool = native_class_addr(K);
    bool_true = objc_alloc(cls_bool); ST32(bool_true + 4, 1); obj_retain(bool_true);
    bool_false = objc_alloc(cls_bool); ST32(bool_false + 4, 0); obj_retain(bool_false);
    uint32_t t = gmalloc(4); ST32(t, bool_true); rt_define_data("_kCFBooleanTrue", t);
    uint32_t f = gmalloc(4); ST32(f, bool_false); rt_define_data("_kCFBooleanFalse", f);
}
