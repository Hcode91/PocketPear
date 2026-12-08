/* Core Foundation, CoreGraphics and logging calls 2010-era games make (first needed by Glyder 2).
 * CF objects are the Foundation objects (toll-free): a CFArray is an NSArray, a CFString an NSString.
 * CoreGraphics drawing into image contexts isn't done yet: the calls are accepted and draw nothing. */
#include "objc.h"
#include <math.h>
#define IMP(n) void IMP_##n(CPU *c)

uint32_t ns_string_new(const char *s);
uint32_t ns_array(const uint32_t *items, uint32_t n);
uint32_t url_with(const char *path);
int plist_string(const char *data, size_t len, const char *key, char *out, size_t n);
static uint32_t S(const char *s) { return objc_sel(s); }

/* ------------------------------------------------------------------ logging and classes */
typedef struct { CPU *c; int reg; uint32_t mem; } ArgCursor;
char *guest_format(const char *fmt, ArgCursor *a);
IMP(_NSLog) {   /* the format, with its arguments from r1 on */
    ArgCursor a = {c, 1, c->r[13]};
    char *t = guest_format(ARG(c, 0) ? ns_cstr(ARG(c, 0)) : "", &a);
    rt_log("[NSLog] %s", t); free(t);
}
IMP(_NSLogv) { rt_log("[NSLog] %s", ns_cstr(ARG(c, 0))); }
IMP(_NSClassFromString) { RET(c, ARG(c, 0) ? objc_class(ns_cstr(ARG(c, 0))) : 0); }
IMP(_NSStringFromClass) { RET(c, ARG(c, 0) ? ns_string(class_name(ARG(c, 0))) : 0); }

/* ------------------------------------------------------------------ CFArray */
IMP(_CFArrayCreateMutable) {
    uint32_t a = ns_array(NULL, 0);
    obj_retain(a);
    ST32(a, objc_class("NSMutableArray"));
    RET(c, a);
}
IMP(_CFArrayGetCount) { RET(c, ARG(c, 0) ? objc_send(c, ARG(c, 0), S("count"), 0) : 0); }
IMP(_CFArrayGetValueAtIndex) { RET(c, objc_send(c, ARG(c, 0), S("objectAtIndex:"), 1, ARG(c, 1))); }
IMP(_CFArrayAppendValue) { objc_send(c, ARG(c, 0), S("addObject:"), 1, ARG(c, 1)); }

/* ------------------------------------------------------------------ CFString, CFURL, CFBundle, CFLocale */
IMP(_CFStringCreateWithCString) { RET(c, ARG(c, 1) ? ns_string_new(STR(ARG(c, 1))) : 0); }
IMP(_CFStringGetCStringPtr) { RET(c, ARG(c, 0) ? LD32(ARG(c, 0) + 8) : 0); }
IMP(_CFStringGetLength) { RET(c, ARG(c, 0) ? LD32(ARG(c, 0) + 12) : 0); }
IMP(_CFURLCreateFromFileSystemRepresentation) {
    uint32_t n = ARG(c, 2); char p[1024];
    if (n >= sizeof p) n = sizeof p - 1;
    memcpy(p, PTR(ARG(c, 1)), n); p[n] = 0;
    RET(c, url_with(p));
}
/* Info.plist string values (numbers, arrays and dictionaries aren't read) */
IMP(_CFBundleGetValueForInfoDictionaryKey) {
    char path[1100], out[512];
    snprintf(path, sizeof path, "%s/Info.plist", rt_bundle_path);
    FILE *f = fopen(path, "rb");
    uint32_t r = 0;
    if (f) {
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        char *d = malloc((size_t)n + 1);
        if (n > 0 && fread(d, 1, (size_t)n, f) == (size_t)n) {
            d[n] = 0;
            if (plist_string(d, (size_t)n, ns_cstr(ARG(c, 1)), out, sizeof out)) r = ns_string(out);
        }
        free(d); fclose(f);
    }
    RET(c, r);
}
IMP(_CFLocaleCopyCurrent) { RET(c, ns_string_new("en_GB")); }
IMP(_CFLocaleGetValue) {
    const char *k = ns_cstr(ARG(c, 1));
    RET(c, strstr(k, "Language") ? ns_string("en") : strstr(k, "Country") ? ns_string("GB") : 0);
}
IMP(_CFLocaleCopyPreferredLanguages) { uint32_t en = ns_string_new("en"); uint32_t a = ns_array(&en, 1); obj_retain(a); RET(c, a); }
IMP(_CFRunLoopGetCurrent) { RET(c, 1); }

/* ------------------------------------------------------------------ CFNetwork: no network here */
IMP(_CFHostCreateWithName) { RET(c, 0); }
IMP(_CFStreamCreatePairWithSocketToCFHost) { if (ARG(c, 3)) ST32(ARG(c, 3), 0); if (ARG(c, 4)) ST32(ARG(c, 4), 0); }
IMP(_CFWriteStreamOpen) { RET(c, 0); }
IMP(_CFWriteStreamClose) { (void)c; }
IMP(_CFWriteStreamGetStatus) { RET(c, 7); }          /* kCFStreamStatusError */

/* ------------------------------------------------------------------ CGRect and CGAffineTransform helpers
 * (a CGRect is four floats in r0-r3; one returned goes through a hidden pointer in r0) */
