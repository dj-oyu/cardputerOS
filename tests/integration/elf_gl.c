/* Offscreen ELF test. The same public calls and expected pixels as the
 * kernel pipeline probe, this time compiled as an independent EL0 app. */
#include <cz/board.h>
#include <string.h>
#include <cz/elfapp.h>
#include <cz/gl.h>
#include <cz/gfx.h>
#include <cz/services.h>
#include "../../drivers/vc/gl_probe.h"

/* Exercise both the immediate and counted integer setters. Check values
 * through reflection and through a real fragment, including matrix order. */
static int check_uniforms(cz_gl_ctx_t *ctx)
{
    unsigned p = glCreateProgram();
    if (!probe_stage(p, GL_VERTEX_SHADER,
                     "attribute vec2 pos; uniform mat2 m;"
                     "void main(){gl_Position=vec4(m*pos,0.0,1.0);}") ||
        !probe_stage(p, GL_FRAGMENT_SHADER,
                     "precision mediump float; uniform ivec2 a; uniform ivec3 b; uniform ivec4 c;"
                     "void main(){gl_FragColor=vec4(float(a.x),float(b.y),float(c.z),1.0);}") ||
        !probe_link(p)) return 9;
    int a = glGetUniformLocation(p, "a"), b = glGetUniformLocation(p, "b");
    int c = glGetUniformLocation(p, "c"), m = glGetUniformLocation(p, "m");
    if (a < 0 || b < 0 || c < 0 || m < 0) return 10;
    glUniform2i(a, 0, -16777217);
    glUniform3i(b, 1, 0, -2);
    glUniform4i(c, 0, 0, 0, -3);
    int v[4] = {0};
    glGetUniformiv(p, a, v);
    if (v[1] != -16777217) return 11;
    glGetUniformiv(p, b, v);
    if (v[2] != -2) return 12;
    glGetUniformiv(p, c, v);
    if (v[3] != -3) return 13;
    const int colour[] = {1, 0, 1, 1};
    glUniform2iv(a, 1, colour);
    glUniform3iv(b, 1, colour);
    glUniform4iv(c, 1, colour);
    const float turn[] = {0, 1, -1, 0};
    glUniformMatrix2fv(m, 1, 0, turn);
    float mat[4] = {0};
    glGetUniformfv(p, m, mat);
    if (mat[1] != 1 || mat[2] != -1) return 14;
    cz_gl_begin_frame(ctx);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    int pos = glGetAttribLocation(p, "pos");
    if (pos < 0) return 15;
    const float tri[] = {-.75f, -.75f, .75f, -.75f, 0, .75f};
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(pos, 2, GL_FLOAT, 0, 0, tri);
    glEnableVertexAttribArray(pos);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisableVertexAttribArray(pos);
    int n = cz_gl_end_frame(ctx, NULL);
    glUseProgram(0);
    glDeleteProgram(p);
    if (n != 1) return 16;
    if (glGetError()) return 17;
    return cz_gl_output(ctx)[32 * 64 + 32] == 0xf81f ? 0 : 18;
}

/* Keep the programmable path selected, even when no draw follows a clear. */
static int check_surfaces(cz_gl_ctx_t *ctx)
{
    const GLenum color = GL_COLOR, attachment = GL_COLOR_ATTACHMENT0;
    static u16 frame[64 * 64];
    cz_gl_begin_frame(ctx);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &color);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(1, 0, 0, 1);
    if (cz_gl_end_frame(ctx, frame) || glGetError()) return 29;
    for (int i = 0; i < 64 * 64; i++)
        if (frame[i] != 0x001f) return 30;

    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    u8 rgba[4] = {0};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (glGetError() || rgba[0] != 255 || rgba[1] || rgba[2]) return 31;

    /* Bottom row red/green, top row blue/white, in GL coordinates. */
    const u8 src[] = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255};
    unsigned fb = 0, tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (!fb || !tex || glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return 32;
    int read = -1, draw = -1;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    if (read != (int)fb || draw || glGetError()) return 33;
    glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &color);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(1, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (glGetError() || rgba[0] || rgba[1] != 255 || rgba[2]) return 34;
    glBlitFramebuffer(0, 0, 2, 2, 0, 0, 2, 2, GL_COLOR_BUFFER_BIT, GL_NEAREST_MIPMAP_NEAREST);
    if (glGetError() != GL_INVALID_ENUM) return 35;
    glEnable(GL_SCISSOR_TEST);
    glScissor(11, 20, 3, 3);
    glBlitFramebuffer(0, 0, 2, 2, 14, 20, 10, 24, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glDisable(GL_SCISSOR_TEST);
    glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 1, &attachment);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &tex);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    if (read || cz_gl_end_frame(ctx, frame) || glGetError()) return 36;
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            u16 expected = 0;
            if (x >= 11 && x < 14 && y >= 20 && y < 23)
                expected = y < 22 ? (x < 12 ? 0x07e0 : 0xf800) : (x < 12 ? 0xffff : 0x001f);
            if (frame[(63 - y) * 64 + x] != expected) return 37;
        }
    }
    return 0;
}

