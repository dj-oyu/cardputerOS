/* Check all component layouts, including unaligned RGB16F and subnormals. */
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <cz/gl.h>
#include "../../../gui/webgl/gl_texture_priv.h"
static void cz_yield(void) {}
#include "../../../gui/webgl/gl_float.inc"

static void check_native(int format, int fp)
{
    u8 pixels[256 * 16 + 2], original[sizeof pixels];
    memset(pixels, 0x72, sizeof pixels);
    gl_image_t im = {.w=16, .h=16, .fp=fp, .format=format, .rgba=pixels+1,
                     .bytes=fp*tex_float_channels(format)};
    if (im.bytes < 4) {
        assert(!tex_native_pixels(&im));
        return;
    }
    for (int i = 0; i < 256; ++i) {
        float v = fp == 4 ? i / 255.f : (float)(i & 1);
        float in[4] = {v,1,0,v};
        tex_float_store(&im, i, in);
    }
    memcpy(original, pixels, sizeof pixels);
    gl_image_t ref = im;
    ref.rgba = original+1;
    assert(tex_native_pixels(&im) == im.rgba && im.fp_packed);
    assert(tex_native_pixels(&im) == im.rgba);
    for (int i = 0; i < 256; ++i) {
        float decoded[4], expect[4];
        tex_float_load(&im, i, decoded);
        tex_float_load(&ref, i, expect);
        assert(!memcmp(decoded, expect, sizeof decoded));
    }
    tex_float_restore(&im, 256);
    assert(!memcmp(pixels, original, sizeof pixels));
    const float invalid[] = {0.5f, -0.f, 2.f, -1.f, __builtin_inff(), __builtin_nanf("")};
    for (unsigned j = 0; j < sizeof invalid / sizeof *invalid; ++j) {
        float x = invalid[j], in[4] = {x,x,x,x};
        tex_float_store(&im, 255, in);
        im.fp_rejected = false;
        memcpy(original, pixels, sizeof pixels);
        assert(!tex_native_pixels(&im) && !im.fp_packed && im.fp_rejected);
        assert(!tex_native_pixels(&im));
        assert(!memcmp(pixels, original, sizeof pixels));
    }
}

int main(void)
{
    const int formats[] = {GL_ALPHA, GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_RGB, GL_RGBA, GL_RED, GL_RG};
    const float expected[][4] = {
        {0,0,0,4}, {-2,-2,-2,1}, {-2,-2,-2,4}, {-2,3,0x1p-24f,1}, {-2,3,0x1p-24f,4},
        {-2,0,0,1}, {-2,3,0,1}
    };
    for (int fp = 2; fp <= 4; fp += 2) {
        int width = 0;
        assert(tex_float_format(fp == 2 ? GL_RGBA16F : GL_RGBA32F, &width) == GL_RGBA && width == fp);
        for (unsigned i = 0; i < sizeof(formats)/sizeof(*formats); ++i) {
            check_native(formats[i], fp);
            u8 buf[40];
            memset(buf, 0xa5, sizeof(buf));
            gl_image_t im = {.fp=fp, .format=formats[i], .rgba=buf+1,
                             .bytes=fp*tex_float_channels(formats[i])};
            float in[4] = {-2,3,0x1p-24f,4}, out[4] = {0};
            tex_float_store(&im, 1, in);
            assert(buf[im.bytes] == 0xa5 && buf[1+2*im.bytes] == 0xa5);
            tex_float_load(&im, 1, out);
            assert(!memcmp(out, expected[i], sizeof(out)));
        }
    }
    assert(tex_float_width(GL_HALF_FLOAT_OES) == 2 && tex_float_width(GL_FLOAT) == 4);
    puts("WebGL packed float and binary16 channels OK");
}