IMP(_CGRectGetMinX) { RETF(c, ARGF(c, 0)); }
IMP(_CGRectGetMinY) { RETF(c, ARGF(c, 1)); }
IMP(_CGRectGetMaxX) { RETF(c, ARGF(c, 0) + ARGF(c, 2)); }
IMP(_CGRectGetMaxY) { RETF(c, ARGF(c, 1) + ARGF(c, 3)); }
IMP(_CGRectGetMidX) { RETF(c, ARGF(c, 0) + ARGF(c, 2) / 2); }
IMP(_CGRectGetMidY) { RETF(c, ARGF(c, 1) + ARGF(c, 3) / 2); }
IMP(_CGRectGetWidth) { RETF(c, fabsf(ARGF(c, 2))); }
IMP(_CGRectGetHeight) { RETF(c, fabsf(ARGF(c, 3))); }
IMP(_CGRectIsEmpty) { RET(c, ARGF(c, 2) <= 0 || ARGF(c, 3) <= 0); }
static void rect_out(uint32_t p, float x, float y, float w, float h) { ST32(p, f2u(x)); ST32(p + 4, f2u(y)); ST32(p + 8, f2u(w)); ST32(p + 12, f2u(h)); }
IMP(_CGRectInset) {     /* (out, rect, dx, dy) */
    float x = ARGF(c, 1), y = ARGF(c, 2), w = ARGF(c, 3), h = ARGF(c, 4), dx = ARGF(c, 5), dy = ARGF(c, 6);
    rect_out(c->r[0], x + dx, y + dy, w - 2 * dx, h - 2 * dy);
}
IMP(_CGRectOffset) { rect_out(c->r[0], ARGF(c, 1) + ARGF(c, 5), ARGF(c, 2) + ARGF(c, 6), ARGF(c, 3), ARGF(c, 4)); }
IMP(_CGRectMake) { rect_out(c->r[0], ARGF(c, 1), ARGF(c, 2), ARGF(c, 3), ARGF(c, 4)); }
IMP(_CGAffineTransformScale) {      /* (out, t[6], sx, sy) */
    float t[6]; for (int i = 0; i < 6; i++) t[i] = ARGF(c, 1 + i);
    float sx = ARGF(c, 7), sy = ARGF(c, 8);
    float r[6] = {t[0] * sx, t[1] * sx, t[2] * sy, t[3] * sy, t[4], t[5]};
    for (int i = 0; i < 6; i++) ST32(c->r[0] + 4 * i, f2u(r[i]));
}
IMP(_CGAffineTransformMakeScale) {
    float r[6] = {ARGF(c, 1), 0, 0, ARGF(c, 2), 0, 0};
    for (int i = 0; i < 6; i++) ST32(c->r[0] + 4 * i, f2u(r[i]));
}

/* ------------------------------------------------------------------ CoreGraphics drawing: accepted, not drawn */
static uint32_t ctx_stack[8]; static int ctx_depth;
IMP(_CGColorSpaceCreateDeviceRGB) { RET(c, 1); }
IMP(_UIGraphicsBeginImageContext) { uint32_t ctx = gmalloc(16); if (ctx_depth < 8) ctx_stack[ctx_depth++] = ctx; }
IMP(_UIGraphicsEndImageContext) { if (ctx_depth) ctx_depth--; }
IMP(_UIGraphicsGetCurrentContext) { RET(c, ctx_depth ? ctx_stack[ctx_depth - 1] : 0); }
IMP(_UIGraphicsGetImageFromCurrentImageContext) { RET(c, 0); }
IMP(_UIImagePNGRepresentation) { RET(c, 0); }
#define CG_NOP(n) IMP(n) { (void)c; }
CG_NOP(_CGContextAddArcToPoint) CG_NOP(_CGContextAddRect) CG_NOP(_CGContextBeginPath) CG_NOP(_CGContextClosePath)
CG_NOP(_CGContextFillPath) CG_NOP(_CGContextFillRect) CG_NOP(_CGContextMoveToPoint) CG_NOP(_CGContextRestoreGState)
CG_NOP(_CGContextSaveGState) CG_NOP(_CGContextScaleCTM) CG_NOP(_CGContextSetAllowsAntialiasing)
CG_NOP(_CGContextSetFillColor) CG_NOP(_CGContextSetFillColorWithColor) CG_NOP(_CGContextSetLineWidth)
CG_NOP(_CGContextSetStrokeColor) CG_NOP(_CGContextSetStrokeColorSpace) CG_NOP(_CGContextStrokeLineSegments)
CG_NOP(_CGContextTranslateCTM) CG_NOP(_CGContextAddLineToPoint) CG_NOP(_CGContextStrokePath)
CG_NOP(_CGContextSetRGBFillColor) CG_NOP(_CGContextSetRGBStrokeColor)

void cf_setup(void) {
    static const uint32_t zero[8];
    uint32_t z = gmalloc(32), id = gmalloc(24);
    memcpy(M + z, zero, 32);
    float t[6] = {1, 0, 0, 1, 0, 0};
    for (int i = 0; i < 6; i++) ST32(id + 4 * i, f2u(t[i]));
    rt_define_data("_CGRectZero", z); rt_define_data("_CGPointZero", z); rt_define_data("_CGSizeZero", z);
    rt_define_data("_CGAffineTransformIdentity", id);
    rt_define_data("_kCFTypeArrayCallBacks", z); rt_define_data("_kCFTypeDictionaryKeyCallBacks", z);
    rt_define_data("_kCFTypeDictionaryValueCallBacks", z);
}