/* A fence must not end a frame or wait in a zero-time query. */
static int check_marker(void)
{
    GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!s || !glIsSync(s)) return 38;
    GLenum status = glClientWaitSync(s, 0, 0);
    if (status != GL_ALREADY_SIGNALED && status != GL_TIMEOUT_EXPIRED) return 39;
    glWaitSync(s, 0, GL_TIMEOUT_IGNORED);
    status = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 3000000000ull);
    if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED) return 40;
    GLint value = 0;
    GLsizei n = 0;
    glGetSynciv(s, GL_SYNC_STATUS, 1, &n, &value);
    if (n != 1 || value != GL_SIGNALED || glGetError()) return 41;
    if (glClientWaitSync(s, 2, 0) != GL_WAIT_FAILED || glGetError() != GL_INVALID_VALUE) return 42;
    glDeleteSync(s);
    if (glIsSync(s) || glGetError()) return 43;
    return 0;
}

/* A streamed position/colour VBO, as used by Maps. Start from a nonzero
 * record, reuse the mapping on another frame, then scissor the draw. */
static int check_stream(cz_gl_ctx_t *ctx)
{
    typedef struct { float x, y, r, g, b; } vertex_t;
    unsigned p = glCreateProgram();
    if (!probe_stage(p, GL_VERTEX_SHADER,
                     "attribute vec2 pos; attribute vec3 color; varying vec3 rgb;"
                     "uniform vec2 scale;"
                     "void main(){gl_Position=vec4(pos.x*scale.x,-pos.y*scale.y,0.,1.);rgb=color;}") ||
        !probe_stage(p, GL_FRAGMENT_SHADER,
                     "precision mediump float; varying vec3 rgb;"
                     "void main(){gl_FragColor=vec4(rgb,1.);}")) return 19;
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 1, "color");
    if (!probe_link(p)) return 20;
    int scale = glGetUniformLocation(p, "scale");
    if (scale < 0) return 21;
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    unsigned vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, 6 * sizeof(vertex_t), NULL, GL_STREAM_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(vertex_t), NULL);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(vertex_t), (void *)(2 * sizeof(float)));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    for (int pass = 0; pass < 3; pass++) {
        int first = pass ? 0 : 3;
        vertex_t *v = glMapBufferRange(GL_ARRAY_BUFFER, first * sizeof(*v), 3 * sizeof(*v),
                                       GL_MAP_WRITE_BIT | GL_MAP_READ_BIT);
        if (!v) return 22;
        /* Fresh allocations must not expose a previous process's stream. */
        if (!pass && (v[0].x || v[1].y || v[2].b)) return 23;
        float r = pass ? 0 : 1, g = pass ? 1 : 0;
        v[0] = (vertex_t){-24, 24, r, g, 0};
        v[1] = (vertex_t){ 24, 24, r, g, 0};
        v[2] = (vertex_t){  0,-24, r, g, 0};
        if (!glUnmapBuffer(GL_ARRAY_BUFFER)) return 24;
        cz_gl_begin_frame(ctx);
        glClear(GL_COLOR_BUFFER_BIT);
        glUniform2f(scale, 1.f / 32, 1.f / 32);
        if (pass == 2) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, 32, 64);
        }
        glDrawArrays(GL_TRIANGLES, first, 3);
        if (cz_gl_end_frame(ctx, NULL) != 1 || glGetError()) return 25;
        const u16 *out = cz_gl_output(ctx);
        u16 rgb = pass ? 0x07e0 : 0xf800;
        if (!out || out[0] || out[32 * 64 + 26] != rgb ||
            out[32 * 64 + 38] != (pass == 2 ? 0 : rgb)) return 26;
        if (!pass) {
            cz_v3d_stats_t st;
            bool hw = cz_v3d_last_stats(&st);
            if (hw == cz_is_emulated() || (hw && !st.tile_count)) return 27;
            cz_printk("elfgl stream %s\n", hw ? "V3D" : "CPU");
        }
    }
    glDisable(GL_SCISSOR_TEST);
    /* The last colour is outside storage. Never use a cached valid layout
     * to fetch from the next page or silently skip range validation. */
    glDrawArrays(GL_TRIANGLES, 4, 3);
    if (glGetError() != GL_INVALID_OPERATION) return 28;
    /* Clear all six tiles, then retain the previous result and replace
     * a small, off-centre rectangle within just one 64x64 tile. */
    if (cz_gl_resize(ctx, 160, 128)) return 44;
    glViewport(0, 0, 160, 128);
    glUniform2f(scale, 1, 1);
    for (int pass = 0; pass < 2; ++pass) {
        const int xy[6][2] = {{-1,-1},{1,-1},{1,1},{-1,-1},{1,1},{-1,1}};
        unsigned flags = GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT | GL_MAP_FLUSH_EXPLICIT_BIT;
        vertex_t *v = glMapBufferRange(GL_ARRAY_BUFFER, 0, 6*sizeof(*v), flags);
        if (!v) return 45;
        for (int i = 0; i < 6; i++)
            v[i] = (vertex_t){xy[i][0], xy[i][1], !pass, pass, 0};
        glFlushMappedBufferRange(GL_ARRAY_BUFFER, 0, 6*sizeof(*v));
        if (!glUnmapBuffer(GL_ARRAY_BUFFER)) return 46;
        if (cz_gl_begin_frame_wait(ctx, 1000)) return 47;
        if (!pass) {
            glClear(GL_COLOR_BUFFER_BIT);
            int rc = check_marker();
            if (rc) return rc;
        } else {
            glEnable(GL_SCISSOR_TEST);
            glScissor(70, 7, 19, 27);
        }
        glDrawArrays(GL_TRIANGLES, 0, 6);
        int rc = check_marker();
        if (rc) return rc;
        if (cz_gl_end_frame(ctx, NULL) != 2 || glGetError()) return 48;
        if (!cz_is_emulated()) {
            cz_v3d_stats_t st;
            if (!cz_v3d_last_stats(&st) || st.tile_count != (pass ? 1u : 6u)) return 49;
        }
        const u16 *out = cz_gl_output(ctx);
        if (!out) return 50;
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 160; ++x) {
                bool green = pass && x >= 70 && x < 89 && y >= 7 && y < 34;
                if (out[(127-y)*160+x] != (green ? 0x07e0 : 0xf800)) return 51;
            }
    }
    glDisable(GL_SCISSOR_TEST);
    if (cz_gl_resize(ctx, 64, 64)) return 52;
    glViewport(0, 0, 64, 64);
    int stage = check_surfaces(ctx);
    if (stage) return stage;
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDeleteBuffers(1, &vbo);
    glUseProgram(0);
    glDeleteProgram(p);
    return 0;
}

