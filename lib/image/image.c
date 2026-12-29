/* Image files to RGB565 (include/cz/image.h): stb_image (third_party/stb_image,
 * with yield points added by tools/stb_image.py) + an area-average scaler.
 * Portable: tests/host/image builds this file with a small shim.          */
#include <string.h>
#include <stdlib.h>
#include <cz/away.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <cz/image.h>

/* A picture is decoded on another core if there is one (cz_away()): from here on nothing of the kernel but the heap and
 * cz_breathe(), which also lets the other threads run while it decodes on core 0. */
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void)0)
#define STBI_MAX_DIMENSIONS 16384
#define STBI_YIELD() cz_breathe()
#if defined(__aarch64__) && !defined(CZ_HOST_TEST)
#define STBI_NEON
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
/* (for the whole file: with STB_IMAGE_STATIC the unused *_thread prototypes
 * are reported at the end of the translation unit) */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static const char *img_err = "";

const char *cz_image_error(void) { return img_err; }

int cz_image_info(const void *data, size_t len, int *w, int *h)
{
    int x, y, c;
    if (!data || len > 0x7FFFFFFF || !stbi_info_from_memory(data, (int)len, &x, &y, &c)) {
        img_err = "not a JPEG, PNG, BMP or GIF picture";
        return -CZ_EINVAL;
    }
    if (w)
        *w = x;
    if (h)
        *h = y;
    return 0;
}

static inline u16 rgb565(u32 r, u32 g, u32 b)
{
    return (u16)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Area-average (box) scaling of an 8-bit RGB / RGBA picture to tw x th. */
static int scale(const u8 *src, int sw, int sh, int comp, int tw, int th, u16 bg, u16 *dst)
{
    int *xb = malloc(sizeof(int) * (size_t)(tw + 1));
    u32 *acc = malloc(sizeof(u32) * 3 * (size_t)tw);
    if (!xb || !acc) {
        free(xb);
        free(acc);
        return -CZ_ENOMEM;
    }
    for (int x = 0; x <= tw; x++)
        xb[x] = (int)((i64)x * sw / tw);
    u32 br = (bg >> 8) & 0xF8, bgc = (bg >> 3) & 0xFC, bb = (bg << 3) & 0xF8;
    br |= br >> 5;
    bgc |= bgc >> 6;
    bb |= bb >> 5;
    for (int oy = 0; oy < th; oy++) {
        int y0 = (int)((i64)oy * sh / th), y1 = (int)((i64)(oy + 1) * sh / th);
        if (y1 <= y0)
            y1 = y0 + 1;
        memset(acc, 0, sizeof(u32) * 3 * (size_t)tw);
        for (int y = y0; y < y1; y++) {
            const u8 *row = src + (size_t)y * (size_t)sw * (size_t)comp;
            for (int ox = 0; ox < tw; ox++) {
                int x0 = xb[ox], x1 = xb[ox + 1] > x0 ? xb[ox + 1] : x0 + 1;
                u32 r = 0, g = 0, b = 0;
                const u8 *p = row + (size_t)x0 * (size_t)comp;
                for (int x = x0; x < x1; x++, p += comp) {
                    if (comp == 4) {
                        u32 a = p[3], na = 255 - a;
                        r += (p[0] * a + br * na) / 255;
                        g += (p[1] * a + bgc * na) / 255;
                        b += (p[2] * a + bb * na) / 255;
                    } else {
                        r += p[0];
                        g += p[1];
                        b += p[2];
                    }
                }
                acc[3 * ox] += r;
                acc[3 * ox + 1] += g;
                acc[3 * ox + 2] += b;
            }
        }
        u16 *out = dst + (size_t)oy * (size_t)tw;
        for (int ox = 0; ox < tw; ox++) {
            int x0 = xb[ox], x1 = xb[ox + 1] > x0 ? xb[ox + 1] : x0 + 1;
            u32 n = (u32)(x1 - x0) * (u32)(y1 - y0);
            out[ox] = rgb565((acc[3 * ox] + n / 2) / n, (acc[3 * ox + 1] + n / 2) / n, (acc[3 * ox + 2] + n / 2) / n);
        }
        cz_breathe();
    }
    free(xb);
    free(acc);
    return 0;
}

static int decode_fit(const void *data, size_t len, int max_w, int max_h, bool upscale, u16 bg, cz_image_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    if (max_w < 1 || max_h < 1)
        return -CZ_EINVAL;
    int sw, sh, comp;
    if (!data || len > 0x7FFFFFFF || !stbi_info_from_memory(data, (int)len, &sw, &sh, &comp)) {
        img_err = "not a JPEG, PNG, BMP or GIF picture";
        return -CZ_EINVAL;
    }
    if (sw < 1 || sh < 1 || (u64)sw * (u64)sh > CZ_IMAGE_MAX_PIXELS) {
        img_err = "picture too large";
        return -CZ_ENOSPC;
    }
    int want = comp == 2 || comp == 4 ? 4 : 3;
    int w, h, c;
    u8 *px = stbi_load_from_memory(data, (int)len, &w, &h, &c, want);
    if (!px) {
        img_err = stbi_failure_reason() ? stbi_failure_reason() : "decode failed";
        return -CZ_EINVAL;
    }
    /* fit: the largest size with the aspect ratio kept */
    int tw = w, th = h;
    if (w > max_w || h > max_h || upscale) {
        if ((i64)w * max_h >= (i64)h * max_w) {         /* width limits */
            tw = max_w;
            th = (int)(((i64)h * max_w + w / 2) / w);
        } else {
            th = max_h;
            tw = (int)(((i64)w * max_h + h / 2) / h);
        }
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
    }
    u16 *dst = malloc(sizeof(u16) * (size_t)tw * (size_t)th);
    int r = dst ? scale(px, w, h, want, tw, th, bg, dst) : -CZ_ENOMEM;
    stbi_image_free(px);
    if (r < 0) {
        free(dst);
        img_err = "out of memory";
        return r;
    }
    out->px = dst;
    out->w = tw;
    out->h = th;
    out->src_w = w;
    out->src_h = h;
    return 0;
}

typedef struct { const void *data; size_t len; int max_w, max_h; bool upscale; u16 bg; cz_image_t *out; } fit_t;
static int fit(void *arg)
{
    const fit_t *f = arg;
    return decode_fit(f->data, f->len, f->max_w, f->max_h, f->upscale, f->bg, f->out);
}

int cz_image_decode_fit(const void *data, size_t len, int max_w, int max_h, bool upscale, u16 bg, cz_image_t *out)
{
    fit_t f = { data, len, max_w, max_h, upscale, bg, out };
    return cz_away(fit, &f, 48u << 10);
}

int cz_image_load_fit(const char *path, int max_w, int max_h, bool upscale, u16 bg, cz_image_t *out)
{
    if (out)
        memset(out, 0, sizeof(*out));
    char *data = NULL;
    size_t len = 0;
    int r = cz_read_file(path, &data, &len);
    if (r < 0) {
        img_err = "cannot read the file";
        return r;
    }
    r = cz_image_decode_fit(data, len, max_w, max_h, upscale, bg, out);
    free(data);
    return r;
}

void cz_image_free(cz_image_t *img)
{
    if (!img)
        return;
    free(img->px);
    img->px = NULL;
    img->w = img->h = 0;
}
