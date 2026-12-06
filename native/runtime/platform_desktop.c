/* Headless desktop host: an EGL pbuffer with a GLES 1 context (Mesa), frames saved as PPM on request,
 * scripted touches. For testing the port without a phone.
 *   ppnative <game.so> <exe> <bundle> <documents>
 *   NATIVE_SECONDS=n   quit after n seconds (default 20)
 *   NATIVE_FRAMES=a,b  save those presented frames to /tmp/nf/frame_<n>.ppm
 *   NATIVE_TOUCH="t:x,y;t:x,y-x2,y2"  taps (or drags) at t seconds, in points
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
void *platform_gl_proc(const char *name) {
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
    eglBindAPI(EGL_OPENGL_API);
    EGLint cattrs[] = {EGL_NONE};
    ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, cattrs);
    if (!ctx) rt_fatal(NULL, "no GL context");
    surf = EGL_NO_SURFACE;
    eglMakeCurrent(dpy, surf, surf, ctx);
    d_ortho = (void *)eglGetProcAddress("glOrtho"); d_frustum = (void *)eglGetProcAddress("glFrustum");
    d_depthrange = (void *)eglGetProcAddress("glDepthRange"); d_clipplane = (void *)eglGetProcAddress("glClipPlane");
    d_bindfb = (void *)eglGetProcAddress("glBindFramebuffer");
    void (*genfb)(GLsizei, GLuint *) = (void *)eglGetProcAddress("glGenFramebuffers");
    void (*genrb)(GLsizei, GLuint *) = (void *)eglGetProcAddress("glGenRenderbuffers");
    void (*bindrb)(GLenum, GLuint) = (void *)eglGetProcAddress("glBindRenderbuffer");
    void (*rbstore)(GLenum, GLenum, GLsizei, GLsizei) = (void *)eglGetProcAddress("glRenderbufferStorage");
    void (*fbrb)(GLenum, GLenum, GLenum, GLuint) = (void *)eglGetProcAddress("glFramebufferRenderbuffer");
    GLuint rb[2];
    genfb(1, &fbo); genrb(2, rb);
    d_bindfb(0x8D40, fbo);
    bindrb(0x8D41, rb[0]); rbstore(0x8D41, 0x8058, W, H); fbrb(0x8D40, 0x8CE0, 0x8D41, rb[0]);
    bindrb(0x8D41, rb[1]); rbstore(0x8D41, 0x88F0, W, H); fbrb(0x8D40, 0x821A, 0x8D41, rb[1]);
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
