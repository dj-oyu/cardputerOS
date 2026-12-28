/* TinyGL device and host checks for state, mip generation and shader logs. */
#pragma once
#include "gl_probe.h"
#include "gl_probe_geometry.h"

static unsigned probe_state(cz_gl_ctx_t *c)
{
    cz_gl_begin_frame(c);
    int samples = -1, stencil = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    glStencilMask(0x0f);
    glGetIntegerv(GL_STENCIL_WRITEMASK, &stencil);
    if (!glGetString(GL_RENDERER) || samples || stencil != 15) return 1;
    glClearDepth(1);
    glDepthRange(-1, 2);
    float range[2];
    glGetFloatv(GL_DEPTH_RANGE, range);
    if (range[0] != 0 || range[1] != 1) return 2;
    glDepthRangef(.25f, .75f);
    glPolygonOffset(0, 4);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDepthMask(false);
    glColorMask(true, false, false, false);
    glMatrixMode(GL_PROJECTION);
    glOrtho(0, 64, 0, 64, -1, 1);
    glActiveTexture(GL_TEXTURE1);
    glEnable(GL_TEXTURE_2D);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const u8 black[12] = {0}, red[3] = {255,0,0};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, black);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, red);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    /* Two texture repeats per pixel force the 1x1 mip. The masked blue stays. */
    glBegin(GL_TRIANGLES);
    glTexCoord2fv((float[]){0,0}); glVertex2f(0,0);
    glTexCoord2fv((float[]){128,0}); glVertex2f(64,0);
    glTexCoord2fv((float[]){64,128}); glVertex2f(32,64);
    glEnd();
    if (!geometry_sample((8u << 11) | 31u)) return 3;
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tex);
    glColorMask(true, true, true, true);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
    glBlendFunc(GL_ONE, GL_ONE);

    char log[64] = {0};
    int n = 0, ok = 1;
    unsigned bad = glCreateShader(GL_FRAGMENT_SHADER);
    const char *source = "void main(){gl_FragColor=unknown;}";
    glShaderSource(bad, 1, &source, NULL);
    glCompileShader(bad);
    glGetShaderiv(bad, GL_COMPILE_STATUS, &ok);
    glGetShaderInfoLog(bad, sizeof(log), &n, log);
    if (ok || n <= 0 || !*log) return 4;
    glDeleteShader(bad);
    unsigned p = glCreateProgram();
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glGetProgramInfoLog(p, sizeof(log), &n, log);
    if (ok || n <= 0 || !*log) return 5;
    if (!probe_stage(p, GL_VERTEX_SHADER,
            "attribute vec2 pos;uniform mat4 m;uniform vec2 offset;"
            "void main(){gl_Position=m*vec4(pos+offset,0.0,1.0);}") ||
        !probe_stage(p, GL_FRAGMENT_SHADER,
            "precision mediump float;uniform vec4 tint;uniform float level;"
            "void main(){gl_FragColor=tint*level;}") || !probe_link(p)) return 6;
    int pos = glGetAttribLocation(p, "pos");
    if (pos < 0) return 7;
    const float identity[] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    glUniformMatrix4fv(glGetUniformLocation(p, "m"), 1, GL_FALSE, identity);
    glUniform2f(glGetUniformLocation(p, "offset"), .125f, 0);
    glUniform4fv(glGetUniformLocation(p, "tint"), 1, (float[]){0,0,1,1});
    glUniform1f(glGetUniformLocation(p, "level"), .5f);
    const float triangle[] = {-.75f,-.75f, .75f,-.75f, 0,.75f};
    glVertexAttribPointer(pos, 2, GL_FLOAT, GL_FALSE, 0, triangle);
    glEnableVertexAttribArray(pos);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisableVertexAttribArray(pos);
    glUseProgram(0);
    glDeleteProgram(p);
    if (!geometry_sample((8u << 11) | 16u)) return 8;
    return cz_gl_end_frame(c, NULL) == 2 && !glGetError() ? 0 : 9;
}
