/* Headless desktop host: an EGL pbuffer with a GLES 1 context (Mesa), frames saved as PPM on request,
 * scripted touches. For testing the port without a phone.
 *   ppnative <game.so> <exe> <bundle> <documents>
 *   NATIVE_SECONDS=n   quit after n seconds (default 20)
 *   NATIVE_FRAMES=a,b  save those presented frames to /tmp/nf/frame_<n>.ppm
 *   NATIVE_TOUCH="t:x,y;t:x,y-x2,y2"  taps (or drags) at t seconds, in points
 *     (in window pixels when NATIVE_TOUCH_WINDOW is set)
 *   NATIVE_TILT="t:x,y,z;..."  accelerometer from t seconds */
#include "rt.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES/gl.h>
#include <sys/stat.h>
#include <time.h>

int game_start(const char *game_so, const char *exe, const char *bundle, const char *documents);
void ui_touch(int id, int action, float x, float y);
extern float accel_x, accel_y, accel_z;
extern int frames_presented;

static EGLDisplay dpy; static EGLSurface surf; static EGLContext ctx;
static int W = 480, H = 320;
static double t0, quit_at = 20;
static char frames_spec[512], touch_spec[2048], tilt_spec[2048];
/* the text prompt answers with NATIVE_TYPE (or cancels when it is not set) */
static int text_waiting;
void platform_text_prompt(const char *initial) { rt_log("[desktop] text prompt (\"%s\")", initial); text_waiting = 1; }
int platform_text_poll(char *buf, size_t n) {
    if (!text_waiting) return 0;
    text_waiting = 0;
    const char *t = getenv("NATIVE_TYPE");
    if (!t) return -1;
    snprintf(buf, n, "%s", t);
    return 1;
}

double platform_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9 - t0; }
void platform_window_size(int *w, int *h) { *w = W; *h = H; }
/* Desktop GL (compatibility profile) stands in for GLES 1 here: the same fixed-function pipeline,
 * with a few names and types that differ. The "window" is a framebuffer object. */
static GLuint fbo;
static void (*d_ortho)(double, double, double, double, double, double);
static void (*d_frustum)(double, double, double, double, double, double);
static void (*d_depthrange)(double, double);
static void (*d_clipplane)(GLenum, const double *);
static void (*d_bindfb)(GLenum, GLuint);
static void w_orthof(float l, float r, float b, float t, float n, float f) { d_ortho(l, r, b, t, n, f); }
static void w_frustumf(float l, float r, float b, float t, float n, float f) { d_frustum(l, r, b, t, n, f); }
static void w_depthrangef(float n, float f) { d_depthrange(n, f); }
static void w_clipplanef(GLenum p, const float *e) { double d[4] = {e[0], e[1], e[2], e[3]}; d_clipplane(p, d); }
static void w_bindfb(GLenum t, GLuint f) { (void)t; d_bindfb(0x8D40, f ? f : fbo); }
/* PPN_GLES1=1: a real OpenGL ES 1 context (Mesa's libGLESv1_CM), as on a phone: GL_FIXED vertex
 * data and the OES framebuffer calls work as they do there */
static int es1;
static void *es1_lib;
#include <dlfcn.h>
/* Desktop GL has no GL_FIXED (16.16) vertex arrays, which GLES 1 games use: the array calls are
 * remembered, and before a draw any fixed-point array is converted to floats in a scratch copy.
 * Buffer objects are shadowed so arrays inside them can be read. */
