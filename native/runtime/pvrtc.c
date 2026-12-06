/* PVRTC 1 (2 and 4 bits per pixel) to RGBA8, for GPUs without the format. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int r, g, b, a; } C5;     /* 5-bit colour, 4-bit alpha */

static C5 colour_a(uint32_t d) {
    C5 c;
    if (d & 0x8000) {
        c.r = (d >> 10) & 0x1f; c.g = (d >> 5) & 0x1f; c.b = (d & 0x1e) | ((d & 0x1e) >> 4); c.a = 0xf;
    } else {
        c.a = (d >> 11) & 0xe;
        c.r = ((d >> 7) & 0x1e) | ((d >> 11) & 1);
        c.g = ((d >> 3) & 0x1e) | ((d >> 7) & 1);
        c.b = ((d << 1) & 0x1c) | ((d >> 2) & 3);
    }
    return c;
}
static C5 colour_b(uint32_t d) {
    C5 c;
    if (d & 0x80000000u) {
        c.r = (d >> 26) & 0x1f; c.g = (d >> 21) & 0x1f; c.b = (d >> 16) & 0x1f; c.a = 0xf;
    } else {
        c.a = (d >> 27) & 0xe;
        c.r = ((d >> 23) & 0x1e) | ((d >> 27) & 1);
        c.g = ((d >> 19) & 0x1e) | ((d >> 23) & 1);
        c.b = ((d >> 15) & 0x1e) | ((d >> 19) & 1);
    }
    return c;
}

static uint32_t twiddle(uint32_t w, uint32_t h, uint32_t x, uint32_t y) {
    uint32_t mn = w < h ? w : h, t = 0, src = 1, dst = 1, shift = 0;
    while (src < mn) {
        if (y & src) t |= dst;
        if (x & src) t |= dst << 1;
        src <<= 1; dst <<= 2; shift++;
    }
    uint32_t mx = w > h ? x : y;
    return t | ((mx >> shift) << (2 * shift));
}