static int check_gl(cz_gl_ctx_t *ctx)
{
    int stage = check_stream(ctx);
    if (stage) return stage;
    /* Dispatch, then immediately upload a texture and draw via a VBO. */
    if (!probe_compute()) return 2;
    u32 pixels[2] = {0};
    if (!probe_draw(ctx, pixels)) {
        CZ_LOGI("elfgl", "center=%06x corner=%06x", pixels[0], pixels[1]);
        return 3;
    }

    stage = check_uniforms(ctx);
    if (stage) return stage;

    /* The fixed-function entry points must still work after glUseProgram. */
    glUseProgram(0);
    cz_gl_begin_frame(ctx);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(-.75f, -.75f);
    glVertex2f(.75f, -.75f);
    glVertex2f(0, .75f);
    glEnd();
    cz_gl_fence_t f = cz_gl_submit(ctx);
    if (!f || cz_gl_fence_wait(f, 3000) || cz_gl_triangles_last(ctx) != 1 || glGetError()) return 4;
    const u16 *out = cz_gl_output(ctx);
    if (!out || out[32 * 64 + 32] != 0xf800 || out[0]) return 5;
    if (!cz_is_emulated()) {
        cz_gl_set_hw_transform(ctx, true);
        if (!cz_gl_hw_transform(ctx)) return 6;
        cz_gl_begin_frame(ctx);
        glBegin(GL_TRIANGLES);
        glVertex2f(-.75f, -.75f);
        glVertex2f(.75f, -.75f);
        glVertex2f(0, .75f);
        glEnd();
        if (cz_gl_end_frame(ctx, NULL) != 1 || cz_gl_output(ctx)[32 * 64 + 32] != 0xf800) return 7;
        cz_gl_set_hw_transform(ctx, false);
        if (cz_gl_hw_transform(ctx)) return 8;
    }
    return 0;
}