#define GL_FIXED_ 0x140C
typedef struct { int size; GLenum type; GLsizei stride; const void *ptr; GLuint buf; int on; } Arr;
static Arr arr_v, arr_c, arr_n, arr_t[8];
static int client_unit;
static GLuint cur_array, cur_element;
typedef struct { GLuint id; uint8_t *data; size_t n; } Shadow;
static Shadow shadows[4096]; static int nshadow;
static Shadow *shadow(GLuint id, int make) {
    for (int i = 0; i < nshadow; i++) if (shadows[i].id == id) return &shadows[i];
    if (!make || nshadow == 4096) return NULL;
    shadows[nshadow].id = id; shadows[nshadow].data = NULL; shadows[nshadow].n = 0;
    return &shadows[nshadow++];
}
static void (*r_vp)(GLint, GLenum, GLsizei, const void *), (*r_tp)(GLint, GLenum, GLsizei, const void *),
    (*r_cp)(GLint, GLenum, GLsizei, const void *), (*r_np)(GLenum, GLsizei, const void *),
    (*r_bind)(GLenum, GLuint), (*r_bdata)(GLenum, GLsizeiptr, const void *, GLenum),
    (*r_bsub)(GLenum, GLintptr, GLsizeiptr, const void *), (*r_da)(GLenum, GLint, GLsizei),
    (*r_de)(GLenum, GLsizei, GLenum, const void *), (*r_ecs)(GLenum), (*r_dcs)(GLenum), (*r_cat)(GLenum);
static void set_arr(Arr *a, int size, GLenum type, GLsizei stride, const void *p) {
    a->size = size; a->type = type; a->stride = stride; a->ptr = p; a->buf = cur_array;
}
static void w_vp(GLint s, GLenum t, GLsizei st, const void *p) { set_arr(&arr_v, s, t, st, p); if (t != GL_FIXED_) r_vp(s, t, st, p); }
static void w_tp(GLint s, GLenum t, GLsizei st, const void *p) { set_arr(&arr_t[client_unit & 7], s, t, st, p); if (t != GL_FIXED_) r_tp(s, t, st, p); }
static void w_cp(GLint s, GLenum t, GLsizei st, const void *p) { set_arr(&arr_c, s, t, st, p); if (t != GL_FIXED_) r_cp(s, t, st, p); }
static void w_np(GLenum t, GLsizei st, const void *p) { set_arr(&arr_n, 3, t, st, p); if (t != GL_FIXED_) r_np(t, st, p); }
static void w_cat(GLenum u) { client_unit = (int)(u - GL_TEXTURE0); r_cat(u); }
static Arr *arr_of(GLenum cap) {
    return cap == GL_VERTEX_ARRAY ? &arr_v : cap == GL_COLOR_ARRAY ? &arr_c : cap == GL_NORMAL_ARRAY ? &arr_n
         : cap == GL_TEXTURE_COORD_ARRAY ? &arr_t[client_unit & 7] : NULL;
}
static void w_ecs(GLenum cap) { Arr *a = arr_of(cap); if (a) a->on = 1; r_ecs(cap); }
static void w_dcs(GLenum cap) { Arr *a = arr_of(cap); if (a) a->on = 0; r_dcs(cap); }
static void w_bind(GLenum t, GLuint b) { if (t == GL_ARRAY_BUFFER) cur_array = b; else cur_element = b; r_bind(t, b); }
static void w_bdata(GLenum t, GLsizeiptr n, const void *d, GLenum u) {
    Shadow *sh = shadow(t == GL_ARRAY_BUFFER ? cur_array : cur_element, 1);
    if (sh) { sh->data = realloc(sh->data, (size_t)n ? (size_t)n : 1); sh->n = (size_t)n; if (d) memcpy(sh->data, d, (size_t)n); }
    r_bdata(t, n, d, u);
}
static void w_bsub(GLenum t, GLintptr o, GLsizeiptr n, const void *d) {
    Shadow *sh = shadow(t == GL_ARRAY_BUFFER ? cur_array : cur_element, 0);
    if (sh && (size_t)(o + n) <= sh->n) memcpy(sh->data + o, d, (size_t)n);
    r_bsub(t, o, n, d);
}
static const uint8_t *arr_base(const Arr *a) {
    if (!a->buf) return a->ptr;
    Shadow *sh = shadow(a->buf, 0);
    return sh && sh->data ? sh->data + (uintptr_t)a->ptr : NULL;
}
/* converts the enabled fixed-point arrays for vertices [0, count); returns scratch buffers to free */
static int fix_arrays(GLint count, float **scratch) {
    Arr *list[11] = {&arr_v, &arr_c, &arr_n}; int n = 3;
    for (int u = 0; u < 8; u++) list[n++] = &arr_t[u];
    int k = 0, fixed = 0;
    for (int i = 0; i < n; i++) if (list[i]->on && list[i]->type == GL_FIXED_) fixed = 1;
    if (!fixed) return 0;
    r_bind(GL_ARRAY_BUFFER, 0);
    for (int i = 0; i < n; i++) {
        Arr *a = list[i];
        if (!a->on || a->type != GL_FIXED_) continue;
        const uint8_t *b = arr_base(a);
        int stride = a->stride ? a->stride : 4 * a->size;
        float *f = malloc((size_t)count * a->size * 4 + 4);
        for (GLint v = 0; v < count && b; v++)
            for (int e = 0; e < a->size; e++) { int32_t x; memcpy(&x, b + (size_t)v * stride + 4 * e, 4); f[v * a->size + e] = x / 65536.0f; }
        scratch[k++] = f;
        if (a == &arr_v) r_vp(a->size, GL_FLOAT, 0, f);
        else if (a == &arr_c) r_cp(a->size, GL_FLOAT, 0, f);
        else if (a == &arr_n) r_np(GL_FLOAT, 0, f);
        else { r_cat(GL_TEXTURE0 + (GLenum)(a - arr_t)); r_tp(a->size, GL_FLOAT, 0, f); r_cat(GL_TEXTURE0 + (GLenum)client_unit); }
    }
    return k;
}
static void unfix(int k, float **scratch) {
    for (int i = 0; i < k; i++) free(scratch[i]);
    if (k) r_bind(GL_ARRAY_BUFFER, cur_array);
}
static void w_da(GLenum m, GLint first, GLsizei count) {
    float *sc[11]; int k = fix_arrays(first + count, sc);
    r_da(m, first, count); unfix(k, sc);
}
static void w_de(GLenum m, GLsizei count, GLenum type, const void *idx) {
    const uint8_t *ip = idx;
    if (cur_element) { Shadow *sh = shadow(cur_element, 0); ip = sh && sh->data ? sh->data + (uintptr_t)idx : NULL; }
    GLint maxi = 0;
    for (GLsizei i = 0; ip && i < count; i++) {
        GLint v = type == GL_UNSIGNED_BYTE ? ip[i] : ((const uint16_t *)ip)[i];
        if (v > maxi) maxi = v;
    }
    float *sc[11]; int k = fix_arrays(maxi + 1, sc);
    r_de(m, count, type, idx); unfix(k, sc);
}
#define WRAP(nm, w, r) if (!strcmp(name, nm)) { r = (void *)eglGetProcAddress(nm); return (void *)w; }
static void load_wrapped(void) {      /* all of them, since a draw may convert without the game binding */
    const char *names[] = {"glVertexPointer", "glTexCoordPointer", "glColorPointer", "glNormalPointer", "glBindBuffer",
        "glBufferData", "glBufferSubData", "glDrawArrays", "glDrawElements", "glEnableClientState",
        "glDisableClientState", "glClientActiveTexture"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) platform_gl_proc(names[i]);
}

