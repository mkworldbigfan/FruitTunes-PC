#include "app_state.h"
#include <ctype.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#endif

static inline int clamp_i(int v, int lo, int hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline float clamp_f(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

void copy_str_safe(char* dst, size_t dstSz, const char* src) {
    if (!dst || dstSz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = 0;
    while (n + 1 < dstSz && src[n] != '\0') {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
}

const char* find_last_slash(const char* path) {
    if (!path) return NULL;
    const char* s1 = strrchr(path, '/');
    const char* s2 = strrchr(path, '\\');
    return (s1 > s2) ? s1 : s2;
}

void url_encode_stuff(const char* src, char* dst, size_t dstSz) {
    static const char hex[] = "0123456789ABCDEF";
    if (!dst || dstSz == 0) return;
    size_t d = 0;
    for (size_t i = 0; src && src[i] != '\0' && d + 4 < dstSz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[d++] = (char)c;
        } else {
            dst[d++] = '%';
            dst[d++] = hex[c >> 4];
            dst[d++] = hex[c & 15];
        }
    }
    dst[d] = '\0';
}

uint32_t fr_pack_premul(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a == 255) return (0xFFu << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (a == 0) return 0;
    uint32_t pr = ((uint32_t)r * a + 127) / 255;
    uint32_t pg = ((uint32_t)g * a + 127) / 255;
    uint32_t pb = ((uint32_t)b * a + 127) / 255;
    return ((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb;
}

static inline uint32_t blend_premul(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0) return dst;
    if (sa == 255 || dst == 0) return src;
    uint32_t inv = 255 - sa;
    uint32_t sr = (src >> 16) & 0xFFu;
    uint32_t sg = (src >> 8) & 0xFFu;
    uint32_t sb = src & 0xFFu;
    uint32_t da = dst >> 24;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t oa  = sa + ((da * inv + 127u) / 255u);
    uint32_t orr = sr + ((dr * inv + 127u) / 255u);
    uint32_t og  = sg + ((dg * inv + 127u) / 255u);
    uint32_t ob  = sb + ((db * inv + 127u) / 255u);
    if (oa > 255u) oa = 255u;
    if (orr > 255u) orr = 255u;
    if (og > 255u) og = 255u;
    if (ob > 255u) ob = 255u;
    return (oa << 24) | (orr << 16) | (og << 8) | ob;
}

static inline uint32_t scale_premul_alpha(uint32_t px, uint32_t aMul) {
    if (aMul >= 255u) return px;
    if (aMul == 0u || px == 0u) return 0u;
    uint32_t a = (((px >> 24) & 0xFFu) * aMul + 127u) / 255u;
    uint32_t r = (((px >> 16) & 0xFFu) * aMul + 127u) / 255u;
    uint32_t g = (((px >> 8) & 0xFFu) * aMul + 127u) / 255u;
    uint32_t b = ((px & 0xFFu) * aMul + 127u) / 255u;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static inline uint32_t tint_premul(uint32_t px, FrColor tint, uint32_t mix256, uint32_t aMul) {
    uint32_t a = px >> 24;
    if (a == 0) return 0;
    if (mix256 > 0) {
        uint32_t r = (px >> 16) & 0xFFu;
        uint32_t g = (px >> 8) & 0xFFu;
        uint32_t b = px & 0xFFu;
        uint32_t tr = (tint.r * a) >> 8;
        uint32_t tg = (tint.g * a) >> 8;
        uint32_t tb = (tint.b * a) >> 8;
        uint32_t inv = 256u - mix256;
        r = (r * inv + tr * mix256) >> 8;
        g = (g * inv + tg * mix256) >> 8;
        b = (b * inv + tb * mix256) >> 8;
        uint32_t res = (a << 24) | (r << 16) | (g << 8) | b;
        return (aMul < 255u) ? scale_premul_alpha(res, aMul) : res;
    }
    return (aMul < 255u) ? scale_premul_alpha(px, aMul) : px;
}

void fr_canvas_init(FrCanvas* c, int w, int h) {
    if (!c || w <= 0 || h <= 0) return;
    if (c->pixels && c->w == w && c->h == h) {
        fr_canvas_reset_clip(c);
        return;
    }
    uint32_t* np = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!np) return;
    free(c->pixels);
    c->pixels = np;
    c->w = w;
    c->h = h;
    fr_canvas_reset_clip(c);
}

void fr_canvas_free(FrCanvas* c) {
    if (!c) return;
    free(c->pixels);
    c->pixels = NULL;
    c->w = 0;
    c->h = 0;
}

void fr_canvas_clear(FrCanvas* c, uint32_t premulColor) {
    if (!c || !c->pixels) return;
    size_t n = (size_t)c->w * (size_t)c->h;
    if (premulColor == 0) memset(c->pixels, 0, n * sizeof(uint32_t));
    else for (size_t i = 0; i < n; i++) c->pixels[i] = premulColor;
}

void fr_canvas_set_clip(FrCanvas* c, int x0, int y0, int x1, int y1) {
    c->clipX0 = (x0 < 0) ? 0 : x0;
    c->clipY0 = (y0 < 0) ? 0 : y0;
    c->clipX1 = (x1 > c->w) ? c->w : x1;
    c->clipY1 = (y1 > c->h) ? c->h : y1;
}

void fr_canvas_reset_clip(FrCanvas* c) {
    c->clipX0 = 0;
    c->clipY0 = 0;
    c->clipX1 = c->w;
    c->clipY1 = c->h;
}

void stretch_canvas_to_buf(uint32_t* dst, int dstW, int dstH, const FrCanvas* src) {
    if (!dst || !src || !src->pixels || dstW <= 0 || dstH <= 0 || src->w <= 0 || src->h <= 0) return;
    if (dstW == src->w && dstH == src->h) {
        memcpy(dst, src->pixels, (size_t)dstW * (size_t)dstH * sizeof(uint32_t));
        return;
    }
    int sw = src->w;
    int sh = src->h;
    int32_t stepX = ((sw - 1) << 16) / (dstW > 1 ? (dstW - 1) : 1);
    int32_t stepY = ((sh - 1) << 16) / (dstH > 1 ? (dstH - 1) : 1);
    for (int dy = 0; dy < dstH; dy++) {
        int32_t fy = dy * stepY;
        int sy0 = fy >> 16;
        int sy1 = (sy0 + 1 < sh) ? (sy0 + 1) : (sh - 1);
        uint32_t wy = (uint32_t)((fy >> 8) & 0xFF);
        uint32_t iwy = 256 - wy;
        const uint32_t* row0 = src->pixels + sy0 * sw;
        const uint32_t* row1 = src->pixels + sy1 * sw;
        uint32_t* outRow = dst + dy * dstW;
        int32_t fx = 0;
        for (int dx = 0; dx < dstW; dx++, fx += stepX) {
            int sx0 = fx >> 16;
            int sx1 = (sx0 + 1 < sw) ? (sx0 + 1) : (sw - 1);
            uint32_t wx = (uint32_t)((fx >> 8) & 0xFF);
            uint32_t iwx = 256 - wx;
            uint32_t p00 = row0[sx0], p10 = row0[sx1];
            uint32_t p01 = row1[sx0], p11 = row1[sx1];
            if ((p00 | p10 | p01 | p11) == 0) {
                outRow[dx] = 0;
                continue;
            }
            uint32_t w00 = (iwx * iwy) >> 8;
            uint32_t w10 = (wx  * iwy) >> 8;
            uint32_t w01 = (iwx * wy)  >> 8;
            uint32_t w11 = (wx  * wy)  >> 8;
            uint32_t a = (((p00 >> 24) & 0xFF) * w00 + ((p10 >> 24) & 0xFF) * w10 + ((p01 >> 24) & 0xFF) * w01 + ((p11 >> 24) & 0xFF) * w11) >> 8;
            uint32_t r = (((p00 >> 16) & 0xFF) * w00 + ((p10 >> 16) & 0xFF) * w10 + ((p01 >> 16) & 0xFF) * w01 + ((p11 >> 16) & 0xFF) * w11) >> 8;
            uint32_t g = (((p00 >>  8) & 0xFF) * w00 + ((p10 >>  8) & 0xFF) * w10 + ((p01 >>  8) & 0xFF) * w01 + ((p11 >>  8) & 0xFF) * w11) >> 8;
            uint32_t b = (( p00        & 0xFF) * w00 + ( p10        & 0xFF) * w10 + ( p01        & 0xFF) * w01 + ( p11        & 0xFF) * w11) >> 8;
            if (a > 255) a = 255;
            if (r > a) r = a;
            if (g > a) g = a;
            if (b > a) b = a;
            outRow[dx] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
}

void fr_image_free(FrImage* img) {
    if (!img) return;
    free(img->pixels);
    img->pixels = NULL;
    img->w = 0;
    img->h = 0;
}

void fr_image_clone(FrImage* dst, const FrImage* src) {
    if (!dst) return;
    if (!src || !src->pixels || src->w <= 0 || src->h <= 0) {
        fr_image_free(dst);
        return;
    }
    size_t bytes = (size_t)src->w * (size_t)src->h * sizeof(uint32_t);
    uint32_t* np = (uint32_t*)malloc(bytes);
    if (!np) return;
    memcpy(np, src->pixels, bytes);
    fr_image_free(dst);
    dst->w = src->w;
    dst->h = src->h;
    dst->pixels = np;
}

int rounded_row_inset(int ly, int h, int r) {
    if (r <= 0) return 0;
    int dy = 0;
    if (ly < r) dy = r - ly;
    else if (ly >= h - r) dy = ly - (h - r - 1);
    else return 0;
    int disc = r * r - dy * dy;
    if (disc <= 0) return r;
    int inset = r - (int)sqrtf((float)disc);
    return (inset > 0) ? inset : 0;
}

void draw_rect(FrCanvas* c, int x, int y, int w, int h, FrColor col) {
    if (!c || !c->pixels || col.a == 0 || w <= 0 || h <= 0) return;
    int x0 = (x > c->clipX0) ? x : c->clipX0;
    int y0 = (y > c->clipY0) ? y : c->clipY0;
    int x1 = (x + w < c->clipX1) ? (x + w) : c->clipX1;
    int y1 = (y + h < c->clipY1) ? (y + h) : c->clipY1;
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t src = fr_pack_premul(col.r, col.g, col.b, col.a);
    for (int py = y0; py < y1; py++) {
        uint32_t* row = c->pixels + py * c->w;
        if (col.a == 255) {
            for (int px = x0; px < x1; px++) row[px] = src;
        } else {
            for (int px = x0; px < x1; px++) row[px] = blend_premul(row[px], src);
        }
    }
}

static inline int clamp_radius(int radius, int w, int h) {
    int r = (radius < w / 2) ? radius : (w / 2);
    return (r > h / 2) ? (h / 2) : r;
}

void draw_round_box(FrCanvas* c, int x, int y, int w, int h, int radius, FrColor col) {
    if (!c || !c->pixels || col.a == 0 || w <= 0 || h <= 0) return;
    int r = clamp_radius(radius, w, h);
    int y0 = (y > c->clipY0) ? y : c->clipY0;
    int y1 = (y + h < c->clipY1) ? (y + h) : c->clipY1;
    if (y0 >= y1) return;
    uint32_t src = fr_pack_premul(col.r, col.g, col.b, col.a);
    for (int py = y0; py < y1; py++) {
        int inset = rounded_row_inset(py - y, h, r);
        int rx0 = (x + inset > c->clipX0) ? (x + inset) : c->clipX0;
        int rx1 = (x + w - inset < c->clipX1) ? (x + w - inset) : c->clipX1;
        uint32_t* row = c->pixels + py * c->w;
        for (int px = rx0; px < rx1; px++) row[px] = blend_premul(row[px], src);
    }
}

void draw_round_pic(FrCanvas* c, const FrImage* img, int x, int y, int w, int h, int radius, float alpha) {
    if (!c || !c->pixels || !img || !img->pixels || w <= 0 || h <= 0 || alpha <= 0.001f) return;
    int r = clamp_radius(radius, w, h);
    int y0 = (y > c->clipY0) ? y : c->clipY0;
    int y1 = (y + h < c->clipY1) ? (y + h) : c->clipY1;
    if (y0 >= y1) return;

    uint32_t aMul = (uint32_t)clamp_f(alpha * 255.0f, 0.0f, 255.0f);
    int32_t stepX = (img->w << 16) / w;
    int32_t stepY = (img->h << 16) / h;

    for (int py = y0; py < y1; py++) {
        int ly = py - y;
        int inset = rounded_row_inset(ly, h, r);
        int rx0 = (x + inset > c->clipX0) ? (x + inset) : c->clipX0;
        int rx1 = (x + w - inset < c->clipX1) ? (x + w - inset) : c->clipX1;
        if (rx0 >= rx1) continue;

        int sy = clamp_i((ly * stepY) >> 16, 0, img->h - 1);
        const uint32_t* srcRow = img->pixels + sy * img->w;
        uint32_t* dstRow = c->pixels + py * c->w;
        int32_t fx = (rx0 - x) * stepX;

        for (int px = rx0; px < rx1; px++, fx += stepX) {
            int sx = fx >> 16;
            if (sx >= img->w) sx = img->w - 1;
            uint32_t sp = (aMul < 255u) ? scale_premul_alpha(srcRow[sx], aMul) : srcRow[sx];
            dstRow[px] = blend_premul(dstRow[px], sp);
        }
    }
}

void draw_blurry_pan_pic_alpha(FrCanvas* c, const FrImage* img, int x, int y, int w, int h, int radius, float panX, float panY, float zoom, float alpha) {
    if (!c || !c->pixels || !img || !img->pixels || w <= 0 || h <= 0) return;
    if (alpha <= 0.001f) return;
    if (alpha > 1.0f) alpha = 1.0f;
    if (zoom < 1.0f) zoom = 1.0f;
    uint32_t aMul = (uint32_t)(alpha * 255.0f + 0.5f);
    int r = clamp_radius(radius, w, h);
    int y0 = (y > c->clipY0) ? y : c->clipY0;
    int y1 = (y + h < c->clipY1) ? (y + h) : c->clipY1;
    if (y0 >= y1) return;

    float vw = (float)w * zoom;
    float vh = (float)h * zoom;
    float ox = ((float)w - vw) * 0.5f + panX;
    float oy = ((float)h - vh) * 0.5f + panY;
    int32_t stepX = (int32_t)(((float)img->w * 65536.0f) / vw);
    int32_t stepY = (int32_t)(((float)img->h * 65536.0f) / vh);

    for (int py = y0; py < y1; py++) {
        int ly = py - y;
        int inset = rounded_row_inset(ly, h, r);
        int rx0 = (x + inset > c->clipX0) ? (x + inset) : c->clipX0;
        int rx1 = (x + w - inset < c->clipX1) ? (x + w - inset) : c->clipX1;
        if (rx0 >= rx1) continue;

        int sy = clamp_i((int)(((float)ly - oy) * (float)stepY) >> 16, 0, img->h - 1);
        const uint32_t* srcRow = img->pixels + sy * img->w;
        uint32_t* dstRow = c->pixels + py * c->w;
        int32_t fx = (int32_t)(((float)(rx0 - x) - ox) * (float)stepX);

        for (int px = rx0; px < rx1; px++, fx += stepX) {
            int sx = clamp_i(fx >> 16, 0, img->w - 1);
            if (aMul >= 255u) dstRow[px] = srcRow[sx];
            else dstRow[px] = blend_premul(dstRow[px], scale_premul_alpha(srcRow[sx], aMul));
        }
    }
}

void draw_blurry_pan_pic(FrCanvas* c, const FrImage* img, int x, int y, int w, int h, int radius, float panX, float panY, float zoom) {
    draw_blurry_pan_pic_alpha(c, img, x, y, w, h, radius, panX, panY, zoom, 1.0f);
}

void draw_scrollin_bg(FrCanvas* c, const FrImage* tile, int x, int y, int w, int h, int radius, float offX, float offY) {
    if (!c || !c->pixels || !tile || !tile->pixels || w <= 0 || h <= 0) return;
    int r = clamp_radius(radius, w, h);
    int y0 = (y > c->clipY0) ? y : c->clipY0;
    int y1 = (y + h < c->clipY1) ? (y + h) : c->clipY1;
    int ox = (int)offX;
    int oy = (int)offY;
    for (int py = y0; py < y1; py++) {
        int ly = py - y;
        int inset = rounded_row_inset(ly, h, r);
        int rx0 = (x + inset > c->clipX0) ? (x + inset) : c->clipX0;
        int rx1 = (x + w - inset < c->clipX1) ? (x + w - inset) : c->clipX1;
        if (rx0 >= rx1) continue;
        int ty = ((ly - oy) % tile->h + tile->h) % tile->h;
        const uint32_t* srcRow = tile->pixels + ty * tile->w;
        uint32_t* dstRow = c->pixels + py * c->w;
        int tx = ((rx0 - x - ox) % tile->w + tile->w) % tile->w;
        for (int px = rx0; px < rx1; px++) {
            dstRow[px] = srcRow[tx];
            if (++tx >= tile->w) tx = 0;
        }
    }
}

void slap_pic(FrCanvas* c, const FrImage* img, float dx, float dy, float scaleX, float scaleY, bool flipX, float alpha, const FrColor* tint, float tintMix) {
    if (!c || !c->pixels || !img || !img->pixels || scaleX <= 0.001f || scaleY <= 0.001f || alpha <= 0.001f) return;
    float dw = (float)img->w * scaleX;
    float dh = (float)img->h * scaleY;
    int ix0 = (int)floorf(dx);
    int iy0 = (int)floorf(dy);
    int x0 = (ix0 > c->clipX0) ? ix0 : c->clipX0;
    int y0 = (iy0 > c->clipY0) ? iy0 : c->clipY0;
    int x1 = ((int)ceilf(dx + dw) < c->clipX1) ? (int)ceilf(dx + dw) : c->clipX1;
    int y1 = ((int)ceilf(dy + dh) < c->clipY1) ? (int)ceilf(dy + dh) : c->clipY1;
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t aMul = (uint32_t)clamp_f(alpha * 255.0f, 0.0f, 255.0f);
    uint32_t mix256 = (tint && tintMix > 0.001f) ? (uint32_t)clamp_f(tintMix * 256.0f, 0.0f, 256.0f) : 0;

    if (fabsf(scaleX - 1.0f) < 0.002f && fabsf(scaleY - 1.0f) < 0.002f && !flipX && mix256 == 0 && aMul >= 255) {
        for (int py = y0; py < y1; py++) {
            int sy = py - iy0;
            if (sy < 0 || sy >= img->h) continue;
            const uint32_t* srcRow = img->pixels + sy * img->w;
            uint32_t* dstRow = c->pixels + py * c->w;
            int sx = x0 - ix0;
            for (int px = x0; px < x1; px++, sx++) {
                if (sx >= 0 && sx < img->w && srcRow[sx]) {
                    dstRow[px] = blend_premul(dstRow[px], srcRow[sx]);
                }
            }
        }
        return;
    }

    int32_t stepX = (int32_t)(65536.0f / scaleX);
    int32_t stepY = (int32_t)(65536.0f / scaleY);
    int32_t startFx = (int32_t)(((float)x0 + 0.5f - dx) * (float)stepX);
    int32_t fy = (int32_t)(((float)y0 + 0.5f - dy) * (float)stepY);

    for (int py = y0; py < y1; py++, fy += stepY) {
        int sy = fy >> 16;
        if (sy < 0 || sy >= img->h) continue;
        const uint32_t* srcRow = img->pixels + sy * img->w;
        uint32_t* dstRow = c->pixels + py * c->w;
        int32_t fx = startFx;
        for (int px = x0; px < x1; px++, fx += stepX) {
            int sx = fx >> 16;
            if (sx < 0 || sx >= img->w) continue;
            if (flipX) sx = img->w - 1 - sx;
            uint32_t sp = srcRow[sx];
            if ((sp >> 24) == 0) continue;
            if (mix256 > 0) sp = tint_premul(sp, *tint, mix256, aMul);
            else if (aMul < 255) sp = scale_premul_alpha(sp, aMul);
            dstRow[px] = blend_premul(dstRow[px], sp);
        }
    }
}

void slap_pic_centered(FrCanvas* c, const FrImage* img, float cx, float cy, float scaleX, float scaleY, bool flipX, float alpha, const FrColor* tint, float tintMix) {
    if (!img || !img->pixels) return;
    slap_pic(c, img, cx - (float)img->w * scaleX * 0.5f, cy - (float)img->h * scaleY * 0.5f,
             scaleX, scaleY, flipX, alpha, tint, tintMix);
}

void spin_and_slap_pic(FrCanvas* c, const FrImage* img, float cx, float cy, float scale, float angleRad, float alpha) {
    if (!c || !c->pixels || !img || !img->pixels || scale <= 0.001f || alpha <= 0.001f) return;
    float hw = (float)img->w * scale * 0.5f;
    float hh = (float)img->h * scale * 0.5f;
    float rad = sqrtf(hw * hw + hh * hh) + 2.0f;
    int x0 = clamp_i((int)floorf(cx - rad), c->clipX0, c->clipX1);
    int y0 = clamp_i((int)floorf(cy - rad), c->clipY0, c->clipY1);
    int x1 = clamp_i((int)ceilf(cx + rad), c->clipX0, c->clipX1);
    int y1 = clamp_i((int)ceilf(cy + rad), c->clipY0, c->clipY1);
    if (x0 >= x1 || y0 >= y1) return;

    float invSc = 1.0f / scale;
    int32_t cs = (int32_t)(cosf(-angleRad) * invSc * 65536.0f);
    int32_t sn = (int32_t)(sinf(-angleRad) * invSc * 65536.0f);
    int32_t halfW = (img->w << 15);
    int32_t halfH = (img->h << 15);
    uint32_t aMul = (uint32_t)clamp_f(alpha * 255.0f, 0.0f, 255.0f);

    for (int py = y0; py < y1; py++) {
        uint32_t* dstRow = c->pixels + py * c->w;
        int ry = py - (int)cy;
        int rx0 = x0 - (int)cx;
        int32_t lx = rx0 * cs - ry * sn + halfW;
        int32_t ly = rx0 * sn + ry * cs + halfH;
        for (int px = x0; px < x1; px++, lx += cs, ly += sn) {
            int sx = lx >> 16;
            int sy = ly >> 16;
            if ((unsigned)sx >= (unsigned)img->w || (unsigned)sy >= (unsigned)img->h) continue;
            uint32_t sp = img->pixels[sy * img->w + sx];
            if ((sp >> 24) == 0) continue;
            if (aMul < 255) sp = scale_premul_alpha(sp, aMul);
            dstRow[px] = blend_premul(dstRow[px], sp);
        }
    }
}

static uint32_t pack_greyscale_premul(uint32_t sp) {
    uint32_t a = sp >> 24;
    if (a == 0) return 0;
    uint32_t r = (sp >> 16) & 0xFF;
    uint32_t g = (sp >> 8) & 0xFF;
    uint32_t b = sp & 0xFF;
    uint32_t lum = ((77 * r + 150 * g + 29 * b) >> 8);
    lum = (lum * 208) >> 8;
    return (a << 24) | (lum << 16) | (lum << 8) | lum;
}

static void draw_tilted_cover_ex(FrCanvas* c, const FrImage* img, float x0, float y0, float x1, float y1, float y2, float y3,
                                 float alpha, bool drawShadow, float colorFrac) {
    if (!c || !c->pixels || !img || !img->pixels || alpha <= 0.01f) return;
    float hLeft = y3 - y0;
    float hRight = y2 - y1;
    if (hLeft <= 2.0f || hRight <= 2.0f || x1 <= x0 + 2.0f) return;

    float q = hLeft / hRight;
    int ix0 = clamp_i((int)floorf(x0), c->clipX0, c->clipX1);
    int ix1 = clamp_i((int)ceilf(x1), c->clipX0, c->clipX1);
    if (ix0 >= ix1) return;

    uint32_t aMul = (uint32_t)clamp_f(alpha * 255.0f, 0.0f, 255.0f);
    uint32_t shadowCol = fr_pack_premul(0, 0, 0, (uint8_t)((120 * aMul) / 255));
    float invDx = 1.0f / (x1 - x0);
    bool useProg = (colorFrac >= 0.0f);
    float splitV = useProg ? (1.0f - clamp_f(colorFrac, 0.0f, 1.0f)) : 0.0f;
    bool drawDivLine = (useProg && splitV > 0.004f && splitV < 0.996f);

    for (int px = ix0; px < ix1; px++) {
        float s = clamp_f((((float)px + 0.5f) - x0) * invDx, 0.0f, 1.0f);
        float yt = y0 + s * (y1 - y0);
        float yb = y3 + s * (y2 - y3);
        float colH = yb - yt;
        if (colH <= 1.0f) continue;

        if (drawShadow) {
            int shx = px + 7;
            if (shx >= c->clipX0 && shx < c->clipX1) {
                int sy0 = clamp_i((int)floorf(yt + 6.0f), c->clipY0, c->clipY1);
                int sy1 = clamp_i((int)ceilf(yb + 8.0f), c->clipY0, c->clipY1);
                for (int py = sy0; py < sy1; py++) {
                    c->pixels[py * c->w + shx] = blend_premul(c->pixels[py * c->w + shx], shadowCol);
                }
            }
        }

        float u = s / (s + (1.0f - s) * q);
        int sx = clamp_i((int)(u * (float)(img->w - 1)), 0, img->w - 1);
        int iy0 = clamp_i((int)floorf(yt), c->clipY0, c->clipY1);
        int iy1 = clamp_i((int)ceilf(yb), c->clipY0, c->clipY1);
        int32_t stepV = (int32_t)(((float)(img->h - 1) * 65536.0f) / colH);
        int32_t fv = (int32_t)((((float)iy0 + 0.5f) - yt) * (float)stepV);
        float ySplit = yt + splitV * colH;

        for (int py = iy0; py < iy1; py++, fv += stepV) {
            int sy = clamp_i(fv >> 16, 0, img->h - 1);
            uint32_t sp = img->pixels[sy * img->w + sx];
            float pyCenter = (float)py + 0.5f;
            if (useProg && pyCenter < ySplit) sp = pack_greyscale_premul(sp);
            if (aMul >= 255) c->pixels[py * c->w + px] = sp;
            else c->pixels[py * c->w + px] = blend_premul(c->pixels[py * c->w + px], scale_premul_alpha(sp, aMul));
            if (drawDivLine) {
                float dist = fabsf(pyCenter - ySplit);
                if (dist < 1.15f) {
                    uint32_t lineCol = fr_pack_premul(255, 255, 255, 235);
                    c->pixels[py * c->w + px] = blend_premul(c->pixels[py * c->w + px], lineCol);
                } else if (dist < 2.25f) {
                    uint32_t rimCol = fr_pack_premul(0, 0, 0, 145);
                    c->pixels[py * c->w + px] = blend_premul(c->pixels[py * c->w + px], rimCol);
                }
            }
        }
    }
}

void draw_tilted_cover(FrCanvas* c, const FrImage* img, float x0, float y0, float x1, float y1, float y2, float y3, float alpha, bool drawShadow) {
    draw_tilted_cover_ex(c, img, x0, y0, x1, y1, y2, y3, alpha, drawShadow, -1.0f);
}

void draw_tilted_cover_progress(FrCanvas* c, const FrImage* img, float x0, float y0, float x1, float y1, float y2, float y3, float alpha, bool drawShadow, float colorFrac) {
    draw_tilted_cover_ex(c, img, x0, y0, x1, y1, y2, y3, alpha, drawShadow, colorFrac);
}

bool has_extension(const char* fn, const char* ext) {
    if (!fn || !ext) return false;
    size_t l1 = strlen(fn), l2 = strlen(ext);
    if (l1 < l2) return false;
    return (strcasecmp(fn + l1 - l2, ext) == 0);
}

static int utf8_next_char(const char* s, uint32_t* outCp) {
    unsigned char c0 = (unsigned char)s[0];
    if (c0 == 0) { if (outCp) *outCp = 0; return 0; }
    if (c0 < 0x80) { if (outCp) *outCp = c0; return 1; }
    if ((c0 & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        if (outCp) *outCp = ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
        return 2;
    }
    if ((c0 & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        if (outCp) *outCp = ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
        return 3;
    }
    if ((c0 & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        if (outCp) *outCp = ((uint32_t)(c0 & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
        return 4;
    }
    if (outCp) *outCp = 0xFFFD;
    return 1;
}

void nuke_weird_utf8_chars(const char* src, char* dst, size_t dstSize) {
    if (!src || !dst || dstSize == 0) return;
    size_t s = 0, d = 0;
    if ((unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) s = 3;
    while (src[s] != '\0' && d + 1 < dstSize) {
        uint32_t cp = 0;
        int len = utf8_next_char(src + s, &cp);
        if (len <= 0) break;
        if (cp == '\t') dst[d++] = ' ';
        else if (cp >= 32 && cp != 0xFFFD) {
            if (d + (size_t)len < dstSize) {
                for (int k = 0; k < len; k++) dst[d++] = src[s + k];
            } else break;
        }
        s += (size_t)len;
    }
    dst[d] = '\0';
    while (d > 0 && (dst[d - 1] == ' ' || dst[d - 1] == '\t' || dst[d - 1] == '\r' || dst[d - 1] == '\n')) {
        dst[--d] = '\0';
    }
}

void chop_file_ext(const char* src, char* dst, size_t dstSize) {
    if (!dst || dstSize == 0) return;
    copy_str_safe(dst, dstSize, src);
    if (strcmp(dst, "..") == 0) return;
    char* dot = strrchr(dst, '.');
    if (dot && dot > dst) *dot = '\0';
}

static char fold_to_ascii(uint32_t cp) {
    if (cp >= 32 && cp <= 126) return (char)cp;
    switch (cp) {
        case 0x00E1: case 0x00E0: case 0x00E2: case 0x00E4: case 0x00E3: return 'a';
        case 0x00C1: case 0x00C0: case 0x00C2: case 0x00C4: case 0x00C3: return 'A';
        case 0x00E9: case 0x00E8: case 0x00EA: case 0x00EB: return 'e';
        case 0x00C9: case 0x00C8: case 0x00CA: case 0x00CB: return 'E';
        case 0x00ED: case 0x00EC: case 0x00EE: case 0x00EF: return 'i';
        case 0x00CD: case 0x00CC: case 0x00CE: case 0x00CF: return 'I';
        case 0x00F3: case 0x00F2: case 0x00F4: case 0x00F6: case 0x00F5: return 'o';
        case 0x00D3: case 0x00D2: case 0x00D4: case 0x00D6: case 0x00D5: return 'O';
        case 0x00FA: case 0x00F9: case 0x00FB: case 0x00FC: return 'u';
        case 0x00DA: case 0x00D9: case 0x00DB: case 0x00DC: return 'U';
        case 0x00F1: return 'n';
        case 0x00D1: return 'N';
        case 0x00A1: return '!';
        case 0x00BF: return '?';
        case 0x2018: case 0x2019: return '\'';
        case 0x201C: case 0x201D: return '"';
        case 0x2013: case 0x2014: return '-';
        default: return '?';
    }
}

float how_wide_is_text(float scale, const char* str) {
    if (!str) return 0.0f;
    float w = 0.0f;
    for (size_t i = 0; str[i] != '\0'; ) {
        uint32_t cp = 0;
        int len = utf8_next_char(str + i, &cp);
        if (len <= 0) break;
        w += (fold_to_ascii(cp) == ' ') ? (13.0f * scale) : (18.5f * scale);
        i += (size_t)len;
    }
    return w;
}

void draw_da_font(FrCanvas* c, float x, float y, float scale, FrColor col, const char* str) {
    const FrImage* fImg = &gAssets.font[global10FpsFrame & 1];
    if (!c || !c->pixels || !fImg->pixels || !str || col.a == 0 || scale <= 0.01f) return;

    float curX = x - 2.0f * scale;
    float dstW = 32.0f * scale;
    float dstH = 36.0f * scale;
    int32_t step = (int32_t)(65536.0f / scale);

    for (size_t i = 0; str[i] != '\0'; ) {
        uint32_t cp = 0;
        int len = utf8_next_char(str + i, &cp);
        if (len <= 0) break;
        i += (size_t)len;

        char ch = fold_to_ascii(cp);
        if (ch == ' ') { curX += 13.0f * scale; continue; }
        int idx = (int)ch - 32;
        if (idx < 0 || idx >= 96) { curX += 18.5f * scale; continue; }

        int gx = (idx % 16) * 32;
        int gy = (idx / 16) * 64;
        int px0 = clamp_i((int)floorf(curX), c->clipX0, c->clipX1);
        int py0 = clamp_i((int)floorf(y), c->clipY0, c->clipY1);
        int px1 = clamp_i((int)ceilf(curX + dstW), c->clipX0, c->clipX1);
        int py1 = clamp_i((int)ceilf(y + dstH), c->clipY0, c->clipY1);

        int32_t startFx = (int32_t)(((float)px0 + 0.5f - curX) * (float)step);
        int32_t fy = (int32_t)(((float)py0 + 0.5f - y) * (float)step);

        for (int py = py0; py < py1; py++, fy += step) {
            int ly = fy >> 16;
            if ((unsigned)ly >= 36u) continue;
            const uint32_t* srcRow = fImg->pixels + (gy + ly) * fImg->w + gx;
            uint32_t* dstRow = c->pixels + py * c->w;
            int32_t fx = startFx;
            for (int px = px0; px < px1; px++, fx += step) {
                int lx = fx >> 16;
                if ((unsigned)lx >= 32u) continue;
                uint32_t sa = srcRow[lx] >> 24;
                if (sa == 0) continue;
                uint32_t ea = (sa * col.a) / 255;
                dstRow[px] = blend_premul(dstRow[px], fr_pack_premul(col.r, col.g, col.b, (uint8_t)ea));
            }
        }
        curX += 18.5f * scale;
    }
}

void draw_da_font_centered(FrCanvas* c, float cx, float y, float scale, FrColor col, const char* str) {
    draw_da_font(c, cx - how_wide_is_text(scale, str) * 0.5f, y, scale, col, str);
}

void draw_scrollin_text(FrCanvas* c, float x, float y, float maxW, float scale, FrColor col, const char* str, float elapsed) {
    if (!str) return;
    int oldX0 = c->clipX0, oldY0 = c->clipY0, oldX1 = c->clipX1, oldY1 = c->clipY1;
    int nx0 = ((int)x > oldX0) ? (int)x : oldX0;
    int nx1 = ((int)(x + maxW) < oldX1) ? (int)(x + maxW) : oldX1;
    fr_canvas_set_clip(c, nx0, oldY0, nx1, oldY1);

    float w = how_wide_is_text(scale, str);
    if (w <= maxW) {
        draw_da_font(c, x, y, scale, col, str);
    } else {
        float span = w + 42.0f;
        float speed = 36.0f;
        float pause = 1.6f;
        float t = fmodf(elapsed, pause + span / speed);
        float shift = (t > pause) ? ((t - pause) * speed) : 0.0f;
        draw_da_font(c, x - shift, y, scale, col, str);
        draw_da_font(c, x - shift + span, y, scale, col, str);
    }
    c->clipX0 = oldX0;
    c->clipY0 = oldY0;
    c->clipX1 = oldX1;
    c->clipY1 = oldY1;
}

static int split_lyric_into_rows(float maxW, float scale, const char* text, char outLines[4][256], float* outScale) {
    float effScale = scale;
    int lineCount = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        lineCount = 0;
        char cur[256] = "";
        const char* p = text;
        bool overflow = false;

        while (*p) {
            while (*p == ' ') p++;
            if (!*p) break;
            const char* sp = strchr(p, ' ');
            char word[128];
            if (sp) {
                size_t wl = (size_t)(sp - p);
                if (wl >= sizeof(word)) wl = sizeof(word) - 1;
                memcpy(word, p, wl);
                word[wl] = '\0';
                p = sp + 1;
            } else {
                copy_str_safe(word, sizeof(word), p);
                p += strlen(p);
            }

            char cand[256];
            if (cur[0] == '\0') copy_str_safe(cand, sizeof(cand), word);
            else {
                size_t cl = strlen(cur);
                copy_str_safe(cand, sizeof(cand), cur);
                if (cl + 2 < sizeof(cand)) {
                    cand[cl] = ' ';
                    copy_str_safe(cand + cl + 1, sizeof(cand) - cl - 1, word);
                }
            }

            if (cur[0] != '\0' && how_wide_is_text(effScale, cand) > maxW) {
                if (lineCount < 2 || (attempt == 2 && lineCount < 3)) {
                    copy_str_safe(outLines[lineCount++], 256, cur);
                    copy_str_safe(cur, sizeof(cur), word);
                } else if (attempt < 2) {
                    overflow = true;
                    break;
                } else {
                    copy_str_safe(cur, sizeof(cur), cand);
                }
            } else {
                copy_str_safe(cur, sizeof(cur), cand);
            }
        }
        if (!overflow && cur[0] != '\0') {
            int lim = (attempt == 2) ? 4 : 3;
            if (lineCount < lim) copy_str_safe(outLines[lineCount++], 256, cur);
            else overflow = true;
        }
        if (!overflow || attempt == 2) break;
        effScale *= 0.84f;
    }
    if (outScale) *outScale = effScale;
    return lineCount;
}

float how_tall_is_lyric(float maxW, float scale, const char* text) {
    if (!text || text[0] == '\0') return 0.0f;
    char lines[4][256];
    float effScale = scale;
    int lineCount = split_lyric_into_rows(maxW, scale, text, lines, &effScale);
    return (lineCount > 0) ? ((float)lineCount * (31.0f * effScale)) : 0.0f;
}

void draw_wrapped_lyric_lines(FrCanvas* c, float cx, float cy, float maxW, float scale, FrColor col, const char* text) {
    if (!text || text[0] == '\0') return;
    char lines[4][256];
    float effScale = scale;
    int lineCount = split_lyric_into_rows(maxW, scale, text, lines, &effScale);
    if (lineCount <= 0) return;

    float lineH = 31.0f * effScale;
    float startY = cy - ((float)lineCount * lineH) * 0.5f;
    for (int i = 0; i < lineCount; i++) {
        float rowScale = effScale;
        float w = how_wide_is_text(rowScale, lines[i]);
        if (w > maxW && w > 1.0f) rowScale *= (maxW / w);
        draw_da_font_centered(c, cx, startY + (float)i * lineH, rowScale, col, lines[i]);
    }
}
