/* Android host: EGL + GLES 1 on the game activity's surface, touches and the accelerometer from Java,
 * the name prompt as a Java dialog. The game runs on its own thread (started by nativeStart). */
#include "rt.h"
#include <jni.h>
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

int game_start(const char *game_so, const char *exe, const char *bundle, const char *documents);
void ui_touch(int id, int action, float x, float y);
void gl_set_surface(int w, int h);
void gl_to_logical(float x, float y, float *lx, float *ly);
extern float accel_x, accel_y, accel_z;

static JavaVM *jvm;
static jobject activity;
static ANativeWindow *window, *pending_window;
static EGLDisplay dpy = EGL_NO_DISPLAY; static EGLSurface surf = EGL_NO_SURFACE; static EGLContext ctx = EGL_NO_CONTEXT;
static EGLConfig cfg;
static int W, H;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int paused, surface_changed, quitting;
static void *gles;

double platform_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
void platform_window_size(int *w, int *h) { *w = W; *h = H; }
void *platform_gl_proc(const char *name) {
    if (!gles) gles = dlopen("libGLESv1_CM.so", RTLD_NOW);
    void *p = gles ? dlsym(gles, name) : NULL;
    if (!p) p = (void *)eglGetProcAddress(name);
    return p;
}

static void make_surface(void) {
    if (surf != EGL_NO_SURFACE) { eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroySurface(dpy, surf); surf = EGL_NO_SURFACE; }
    if (!window) return;
    surf = eglCreateWindowSurface(dpy, cfg, window, NULL);
    if (!ctx) {
        EGLint ca[] = {EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE};
        ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ca);
    }
    eglMakeCurrent(dpy, surf, surf, ctx);
    eglQuerySurface(dpy, surf, EGL_WIDTH, &W);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &H);
    eglSwapInterval(dpy, 1);
    gl_set_surface(W, H);
    rt_log("[android] surface %dx%d", W, H);
}

static void egl_init(void) {
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(dpy, NULL, NULL);
    EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT,
                      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
    EGLint n;
    if (!eglChooseConfig(dpy, attrs, &cfg, 1, &n) || !n) {
        EGLint a2[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT, EGL_DEPTH_SIZE, 16, EGL_NONE};
        eglChooseConfig(dpy, a2, &cfg, 1, &n);
    }
    make_surface();
}

/* waits while paused or without a window; picks up a new window */
static void wait_for_surface(void) {
    pthread_mutex_lock(&lock);
    while ((paused || !pending_window) && !quitting) pthread_cond_wait(&cond, &lock);
    if (surface_changed) {
        surface_changed = 0;
        window = pending_window;
        pthread_mutex_unlock(&lock);
        make_surface();
        return;
    }
    pthread_mutex_unlock(&lock);
}

int platform_frame(void) {
    eglSwapBuffers(dpy, surf);
    /* black bars: the game clears only its own area */
    glDisable(GL_SCISSOR_TEST);
    GLfloat old[4]; glGetFloatv(GL_COLOR_CLEAR_VALUE, old);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(old[0], old[1], old[2], old[3]);
    return 1;
}

int platform_pump(void) {
    wait_for_surface();
    return !quitting;
}

/* ------------------------------------------------------------------ text prompt */
static pthread_mutex_t text_lock = PTHREAD_MUTEX_INITIALIZER;
static int text_state;     /* 0 none, 1 waiting, 2 answered ok, 3 cancelled */
static char text_answer[256];

static JNIEnv *env_for_thread(void) {
    JNIEnv *env;
    if ((*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) (*jvm)->AttachCurrentThread(jvm, &env, NULL);
    return env;
}

void platform_text_prompt(const char *initial) {
    pthread_mutex_lock(&text_lock); text_state = 1; pthread_mutex_unlock(&text_lock);
    JNIEnv *env = env_for_thread();
    jclass k = (*env)->GetObjectClass(env, activity);
    jmethodID m = (*env)->GetMethodID(env, k, "showTextPrompt", "(Ljava/lang/String;)V");
    jstring s = (*env)->NewStringUTF(env, initial);
    (*env)->CallVoidMethod(env, activity, m, s);
    (*env)->DeleteLocalRef(env, s);
    (*env)->DeleteLocalRef(env, k);
}

int platform_text_poll(char *buf, size_t n) {
    int r = 0;
    pthread_mutex_lock(&text_lock);
    if (text_state == 2) { snprintf(buf, n, "%s", text_answer); r = 1; text_state = 0; }
    else if (text_state == 3) { r = -1; text_state = 0; }
    pthread_mutex_unlock(&text_lock);
    return r;
}

/* ------------------------------------------------------------------ JNI */
static char so_path[1024], exe_path[1024], bundle_path[1024], docs_path[1024];

static void *game_thread(void *p) {
    (void)p;
    egl_init();
    game_start(so_path, exe_path, bundle_path, docs_path);
    return NULL;
}

#define JNIFN(name) Java_com_hcode91_pocketpear_NativeGameActivity_##name

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *r) { (void)r; jvm = vm; return JNI_VERSION_1_6; }