void *platform_gl_proc(const char *name) {
    if (!es1) {
        WRAP("glVertexPointer", w_vp, r_vp) WRAP("glTexCoordPointer", w_tp, r_tp) WRAP("glColorPointer", w_cp, r_cp)
        WRAP("glNormalPointer", w_np, r_np) WRAP("glBindBuffer", w_bind, r_bind) WRAP("glBufferData", w_bdata, r_bdata)
        WRAP("glBufferSubData", w_bsub, r_bsub) WRAP("glDrawArrays", w_da, r_da) WRAP("glDrawElements", w_de, r_de)
        WRAP("glEnableClientState", w_ecs, r_ecs) WRAP("glDisableClientState", w_dcs, r_dcs)
        WRAP("glClientActiveTexture", w_cat, r_cat)
    }
    if (es1) {
        if (!strcmp(name, "glBindFramebufferOES")) return (void *)w_bindfb;
        void *p = es1_lib ? dlsym(es1_lib, name) : NULL;
        return p ? p : (void *)eglGetProcAddress(name);
    }
    if (!strcmp(name, "glOrthof")) return (void *)w_orthof;
    if (!strcmp(name, "glFrustumf")) return (void *)w_frustumf;
    if (!strcmp(name, "glDepthRangef")) return (void *)w_depthrangef;
    if (!strcmp(name, "glClipPlanef")) return (void *)w_clipplanef;
    if (!strcmp(name, "glBindFramebufferOES")) return (void *)w_bindfb;
    if (!strcmp(name, "glBlendEquationOES")) return (void *)eglGetProcAddress("glBlendEquation");
    return (void *)eglGetProcAddress(name);
}

