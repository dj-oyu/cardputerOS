/* Offscreen smoke test shared by v3d gltest pipeline and the host suite.
 * The caller owns a fresh 64 x 64 context and destroys it on every exit. */
#pragma once
#include <cz/webgl.h>

static bool probe_stage(unsigned program, int stage, const char *source)
{
    unsigned shader = glCreateShader(stage);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    int ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) glAttachShader(program, shader);
    glDeleteShader(shader);
    return ok != 0;
}

static bool probe_link(unsigned program)
{
    int ok = 0;
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok) glUseProgram(program);
    return ok != 0;
}

static bool probe_draw(cz_gl_ctx_t *ctx, u32 *pixels)
{
    cz_gl_begin_frame(ctx);
    unsigned p = glCreateProgram();
    if (!probe_stage(p, GL_VERTEX_SHADER,
            "attribute vec2 pos; varying vec2 uv;"
            "void main(){gl_Position=vec4(pos,0.0,1.0);uv=vec2(0.5,0.5);}") ||
        !probe_stage(p, GL_FRAGMENT_SHADER,
            "precision mediump float; varying vec2 uv; uniform sampler2D tex;"
            "void main(){gl_FragColor=texture2D(tex,uv);}"))
        return false;
    glBindAttribLocation(p, 0, "pos");
    if (!probe_link(p)) return false;
    glUniform1i(glGetUniformLocation(p, "tex"), 0);
    unsigned tex = 0, vbo = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    const u8 green[] = {0,255,0,255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, green);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const float vertices[] = {-.75f,-.75f, .75f,-.75f, 0,.75f};
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);
    glClearColor(0,0,1,1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const u16[]){0,1,2});
    u8 center[4] = {0}, corner[4] = {0};
    glReadPixels(32,31,1,1,GL_RGBA,GL_UNSIGNED_BYTE,center);
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,corner);
    pixels[0] = (center[0]<<16) | (center[1]<<8) | center[2];
    pixels[1] = (corner[0]<<16) | (corner[1]<<8) | corner[2];
    return cz_gl_end_frame(ctx,NULL)==1 && !glGetError() &&
           center[0]==0 && center[1]==255 && center[2]==0 &&
           corner[0]==0 && corner[1]==0 && corner[2]==255;
}

static bool probe_compute(void)
{
    unsigned p = glCreateProgram();
    if (!probe_stage(p, GL_COMPUTE_SHADER,
        "#version 310 es\nlayout(local_size_x=16) in;"
        "layout(std430,binding=2) writeonly buffer C{float sums[];};"
        "layout(std430,binding=0) readonly buffer A{float left[];};"
        "layout(std430,binding=1) readonly buffer B{float right[];};"
        "void main(){uint k=gl_GlobalInvocationID.x;sums[k]=left[k]+right[k];}") ||
        !probe_link(p)) return false;
    float row[256];
    unsigned buffers[3] = {0};
    glGenBuffers(3, buffers);
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 256; ++i) row[i] = j==0 ? i : j==1 ? 2*i+1 : 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[j]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(row), row, GL_DYNAMIC_DRAW);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, j, buffers[j]);
    }
    glDispatchCompute(16,1,1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(row), row);
    for (int i = 0; i < 256; ++i)
        if (row[i] != 3*i+1) return false;
    return glGetError()==GL_NO_ERROR;
}
