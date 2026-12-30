/* Reconstruct each RGBA channel independently from the DMA and low planes. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../lib/web/gl_present.h"
typedef struct {
    int w, h;
    u8 *rgba, *alpha, *low;
    u16 *dma;
} gl_image_t;

static u16 tex_pack565(const u8 *p)
{
    return ((p[0] & 248) << 8) | ((p[1] & 252) << 3) | (p[2] >> 3);
}
static u8 tex_pack_low(const u8 *p)
{
    return (p[0] & 7) << 5 | (p[1] & 3) << 3 | (p[2] & 7);
}

#include "../../../gui/webgl/gl_native_store.inc"

static void check(int w, int h, int alpha)
{
    int n = w*h;
    u8 *src = malloc(4*n);
    gl_image_t im = { .w = w, .h = h, .rgba = malloc(4*n), .dma = malloc(2*n) };
    if (alpha) {
        im.alpha = malloc(n);
        im.low = malloc(n);
    }
    uint32_t state = 1;
    for (int i = 0; i < 4*n; ++i) {
        state = state * 1664525u + 1013904223u;
        src[i] = state >> 24;
    }
    native_store_rgba(&im, src);
    for (int i = 0; i < n; ++i) {
        const u8 *p = src + 4*i;
        assert(!memcmp(im.rgba + 4*((h-1-i/w)*w + i%w), p, 4));
        u16 rgb = im.dma[i];
        assert((rgb >> 11) == p[0]/8 && ((rgb >> 5) & 63) == p[1]/4 && (rgb & 31) == p[2]/8);
        if (alpha) {
            assert((im.low[i] >> 5) == p[0]%8 && ((im.low[i] >> 3) & 3) == p[1]%4);
            assert((im.low[i] & 7) == p[2]%8 && im.alpha[i] == p[3]);
        }
    }
    free(src);
    free(im.rgba);
    free(im.dma);
    free(im.alpha);
    free(im.low);
}

/* Independent scalar reference, including the last pair of source
 * pixels when a rounded-up V3D width is resampled for the DOM. */
static void presentation(int page, int h)
{
    int w = (page + 7) & ~7;
    u16 *src = malloc(w*h*sizeof(*src));
    u32 *out = malloc(page*h*sizeof(*out));
    assert(src && out);
    for (int i = 0; i < w*h; ++i) src[i] = (u16)(i*211 + page);
    web_gl_present565(out, src, w, page, h);
    unsigned step = ((unsigned)w << 16) / page;
    for (int y = 0; y < h; ++y) {
        u32 px[513];
        for (int x = 0; x < w; ++x) {
            u32 p = src[y*w+x], r = p >> 11, g = p >> 5 & 63, b = p & 31;
            px[x] = 0xff000000u | (b << 3 | b >> 2) << 16 |
                    (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2);
        }
        px[w] = px[w-1];
        unsigned at = (step - 65536) / 2;
        for (int x = 0; x < page; ++x, at += step) {
            u32 a = px[at >> 16], b = px[(at >> 16)+1], k = at >> 8 & 255;
            for (unsigned shift = 0; shift < 32; shift += 8) {
                u32 channel = ((a >> shift & 255)*(256-k) + (b >> shift & 255)*k) >> 8;
                assert((out[y*page+x] >> shift & 255) == channel);
            }
        }
    }
    free(src);
    free(out);
}

int main(void)
{
    for (int page = 1; page <= 512; ++page) presentation(page, 3);
    presentation(512, 255);
    const int widths[] = {1, 7, 8, 9, 16, 23, 64, 150, 152, 512};
    for (unsigned j = 0; j < sizeof(widths)/sizeof(widths[0]); ++j)
        for (int alpha = 0; alpha < 2; ++alpha)
            check(widths[j], widths[j] == 512 ? 512 : 17, alpha);
    puts("WebGL RGBA writeback: flipped rows, DMA RGB565, low bits and alpha OK");
}