static void save_frame(int n) {
    mkdir("/tmp/nf", 0755);
    char p[256]; snprintf(p, sizeof p, "/tmp/nf/frame_%d.ppm", n);
    unsigned char *px = malloc((size_t)W * H * 4);
    void (*rp)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) = (void *)eglGetProcAddress("glReadPixels");
    rp(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    FILE *f = fopen(p, "wb");
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int y = H - 1; y >= 0; y--) for (int x = 0; x < W; x++) fwrite(px + 4 * ((size_t)y * W + x), 1, 3, f);
    fclose(f); free(px);
    rt_log("[desktop] saved %s", p);
}

static int wanted(int n) {
    char *s = frames_spec;
    while (*s) { if (atoi(s) == n) return 1; s = strchr(s, ','); if (!s) break; s++; }
    return 0;
}

int platform_frame(void) {
    if (wanted(frames_presented)) save_frame(frames_presented);
    /* black bars: the game clears only its own area */
    void (*cc)(float, float, float, float) = (void *)eglGetProcAddress("glClearColor");
    void (*cl)(GLbitfield) = (void *)eglGetProcAddress("glClear");
    void (*dis)(GLenum) = (void *)eglGetProcAddress("glDisable");
    void (*en)(GLenum) = (void *)eglGetProcAddress("glEnable");
    void (*gf)(GLenum, GLfloat *) = (void *)eglGetProcAddress("glGetFloatv");
    GLboolean (*ie)(GLenum) = (void *)eglGetProcAddress("glIsEnabled");
    float old[4]; gf(GL_COLOR_CLEAR_VALUE, old);
    int sc = ie(GL_SCISSOR_TEST);
    dis(GL_SCISSOR_TEST); cc(0, 0, 0, 1); cl(GL_COLOR_BUFFER_BIT);
    cc(old[0], old[1], old[2], old[3]); if (sc) en(GL_SCISSOR_TEST);
    if (frames_presented % 120 == 0) rt_log("[desktop] frame %d at %.1fs", frames_presented, platform_time());
    return 1;
}

/* scripted input */
static double next_touch_t = -1; static char *touch_p;
static void script_input(void) {
    double t = platform_time();
    while (touch_p && *touch_p) {
        double at = atof(touch_p);
        if (at > t) break;
        char *colon = strchr(touch_p, ':'); if (!colon) { touch_p = NULL; break; }
        float x, y, x2, y2;
        int n = sscanf(colon + 1, "%f,%f-%f,%f", &x, &y, &x2, &y2);
        static int id = 1; id++;
        if (getenv("NATIVE_TOUCH_WINDOW")) {   /* window pixels, converted as a real tap would be */
            void gl_to_logical(float, float, float *, float *);
            gl_to_logical(x, y, &x, &y); if (n == 4) gl_to_logical(x2, y2, &x2, &y2);
        }
        ui_touch(id, 0, x, y);
        if (n == 4) for (int k = 1; k <= 8; k++) ui_touch(id, 1, x + (x2 - x) * k / 8, y + (y2 - y) * k / 8);
        ui_touch(id, 2, n == 4 ? x2 : x, n == 4 ? y2 : y);
        rt_log("[desktop] touch at %.1f,%.1f", x, y);
        touch_p = strchr(colon, ';'); if (touch_p) touch_p++;
    }
    for (char *p = tilt_spec; p && *p;) {
        double at = atof(p); char *colon = strchr(p, ':'); if (!colon) break;
        if (at <= t) sscanf(colon + 1, "%f,%f,%f", &accel_x, &accel_y, &accel_z);
        p = strchr(colon, ';'); if (p) p++;
    }
    (void)next_touch_t;
}

