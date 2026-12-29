/* A 300 KiB NPOT base level plus independent mips and signed cube faces.
 * The scalar GLSL evaluator samples LOD 0. Hardware must choose the green
 * tail when minifying and red when the non-mipmapped filter is selected. */
#include "native_probe.h"
#include <cz/mem.h>
#include <cz/board.h>

static int probe_texnative(void)
{
    cz_gl_ctx_t *ctx = cz_gl_create(64, 64);
    if (!ctx) return 1;
    int rc = 2;
    cz_gl_begin_frame(ctx);
    u32 *data = cz_malloc(320u * 240u * sizeof(u32));
    if (!data) goto done;
    const char *vs = "attribute vec2 pos;varying vec2 uv;"
                     "void main(){uv=pos*.5+.5;gl_Position=vec4(pos,0.,1.);}";
    const char *fs = "precision mediump float; varying vec2 uv;"
                     "uniform sampler2D image; uniform samplerCube sky; uniform vec3 dir;"
                     "void main(){gl_FragColor=texture2D(image,uv)+textureCube(sky,dir);}";
    unsigned v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(v);
    glCompileShader(f);
    unsigned p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    int linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    rc = 3;
    if (!linked) goto done;
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "sky"), 1);
    int dir = glGetUniformLocation(p, "dir");
    unsigned tex[2], buf;
    glGenTextures(2, tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex[1]);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    for (int face = 0; face < 6; ++face) {
        for (int k = 0; k < 16; ++k) data[k] = 0xff000000u | ((face+1) * 32u << 16);
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+face, 0, GL_RGBA, 4, 4,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    }
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    int w = 320, h = 240;
    for (int level = 0; ; ++level) {
        for (int k = 0; k < w*h; ++k) data[k] = level ? 0xff00ff00u : 0xff0000ffu;
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        if (w == 1 && h == 1) break;
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
    }
    const float pos[] = {-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1};
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    const int filters[] = {GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST,
                           GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR};
    for (int face = 0; face < 6; ++face) {
        float axis[3] = {0};
        axis[face / 2] = face & 1 ? -4 : 4;
        glUniform3f(dir, axis[0], axis[1], axis[2]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filters[face]);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        u8 rgb[4] = {0};
        glReadPixels(24, 30, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
        bool mip = face >= 2 && !cz_is_emulated();
        int blue = (face + 1) * 32;
        rc = 4 + face;
        if (glGetError() || rgb[mip] < 245 || rgb[!mip] > 10 ||
            rgb[2] < blue - 9 || rgb[2] > blue + 9) goto done;
    }
    rc = !cz_is_emulated() && cz_webgl_probe_native(ctx, false).draws != 6 ? 10 : 0;
done:
    cz_free(data);
    cz_gl_destroy(ctx);
    return rc;
}