/* Switch away with an indexed batch pending. Check all byte values in
 * every channel before RGB565 packing can hide a one-ULP error. */
static int check_byte_binding(cz_gl_ctx_t *ctx)
{
    cz_gl_ctx_t *peer = cz_gl_create(8, 8);
    if (!peer) return 111;
    int result = 0;
    float v[4] = {0};
    for (unsigned i = 0; i < 256; ++i) {
        u8 rgba[] = {i, 255-i, i^85, i^170};
        glVertexAttrib4Nub(1, rgba[0], rgba[1], rgba[2], rgba[3]);
        glGetVertexAttribfv(1, GL_CURRENT_VERTEX_ATTRIB, v);
        for (unsigned j = 0; j < 4; ++j)
            if (v[j] != rgba[j] / 255.f) result = 112;
    }
    if (glGetError()) result = 113;
    cz_gl_bind(ctx);
    glVertexAttrib4Nub(1, 3, 127, 203, 17);
    glVertexAttrib4Nub(2, 43, 7, 229, 59);
    cz_gl_bind(peer);
    glGetVertexAttribfv(1, GL_CURRENT_VERTEX_ATTRIB, v);
    if (v[0] != 1 || v[1] != 0 || v[2] != 170/255.f || v[3] != 85/255.f) result = 114;
    cz_gl_destroy(peer);
    cz_gl_bind(ctx);
    return result;
}

/* The kernel linker currently declines preprocessor directives. A late
 * refusal must replay the original records, not mutable client memory. */
