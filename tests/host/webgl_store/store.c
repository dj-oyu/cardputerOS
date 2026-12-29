/* Reconstruct each RGBA channel independently from the DMA and low planes. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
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

int main(void)
{
    const int widths[] = {1, 7, 8, 9, 16, 23, 64, 150, 152, 512};
    for (unsigned j = 0; j < sizeof(widths)/sizeof(widths[0]); ++j)
        for (int alpha = 0; alpha < 2; ++alpha)
            check(widths[j], widths[j] == 512 ? 512 : 17, alpha);
    puts("WebGL RGBA writeback: flipped rows, DMA RGB565, low bits and alpha OK");
}