int platform_pump(void) {
    script_input();
    return platform_time() < quit_at;
}

void platform_init(int w, int h) {
    W = w; H = h;
    setenv("EGL_PLATFORM", "surfaceless", 0);
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL)) rt_fatal(NULL, "eglInitialize");
    es1 = getenv("PPN_GLES1") != NULL;          /* needs a Mesa built with GLES 1 */
    if (es1) es1_lib = dlopen("libGLESv1_CM.so.1", RTLD_NOW);
    eglBindAPI(es1 ? EGL_OPENGL_ES_API : EGL_OPENGL_API);
    EGLint cattrs[] = {EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE};
    EGLConfig cfg = EGL_NO_CONFIG_KHR;
    if (es1) {          /* Mesa wants a config for a GLES 1 context */
        EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
        EGLint n = 0;
        if (!eglChooseConfig(dpy, want, &cfg, 1, &n) || !n) cfg = EGL_NO_CONFIG_KHR;
    }
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es1 ? cattrs : cattrs + 2);
    if (!ctx) rt_log("[desktop] eglCreateContext: %#x", eglGetError());
    if (!ctx) rt_fatal(NULL, "no GL context");
    surf = EGL_NO_SURFACE;
    eglMakeCurrent(dpy, surf, surf, ctx);
    d_ortho = (void *)eglGetProcAddress("glOrtho"); d_frustum = (void *)eglGetProcAddress("glFrustum");
    d_depthrange = (void *)eglGetProcAddress("glDepthRange"); d_clipplane = (void *)eglGetProcAddress("glClipPlane");
    const char *x = es1 ? "OES" : "";
    char n[64];
#define GP(name) (snprintf(n, sizeof n, "%s%s", name, x), (void *)eglGetProcAddress(n))
    d_bindfb = GP("glBindFramebuffer");
    void (*genfb)(GLsizei, GLuint *) = GP("glGenFramebuffers");
    void (*genrb)(GLsizei, GLuint *) = GP("glGenRenderbuffers");
    void (*bindrb)(GLenum, GLuint) = GP("glBindRenderbuffer");
    void (*rbstore)(GLenum, GLenum, GLsizei, GLsizei) = GP("glRenderbufferStorage");
    void (*fbrb)(GLenum, GLenum, GLenum, GLuint) = GP("glFramebufferRenderbuffer");
#undef GP
    GLuint rb[2];
    genfb(1, &fbo); genrb(2, rb);
    d_bindfb(0x8D40, fbo);
    bindrb(0x8D41, rb[0]); rbstore(0x8D41, 0x8058, W, H); fbrb(0x8D40, 0x8CE0, 0x8D41, rb[0]);
    bindrb(0x8D41, rb[1]); rbstore(0x8D41, 0x88F0, W, H);
    if (es1) { fbrb(0x8D40, 0x8D00, 0x8D41, rb[1]); fbrb(0x8D40, 0x8D20, 0x8D41, rb[1]); }
    else fbrb(0x8D40, 0x821A, 0x8D41, rb[1]);
    if (!es1) load_wrapped();
    const GLubyte *(*gs)(GLenum) = (void *)eglGetProcAddress("glGetString");
    rt_log("[desktop] GL: %s / %s", gs(GL_VERSION), gs(GL_RENDERER));
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: %s <game.so> <exe> <bundle> <documents>\n", argv[0]); return 2; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    t0 = 0; t0 = platform_time();
    if (getenv("NATIVE_SECONDS")) quit_at = atof(getenv("NATIVE_SECONDS"));
    if (getenv("NATIVE_FRAMES")) snprintf(frames_spec, sizeof frames_spec, "%s", getenv("NATIVE_FRAMES"));
    if (getenv("NATIVE_TOUCH")) snprintf(touch_spec, sizeof touch_spec, "%s", getenv("NATIVE_TOUCH"));
    if (getenv("NATIVE_TILT")) snprintf(tilt_spec, sizeof tilt_spec, "%s", getenv("NATIVE_TILT"));
    touch_p = touch_spec;
    platform_init(W, H);
    mkdir(argv[4], 0755);
    return game_start(argv[1], argv[2], argv[3], argv[4]);
}