static int check_indexed_shader(cz_gl_ctx_t *ctx, bool refuse)
{
    unsigned p = glCreateProgram();
    if (!probe_stage(p, GL_VERTEX_SHADER,
                     "attribute vec2 pos;attribute vec3 color;varying vec3 rgb;"
                     "void main(){gl_Position=vec4(pos*.03125,0.,1.);rgb=color;}") ||
        !probe_stage(p, GL_FRAGMENT_SHADER, refuse ?
                     "#version 100\nprecision mediump float;varying vec3 rgb;"
                     "void main(){gl_FragColor=vec4(rgb,1.);}" :
                     "precision mediump float;varying vec3 rgb;"
                     "void main(){gl_FragColor=vec4(rgb,1.);}")) return 104;
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 1, "color");
    if (!probe_link(p)) return 105;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    cz_gl_begin_frame(ctx);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    i32 xy[] = {-28,-28, -4,-28, -16,-4, 4,-28, 28,-28, 16,-4};
    _Alignas(2) u8 face[] = {0, 0,0, 1,0, 2,0};
    glVertexAttribPointer(0, 2, GL_INT, false, 8, xy);
    glVertexAttrib3f(1, 1,0,0);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, face+1);
    face[1] = 3; face[3] = 4; face[5] = 5;
    glVertexAttrib4Nub(1, 0,255,0,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, face+1);
    int binding = check_byte_binding(ctx);
    if (binding) return binding;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(xy); ++i) xy[i] = 0;
    /* A validated GL_INT layout may be reused, but client bytes may
     * change between calls. The first draw below must now collapse.
     * The replacement pointer has identical type and stride. */
    face[1] = 0; face[3] = 1; face[5] = 2;
    glVertexAttrib4Nub(1, 255,255,0,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, face+1);
    const i32 middle[] = {-6,-28, 6,-28, 0,-4};
    glVertexAttribPointer(0, 2, GL_INT, false, 8, middle);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, face+1);
    face[1] = face[3] = face[5] = 0;
    float quad[] = {-24,8, 24,8, 24,24, -24,24};
    const u16 indices[] = {0,1,2,0,2,3};
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 8, quad);
    glVertexAttrib3f(1, 0,0,1);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, indices);
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(quad); ++i) quad[i] = 0;
    glVertexAttrib4Nub(1, 3, 127, 203, 17);
    glFlush();
    if (cz_gl_end_frame(ctx,NULL) != 6 || glGetError()) return 106;
    float v[4] = {0};
    glGetVertexAttribfv(1, GL_CURRENT_VERTEX_ATTRIB, v);
    if (v[0] != 3/255.f || v[1] != 127/255.f || v[2] != 203/255.f || v[3] != 17/255.f)
        return 115;
    glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, v);
    if (v[0] != 43/255.f || v[1] != 7/255.f || v[2] != 229/255.f || v[3] != 59/255.f)
        return 116;
    glVertexAttrib3f(1, 1,1,1);
    const u16 *out = cz_gl_output(ctx);
    if (!out || out[52*64+16] != 0xf800 || out[52*64+48] != 0x07e0 ||
        out[52*64+32] != 0xffe0 || out[16*64+32] != 0x001f || out[32*64+32]) return 107;
    if (!cz_is_emulated() && !refuse) {
        cz_v3d_stats_t st;
        if (!cz_v3d_last_stats(&st) || st.vertex_count != 18) return 108;
        /* One call larger than both stream capacities. Only the last
         * triangle covers the right-hand sample. */
        static u16 many[4097*3];
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(many); ++i)
            many[i] = i % 3 + (i >= 4096*3 ? 3 : 0);
        const i32 points[] = {-20,-4, -12,-4, -16,4, 12,-4, 20,-4, 16,4};
        cz_gl_begin_frame(ctx);
        glClear(GL_COLOR_BUFFER_BIT);
        glVertexAttribPointer(0, 2, GL_INT, false, 8, points);
        glDrawElements(GL_TRIANGLES, CZ_ARRAY_SIZE(many), GL_UNSIGNED_SHORT, many);
        if (cz_gl_end_frame(ctx,NULL) != 4097 || glGetError()) return 109;
        out = cz_gl_output(ctx);
        if (!out || out[32*64+16] != 0xffff || out[32*64+48] != 0xffff) return 110;
    }
    glDisableVertexAttribArray(0);
    glUseProgram(0);
    glDeleteProgram(p);
    return 0;
}

/* Check draw order across repeated, collinear and off-screen faces.
 * Overwrite every client record and colour before the actual submission. */
