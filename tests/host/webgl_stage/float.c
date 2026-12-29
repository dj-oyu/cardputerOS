/* Check all component layouts, including unaligned RGB16F and subnormals. */
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <cz/gl.h>
#include "../../../gui/webgl/gl_texture_priv.h"
#include "../../../gui/webgl/gl_float.inc"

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