extern FILE *rt_log_file;

JNIEXPORT void JNICALL JNIFN(nativeStart)(JNIEnv *env, jobject self, jstring so, jstring exe, jstring bundle, jstring docs,
                                          jstring log) {
    activity = (*env)->NewGlobalRef(env, self);
    const char *l = (*env)->GetStringUTFChars(env, log, NULL);
    rt_log_file = fopen(l, "w");
    (*env)->ReleaseStringUTFChars(env, log, l);
    if (rt_log_file) fputs("[pocketpear] log: native player\n", rt_log_file);
    const char *g = (*env)->GetStringUTFChars(env, so, NULL);
    snprintf(so_path, sizeof so_path, "%s", g);
    (*env)->ReleaseStringUTFChars(env, so, g);
    const char *e = (*env)->GetStringUTFChars(env, exe, NULL), *b = (*env)->GetStringUTFChars(env, bundle, NULL),
               *d = (*env)->GetStringUTFChars(env, docs, NULL);
    snprintf(exe_path, sizeof exe_path, "%s", e); snprintf(bundle_path, sizeof bundle_path, "%s", b);
    snprintf(docs_path, sizeof docs_path, "%s", d);
    (*env)->ReleaseStringUTFChars(env, exe, e); (*env)->ReleaseStringUTFChars(env, bundle, b);
    (*env)->ReleaseStringUTFChars(env, docs, d);
    mkdir(docs_path, 0755);
    pthread_mutex_lock(&lock);
    while (!pending_window) pthread_cond_wait(&cond, &lock);   /* the surface first */
    window = pending_window; surface_changed = 0;
    pthread_mutex_unlock(&lock);
    pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 16 << 20);
    pthread_create(&t, &at, game_thread, NULL);
}

JNIEXPORT void JNICALL JNIFN(nativeSurface)(JNIEnv *env, jobject self, jobject surface) {
    (void)self;
    pthread_mutex_lock(&lock);
    pending_window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    surface_changed = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}

JNIEXPORT void JNICALL JNIFN(nativePause)(JNIEnv *env, jobject self, jboolean p) {
    (void)env; (void)self;
    pthread_mutex_lock(&lock); paused = p; pthread_cond_broadcast(&cond); pthread_mutex_unlock(&lock);
    al_pause(p);
}

JNIEXPORT void JNICALL JNIFN(nativeTouch)(JNIEnv *env, jobject self, jint id, jint action, jfloat x, jfloat y) {
    (void)env; (void)self;
    float lx, ly; gl_to_logical(x, y, &lx, &ly);
    ui_touch(id + 1, action, lx, ly);
}

JNIEXPORT void JNICALL JNIFN(nativeTilt)(JNIEnv *env, jobject self, jfloat x, jfloat y, jfloat z) {
    (void)env; (void)self;
    accel_x = x; accel_y = y; accel_z = z;
}

JNIEXPORT void JNICALL JNIFN(nativeTextResult)(JNIEnv *env, jobject self, jboolean ok, jstring text) {
    (void)self;
    pthread_mutex_lock(&text_lock);
    if (ok && text) {
        const char *t = (*env)->GetStringUTFChars(env, text, NULL);
        snprintf(text_answer, sizeof text_answer, "%s", t);
        (*env)->ReleaseStringUTFChars(env, text, t);
        text_state = 2;
    } else text_state = 3;
    pthread_mutex_unlock(&text_lock);
}

void platform_init(int w, int h) { (void)w; (void)h; }