static int check_pixel_draw_order(cz_gl_ctx_t *ctx)
{
    unsigned p = glCreateProgram();
    if (!probe_stage(p, GL_VERTEX_SHADER,
            "attribute vec2 pos;attribute vec3 color;uniform mat4 mvp;varying vec3 rgb;"
            "void main(){gl_Position=mvp*vec4(pos,0.,1.);rgb=color;}") ||
        !probe_stage(p, GL_FRAGMENT_SHADER,
            "precision mediump float;varying vec3 rgb;void main(){gl_FragColor=vec4(rgb,1.);}"))
        return 117;
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 1, "color");
    if (!probe_link(p)) return 118;
    const float m[16] = {[0]=1.f/32, [5]=-1.f/32, [10]=-1, [12]=-1, [13]=1, [15]=1};
    glUniformMatrix4fv(glGetUniformLocation(p,"mvp"), 1, false, m);
    glEnableVertexAttribArray(0);
    static const i32 points[][6] = {
        {0,0, 16,0, 0,16}, {0,0, 5,5, 10,10}, {16,0, 32,0, 16,16},
        {1,1, 1,1, 9,2}, {32,0, 48,0, 32,16}, {48,0, 64,0, 48,16},
        {-20,0, -10,0, -10,12}, {0,0, 16,0, 0,16}
    };
    const u16 idx[] = {0,1,2};
    i32 xy[6];
    glVertexAttribPointer(0, 2, GL_INT, false, 8, xy);
    for (int n = 6; n <= 8; ++n) {
        cz_gl_begin_frame(ctx);
        glClear(GL_COLOR_BUFFER_BIT);
        for (int i = 0; i < n; ++i) {
            memcpy(xy, points[i], sizeof xy);
            glVertexAttrib4Nub(1, i == 0 || i == 4 ? 255 : 0,
                              i == 2 || i == 4 ? 255 : 0, i >= 5 ? 255 : 0, 255);
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
        }
        memset(xy, 0, sizeof xy);
        glVertexAttrib3f(1, 0,0,0);
        int submitted = cz_gl_end_frame(ctx,NULL);
        /* The CPU clipper drops face 7 before counting. The native
         * queue accounts for it even when rejected before submission. */
        int clipped = cz_is_emulated() && n >= 7;
        if (submitted != n - clipped || glGetError()) return 119;
        const u16 *out = cz_gl_output(ctx);
        if (!out || out[4*64+4] != (n == 8 ? 31 : 0xf800) || out[4*64+20] != 0x07e0 ||
            out[4*64+36] != 0xffe0 || out[4*64+52] != 31) return 120;
    }
    /* One indexed list with shared positions, separate colours, a
     * duplicate, a collinear face and an unaligned final index. */
    i32 mesh[] = {0,0, 16,0, 0,16, 16,0, 32,0, 16,16, 32,0, 48,0, 32,16};
    u8 rgb[] = {255,0,0, 255,0,0, 255,0,0, 0,255,0, 0,255,0, 0,255,0,
                0,0,255, 0,0,255, 0,0,255};
    const u16 faces[] = {0,1,2, 0,0,0, 3,4,5, 0,1,4, 6,7,8};
    _Alignas(2) u8 elements[1 + sizeof faces];
    memcpy(elements+1, faces, sizeof faces);
    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    glVertexAttribPointer(0, 2, GL_INT, false, 8, mesh);
    glVertexAttribPointer(1, 3, GL_UNSIGNED_BYTE, true, 3, rgb);
    glEnableVertexAttribArray(1);
    glDrawElements(GL_TRIANGLES, 15, GL_UNSIGNED_SHORT, elements+1);
    glDisableVertexAttribArray(1);
    memset(mesh, 0, sizeof mesh);
    memset(rgb, 0, sizeof rgb);
    memset(elements, 0, sizeof elements);
    glVertexAttribPointer(0, 2, GL_INT, false, 8, points[5]);
    glVertexAttrib4Nub(1, 255,255,0,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    if (cz_gl_end_frame(ctx,NULL) != 6 || glGetError()) return 121;
    const u16 *out = cz_gl_output(ctx);
    if (!out || out[4*64+4] != 0xf800 || out[4*64+20] != 0x07e0 ||
        out[4*64+36] != 31 || out[4*64+52] != 0xffe0) return 122;
    glDisableVertexAttribArray(0);
    glUseProgram(0);
    glDeleteProgram(p);
    return 0;
}

