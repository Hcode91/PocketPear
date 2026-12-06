/* The GL calls that need more than a pointer translation: the window framebuffer, the viewport
 * (the game draws for a 480x320 screen), queries, and PVRTC textures. */
#include "rt.h"
#include <GLES/gl.h>
#include <GLES/glext.h>

void gl_load_generated(void);
void gl_call_tex_image(uint32_t t, uint32_t l, uint32_t f, uint32_t w, uint32_t h, uint32_t b, uint32_t ff, uint32_t ty, const void *px);
void pvrtc_decode(const uint8_t *src, int w, int h, int bpp, uint8_t *rgba);

static void (*p_glViewport)(GLint, GLint, GLsizei, GLsizei);
static void (*p_glScissor)(GLint, GLint, GLsizei, GLsizei);
static void (*p_glGetIntegerv)(GLenum, GLint *);
static const GLubyte *(*p_glGetString)(GLenum);
static void (*p_glGetPointerv)(GLenum, void **);
static void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (*p_glCompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
static void (*p_glBindFramebufferOES)(GLenum, GLuint);
static void (*p_glClear)(GLbitfield);
static void (*p_glDisable)(GLenum);
static void (*p_glEnable)(GLenum);
static GLboolean (*p_glIsEnabled)(GLenum);

/* the game's logical surface and the real one */
static int log_w = 320, log_h = 480, surf_w = 320, surf_h = 480;
static float sc = 1; static int off_x, off_y;
static int vp[4];

void gl_set_surface(int w, int h) {
    surf_w = w; surf_h = h;
    float sx = (float)w / log_w, sy = (float)h / log_h;
    sc = sx < sy ? sx : sy;
    off_x = (int)((w - log_w * sc) / 2); off_y = (int)((h - log_h * sc) / 2);
}
void gl_set_logical(int w, int h) { log_w = w; log_h = h; gl_set_surface(surf_w, surf_h); }
void gl_logical(int *w, int *h) { *w = log_w; *h = log_h; }
void gl_to_logical(float x, float y, float *lx, float *ly) {   /* window pixels (top-left origin) -> points */
    *lx = (x - off_x) / sc; *ly = (y - off_y) / sc;
}

void gl_init(void) {
#define L(n) p_##n = platform_gl_proc(#n)
    L(glViewport); L(glScissor); L(glGetIntegerv); L(glGetString); L(glGetPointerv); L(glReadPixels);
    L(glCompressedTexImage2D); L(glBindFramebufferOES); L(glClear); L(glDisable); L(glEnable); L(glIsEnabled);
    gl_load_generated();
}

void IMP__glViewport(CPU *c) {
    vp[0] = (int)ARG(c, 0); vp[1] = (int)ARG(c, 1); vp[2] = (int)ARG(c, 2); vp[3] = (int)ARG(c, 3);
    p_glViewport(off_x + (int)(vp[0] * sc), off_y + (int)(vp[1] * sc), (int)(vp[2] * sc + 0.5f), (int)(vp[3] * sc + 0.5f));
}

/* clears fill the whole window, so the bars stay black; the game's clear covers only its area */
void IMP__glClear(CPU *c) {
    int had = p_glIsEnabled(GL_SCISSOR_TEST);
    p_glEnable(GL_SCISSOR_TEST);
    p_glScissor(off_x, off_y, (int)(log_w * sc + 0.5f), (int)(log_h * sc + 0.5f));
    p_glClear(ARG(c, 0));
    if (!had) p_glDisable(GL_SCISSOR_TEST);
}

/* framebuffers: the game makes one with the window's renderbuffer; binding any framebuffer binds the window */
static uint32_t next_name = 1;
static void gen_names(CPU *c) { uint32_t n = ARG(c, 0), p = ARG(c, 1); for (uint32_t i = 0; i < n; i++) ST32(p + 4 * i, next_name++); }
void IMP__glGenFramebuffersOES(CPU *c) { gen_names(c); }
void IMP__glGenRenderbuffersOES(CPU *c) { gen_names(c); }
void IMP__glDeleteFramebuffersOES(CPU *c) { (void)c; }
void IMP__glDeleteRenderbuffersOES(CPU *c) { (void)c; }
void IMP__glBindFramebufferOES(CPU *c) { (void)c; if (p_glBindFramebufferOES) p_glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0); }
void IMP__glBindRenderbufferOES(CPU *c) { (void)c; }
void IMP__glRenderbufferStorageOES(CPU *c) { rt_log("[gl] renderbuffer storage %ux%u", ARG(c, 2), ARG(c, 3)); }
void IMP__glFramebufferRenderbufferOES(CPU *c) { (void)c; }
void gl_window_renderbuffer(void) { rt_log("[gl] window renderbuffer %dx%d", log_w, log_h); }