/* Decodes a w x h texture (w, h = the real size) into rgba (w*h*4 bytes). */
void pvrtc_decode(const uint8_t *src, int w, int h, int bpp, uint8_t *rgba) {
    int bw = bpp == 2 ? 8 : 4, bh = 4;
    int pw = w, ph = h;
    if (pw < bw * 2) pw = bw * 2;
    if (ph < bh * 2) ph = bh * 2;
    int xb = pw / bw, yb = ph / bh;
    const uint32_t *words = (const uint32_t *)src;
    /* per pixel: modulation value 0..8, mode, punch-through */
    int8_t *mod = malloc((size_t)pw * ph);
    uint8_t *mmode = malloc((size_t)pw * ph);
    uint8_t *punch = calloc((size_t)pw * ph, 1);
    static const int rep[4] = {0, 3, 5, 8};
    for (int by = 0; by < yb; by++)
        for (int bx = 0; bx < xb; bx++) {
            uint32_t idx = twiddle((uint32_t)xb, (uint32_t)yb, (uint32_t)bx, (uint32_t)by);
            uint32_t m = words[2 * idx], cd = words[2 * idx + 1];
            int ox = bx * bw, oy = by * bh;
            if (bpp == 4) {
                int pt = cd & 1;
                for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
                    int v = (int)(m & 3); m >>= 2;
                    int p = (oy + y) * pw + ox + x;
                    mmode[p] = 0;
                    if (pt) { mod[p] = (int8_t)(v == 0 ? 0 : v == 3 ? 8 : 4); punch[p] = v == 2; }
                    else mod[p] = (int8_t)rep[v];
                }
            } else if (!(cd & 1)) {
                for (int y = 0; y < 4; y++) for (int x = 0; x < 8; x++) {
                    int p = (oy + y) * pw + ox + x;
                    mmode[p] = 0; mod[p] = (m & 1) ? 8 : 0; m >>= 1;
                }
            } else {
                int mode = 1;
                if (m & 1) {
                    mode = (m & (1u << 20)) ? 3 : 2;
                    if (m & (1u << 21)) m |= 1u << 20; else m &= ~(1u << 20);
                }
                if (m & 2) m |= 1; else m &= ~1u;
                for (int y = 0; y < 4; y++) for (int x = 0; x < 8; x++) {
                    int p = (oy + y) * pw + ox + x;
                    mmode[p] = (uint8_t)mode;
                    if (((x ^ y) & 1) == 0) { mod[p] = (int8_t)rep[m & 3]; m >>= 2; }
                    else mod[p] = -1;
                }
            }
        }
    /* fill the interpolated modulation pixels */
    for (int y = 0; y < ph; y++) for (int x = 0; x < pw; x++) {
        int p = y * pw + x;
        if (mod[p] >= 0) continue;
        int l = mod[y * pw + (x + pw - 1) % pw], r = mod[y * pw + (x + 1) % pw];
        int u = mod[((y + ph - 1) % ph) * pw + x], d = mod[((y + 1) % ph) * pw + x];
        int v;
        if (mmode[p] == 2) v = (l + r + 1) / 2;
        else if (mmode[p] == 3) v = (u + d + 1) / 2;
        else v = (l + r + u + d + 2) / 4;
        mod[p] = (int8_t)(v | 0x40);   /* marked as interpolated; value in the low bits */
    }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        /* the four blocks whose centres surround this pixel */
        int qx = x - bw / 2, qy = y - bh / 2;
        int x0 = (qx < 0 ? qx - bw + 1 : qx) / bw, y0 = (qy < 0 ? qy - bh + 1 : qy) / bh;
        int fx = qx - x0 * bw, fy = qy - y0 * bh;
        int xs[2] = {(x0 + xb) % xb, (x0 + 1 + xb) % xb}, ys[2] = {(y0 + yb) % yb, (y0 + 1 + yb) % yb};
        C5 A[4], B[4];
        for (int k = 0; k < 4; k++) {
            uint32_t idx = twiddle((uint32_t)xb, (uint32_t)yb, (uint32_t)xs[k & 1], (uint32_t)ys[k >> 1]);
            uint32_t cd = words[2 * idx + 1];
            A[k] = colour_a(cd); B[k] = colour_b(cd);
        }
        int w00 = (bw - fx) * (bh - fy), w10 = fx * (bh - fy), w01 = (bw - fx) * fy, w11 = fx * fy;
        int sc = bw * bh;    /* 16 or 32 */
#define LERP(arr, ch) (arr[0].ch * w00 + arr[1].ch * w10 + arr[2].ch * w01 + arr[3].ch * w11)
        int ar = LERP(A, r), ag = LERP(A, g), ab = LERP(A, b), aa = LERP(A, a);
        int br = LERP(B, r), bg = LERP(B, g), bb = LERP(B, b), ba = LERP(B, a);
        /* to 8 bits: a 5-bit value v*sc -> v*255/31; alpha 4-bit -> v*17 */
        int s5 = sc == 16 ? 1 : 2;
#define TO8_5(v) (((v) >> s5) + ((v) >> (5 + s5)))
#define TO8_4(v) (sc == 16 ? ((v) + ((v) >> 4)) : (((v) >> 1) + ((v) >> 5)))
        int cA[4] = {TO8_5(ar), TO8_5(ag), TO8_5(ab), TO8_4(aa)};
        int cB[4] = {TO8_5(br), TO8_5(bg), TO8_5(bb), TO8_4(ba)};
        int p = y * pw + x;
        int mv = mod[p] & 0xf;
        uint8_t *o = rgba + 4 * ((size_t)y * w + x);
        for (int k = 0; k < 4; k++) {
            int v = (cA[k] * (8 - mv) + cB[k] * mv) / 8;
            o[k] = (uint8_t)(v > 255 ? 255 : v < 0 ? 0 : v);
        }
        if (punch[p]) o[3] = 0;
    }
    free(mod); free(mmode); free(punch);
}