static int check_layer(cz_gl_ctx_t *ctx)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0,64,64,0,-1,1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    cz_gfx_fill_rect(0,34,64,64,0x1234);
    cz_gl_begin_frame(ctx);
    glClearColor(0,0,0,0);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glColor3ub(255,0,0);
    for (int i = 0; i < 2049; ++i) {
        float x = i == 2048 ? 32 : 4;
        glVertex2f(x,4);
        glVertex2f(x+24,4);
        glVertex2f(x,28);
    }
    glEnd();
    if (!cz_gl_present_layer(ctx,0,34) || glGetError()) return 91;
    u16 row[64];
    cz_gfx_read(0,42,64,1,row);
    if (row[0] != 0x1234 || row[8] != 0xf800 || row[36] != 0xf800) return 92;
    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!cz_gl_present_layer(ctx,0,34) || cz_gl_output(ctx)[8*64+8]) return 93;
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0,64,98,34,-1,1);
    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    int points[][2] = {{4,38},{28,38},{4,62}};
    u8 face[] = {0,0,0,1,0,2,0};
    glVertexPointer(2,GL_INT,8,points);
    glColor3ub(255,0,0);
    /* Cross the layer capacity with the same client layout before
     * reusing the underlying memory for a different triangle. */
    for (int i=0; i<4097; ++i)
        glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,face+1);
    for (int i=0; i<3; ++i) points[i][0] += 28;
    glVertexPointer(2,GL_INT,8,points);
    glColor3ub(0,255,0);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,face+1);
    glFlush();
    if (!cz_gl_present_layer(ctx,0,34) || glGetError()) return 94;
    cz_gfx_read(0,42,64,1,row);
    if (row[8] != 0xf800 || row[36] != 0x07e0) return 95;

    /* A second binding must not inherit the layer's fast vertex path,
     * current colour or arrays. Rebind after destroying the hot context. */
    glColor3ub(0,0,255);
    cz_gl_ctx_t *other = cz_gl_create(64,64);
    if (!other) return 96;
    cz_gl_begin_frame(other);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,0);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glColor3ub(255,0,0);
    glVertex2f(-.75f,-.75f);
    glVertex2f(.75f,-.75f);
    glVertex2f(0,.75f);
    glEnd();
    bool ok = cz_gl_end_frame(other,NULL) == 1 && !glGetError();
    const u16 *out = cz_gl_output(other);
    ok = ok && out && out[32*64+32] == 0xf800;
    cz_gl_destroy(other);
    cz_gl_begin_frame(ctx);
    if (!ok) return 97;
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,face+1);
    /* Change the address with identical layout, then move the projection
     * origin without changing the address. Each draw owns its old state. */
    int left[][2] = {{4,38},{28,38},{4,62}};
    glVertexPointer(2,GL_INT,8,left);
    glColor3ub(0,255,0);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,face+1);
    glLoadIdentity();
    glOrtho(0,64,64,0,-1,1);
    glColor3ub(255,0,0);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,face+1);
    if (cz_gl_end_frame(ctx,NULL) < 0 || glGetError()) return 98;
    out = cz_gl_output(ctx);
    if (!out || out[8*64+36] != 0x001f || out[8*64+8] != 0x07e0 ||
        out[42*64+8] != 0xf800 || out[42*64+36] != 0) return 99;

    /* Retained target, no pending clear. The fence must include the
     * mixed layer queue, even when a draw ended with a stray vertex. */
    cz_gl_begin_frame(ctx);
    glBegin(GL_TRIANGLES);
    glColor3ub(255,255,255);
    glVertex2f(32,38);
    glVertex2f(56,38);
    glVertex2f(32,62);
    glVertex2f(63,63);
    glEnd();
    glColor3ub(0,0,255);
    glDrawElements(GL_TRIANGLES,3,GL_UNSIGNED_SHORT,face+1);
    glBegin(GL_TRIANGLES);
    glColor3ub(255,0,0);
    glVertex2f(4,38);
    glVertex2f(16,38);
    glVertex2f(4,50);
    glEnd();
    if (check_marker()) return 100;
    if (out[42*64+36] != 0xffff || out[42*64+8] != 0xf800 ||
        out[42*64+20] != 0x001f) return 101;
    if (cz_gl_end_frame(ctx,NULL) != 3 || glGetError()) return 102;
    return 0;
}

static void elfgl_main(void *arg)
{
    (void)arg;
    cz_gl_ctx_t *ctx = cz_gl_create(64, 64);
    int stage = ctx ? check_gl(ctx) : 1;
    if (!stage) {
        cz_gl_destroy(ctx);
        ctx = cz_gl_create_layer(64,64);
        stage = ctx ? check_indexed_shader(ctx,true) : 90;
        if (!stage) stage = check_indexed_shader(ctx,false);
        if (!stage) stage = check_pixel_draw_order(ctx);
        if (!stage) stage = check_layer(ctx);
    }
    if (!stage && !cz_is_emulated()) {
        /* Reserve no extra payload after creation. The original stream
         * must remain usable across repeated overflow and fence waits. */
        cz_gl_destroy(ctx);
        ctx = cz_gl_create_layer(64,64);
        if (ctx) cz_gl_set_limits(ctx, 0, ~0u);
        stage = ctx ? check_layer(ctx) : 103;
        if (stage) stage += 100;
    }
    int error = ctx ? glGetError() : 0;
    const char *result = !ctx ? "NO_CONTEXT" : stage ? "FAIL" : "PASS";
    if (ctx) cz_gl_destroy(ctx);
    cz_setting_set_int("result", stage);
    CZ_LOGI("elfgl", "elfgl %s stage=%d error=%d", result, stage, error);
    cz_printk("elfgl %s stage=%d error=%d\n", result, stage, error);
}

CZ_ELF_APP("elfgl", .title = "ELF GL", .main = elfgl_main, .perms = CZ_PERM_GPU);