void IMP__glGetIntegerv(CPU *c) {
    uint32_t pname = ARG(c, 0), out = ARG(c, 1);
    if (pname == GL_VIEWPORT) { for (int i = 0; i < 4; i++) ST32(out + 4 * i, (uint32_t)vp[i]); return; }
    if (pname == GL_RENDERBUFFER_WIDTH_OES) { ST32(out, (uint32_t)log_w); return; }
    if (pname == GL_RENDERBUFFER_HEIGHT_OES) { ST32(out, (uint32_t)log_h); return; }
    GLint tmp[16] = {0};
    p_glGetIntegerv(pname, tmp);
    int n = pname == GL_SCISSOR_BOX ? 4 : pname == GL_MAX_VIEWPORT_DIMS ? 2 : 1;
    for (int i = 0; i < n; i++) ST32(out + 4 * i, (uint32_t)tmp[i]);
}

static uint32_t gl_strings[8];
void IMP__glGetString(CPU *c) {
    uint32_t name = ARG(c, 0), k = name & 7;
    if (!gl_strings[k]) {
        const char *s = (const char *)p_glGetString(name);
        if (name == GL_EXTENSIONS) s = "GL_OES_framebuffer_object GL_IMG_texture_compression_pvrtc GL_OES_blend_subtract "
                                    "GL_OES_matrix_palette GL_IMG_read_format GL_IMG_texture_format_BGRA8888";
        if (name == GL_RENDERER) s = "PowerVR MBX";
        gl_strings[k] = gstrdup(s ? s : "");
    }
    RET(c, gl_strings[k]);
}

void IMP__glGetPointerv(CPU *c) {
    void *p = NULL;
    p_glGetPointerv(ARG(c, 0), &p);
    ST32(ARG(c, 1), p ? GADDR(p) : 0);
}

void IMP__glReadPixels(CPU *c) {
    p_glReadPixels(off_x + (int)(ARG(c, 0) * sc), off_y + (int)(ARG(c, 1) * sc), (int)ARG(c, 2), (int)ARG(c, 3),
                   ARG(c, 4), ARG(c, 5), PTR(LD32(c->r[13] + 8)));
}

void IMP__glCompressedTexImage2D(CPU *c) {
    uint32_t target = ARG(c, 0), level = ARG(c, 1), fmt = ARG(c, 2), w = ARG(c, 3), h = ARG(c, 4);
    uint32_t data = ARG(c, 7);
    int bpp = 0;
    if (fmt == 0x8C00 || fmt == 0x8C02) bpp = 4;      /* RGB / RGBA PVRTC 4bpp */
    if (fmt == 0x8C01 || fmt == 0x8C03) bpp = 2;
    if (!bpp) { p_glCompressedTexImage2D(target, (GLint)level, fmt, (GLsizei)w, (GLsizei)h, 0, (GLsizei)ARG(c, 6), PTR(data)); return; }
    uint8_t *rgba = malloc((size_t)w * h * 4);
    pvrtc_decode(PTR(data), (int)w, (int)h, bpp, rgba);
    gl_call_tex_image(target, level, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    free(rgba);
}

/* BGRA uploads (IMG_texture_format_BGRA8888) are swizzled to RGBA */
void gl_tex_image(CPU *c) {
    uint32_t a[9]; for (int i = 0; i < 9; i++) a[i] = ARG(c, i);
    if (a[6] == 0x80E1 && a[8]) {     /* GL_BGRA */
        size_t n = (size_t)a[3] * a[4];
        uint8_t *t = malloc(n * 4), *s = PTR(a[8]);
        for (size_t i = 0; i < n; i++) { t[4 * i] = s[4 * i + 2]; t[4 * i + 1] = s[4 * i + 1]; t[4 * i + 2] = s[4 * i]; t[4 * i + 3] = s[4 * i + 3]; }
        gl_call_tex_image(a[0], a[1], GL_RGBA, a[3], a[4], a[5], GL_RGBA, a[7], t);
        free(t);
        return;
    }
    gl_call_tex_image(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], PTR(a[8]));
}

void gl_before_draw(void) { }

int frames_presented;
int gl_present(void) { frames_presented++; return platform_frame(); }
