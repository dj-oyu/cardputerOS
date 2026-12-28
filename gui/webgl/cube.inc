/* Recreate the entire page-side graphics context on every frame. */
#include <cz/mem.h>
#include <cz/board.h>
#include "native_probe.h"
#include <math.h>
#include "../../kernel/core/sched_priv.h"

static bool cube_frame(cz_gl_ctx_t *c, float angle, u32 *checksum)
{
    const char *src[] = {
        "attribute vec3 pos; attribute vec2 tex; uniform mat4 mvp; varying vec2 uv;"
        "void main(){uv=tex;gl_Position=mvp*vec4(pos,1.0);}",
        "precision mediump float; varying vec2 uv; uniform sampler2D atlas;"
        "void main(){gl_FragColor=texture2D(atlas,uv);}"
    };
    unsigned p = glCreateProgram();
    for (int i = 0; i < 2; i++) {
        unsigned shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(shader, 1, &src[i], NULL);
        glCompileShader(shader);
        glAttachShader(p, shader);
        glDeleteShader(shader);
    }
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 1, "tex");
    glLinkProgram(p);
    int linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    glUseProgram(p);
    float x = cosf(angle), z = sinf(angle);
    /* Column-major rotation, fixed tilt and perspective divide. */
    float m[] = {x,-.5f*z,-.25f*z,-.25f*z, 0,.866f,-.144f,-.144f,
                 z,.5f*x,.25f*x,.25f*x, 0,0,0,2.35f};
    glUniformMatrix4fv(glGetUniformLocation(p, "mvp"), 1, GL_FALSE, m);
    glUniform1i(glGetUniformLocation(p,"atlas"), 0);

    static const u8 faces[6][4] = {
        {0,1,3,2}, {4,6,7,5}, {0,4,5,1}, {2,3,7,6}, {0,2,6,4}, {1,5,7,3}
    };
    float vertices[24][5];
    u16 indices[36];
    for (int i = 0; i < 6; i++) {
        for (int j = 0; j < 4; j++) {
            float *v = vertices[i*4+j];
            for (int k = 0; k < 3; k++) v[k] = (faces[i][j] & (1 << k)) ? 1 : -1;
            v[3] = j == 1 || j == 2;
            v[4] = j >= 2;
        }
        for (int j = 0; j < 6; j++) indices[6*i+j] = 4*i + (int[]){0,1,2,0,2,3}[j];
    }
    cz_gl_buffers_only(c);
    unsigned id[2], tex;
    glGenBuffers(2,id);
    glBindBuffer(GL_ARRAY_BUFFER,id[0]);
    glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    glVertexAttribPointer(0,3,GL_FLOAT,false,5*sizeof(float),NULL);
    glVertexAttribPointer(1,2,GL_FLOAT,false,5*sizeof(float),(void *)(3*sizeof(float)));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,id[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
    glGenTextures(1,&tex);
    glBindTexture(GL_TEXTURE_2D,tex);
    const u8 pixels[] = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES,36,GL_UNSIGNED_SHORT,NULL);
    if (cz_gl_end_frame(c,NULL) != 12 || glGetError()) return false;
    const u16 *out = cz_gl_output(c);
    int w = cz_gl_width(c), h = cz_gl_height(c);
    if (!out || out[0] || !out[(h/2)*w+w/2]) return false;
    unsigned colors = 0;
    *checksum = 0;
    for (int i = 0; i < w*h; i++) {
        *checksum = *checksum * 31u + out[i];
        if (out[i] == 0xf800) colors |= 1;
        if (out[i] == 0x07e0) colors |= 2;
        if (out[i] == 0x001f) colors |= 4;
        if (out[i] == 0xffff) colors |= 8;
    }
    return colors == 15;
}

/* Repeat the reported odd-width lifecycle and its aligned control.
 * Check both heaps after drawing and again after releasing all objects. */
static int cube_stride(cz_tty_t *tty)
{
    for (int w = 150; w <= 152; w += 2) {
        unsigned draws = 0, times[9] = {0};
        u32 first = 0, hash = 0;
        for (int i = -1; i < 9; ++i) {
            if (cz_heap_check()) return 1;
            u64 start = cz_time_us();
            cz_gl_ctx_t *c = cz_gl_create(w, 110);
            if (!c) return 2;
            cz_gl_begin_frame(c);
            bool ok = cube_frame(c, .09f*i, &hash);
            gl_native_stats stats = cz_webgl_probe_native(c, false);
            int after_draw = cz_heap_check();
            cz_gl_destroy(c);
            int after_free = cz_heap_check();
            if (!ok || after_draw || after_free) {
                cz_tty_printf(tty, "stride w=%d i=%d image=%d draw_heap=%d free_heap=%d rc=%d\n",
                              w, i, ok, after_draw, after_free, stats.error);
                return 3;
            }
            draws += stats.draws;
            if (i < 0) first = hash;
            else {
                unsigned dt = (unsigned)(cz_time_us()-start);
                int k = i;
                while (k && times[k-1] > dt) { times[k] = times[k-1]; --k; }
                times[k] = dt;
            }
            cz_yield();
        }
        cz_tty_printf(tty, "stride %dx110 frames=10 native=%u lifecycle_us=%u changed=%d heap=0\n",
                      w, draws, times[4], first != hash);
        if (first == hash || draws != (!cz_is_emulated() && w == 152 ? 10u : 0u)) return 4;
    }
    return 0;
}

static int cube_test(cz_tty_t *tty)
{
    cz_heap_stats_t h0, d0, h1, d1;
    size_t retired0 = 0;
    u32 first = 0;
    bool changed = false;
    /* Two compile workers per context. Fill the scheduler's 32-entry
     * graveyard before measuring repeated allocations. */
    for (int frame = -17; frame < 50; frame++) {
        cz_gl_ctx_t *c = cz_gl_create(64,64);
        if (!c) return 1;
        cz_gl_begin_frame(c);
        u32 hash = 0;
        bool ok = cube_frame(c, frame * .09f, &hash);
        cz_gl_destroy(c);
        cz_yield();
        if (!ok) {
            cz_tty_printf(tty, "cube failed frame=%d\n", frame);
            return 1;
        }
        if (frame == -1) {
            cz_heap_stats(&h0);
            cz_dma_stats(&d0);
            retired0 = cz__sched_retired_bytes();
            first = hash;
        } else if (hash != first) changed = true;
    }
    cz_heap_stats(&h1);
    cz_dma_stats(&d1);
    /* The warmed-up graveyard has a fixed count and header cost. Only
     * subtract its measured change in payload, never an arbitrary margin. */
    int retired = (int)cz__sched_retired_bytes() - (int)retired0;
    int heap = (int)h1.used - (int)h0.used;
    int dma = (int)d1.used - (int)d0.used;
    int live = (int)((h1.allocs - h0.allocs) - (h1.frees - h0.frees));
    int dma_live = (int)((d1.allocs - d0.allocs) - (d1.frees - d0.frees));
    int check = cz_heap_check();
    cz_tty_printf(tty, "cube frames=50 changed=%d heap_delta=%d dma_delta=%d heap_check=%d "
                       "retired_delta=%d net_delta=%d live_delta=%d dma_live_delta=%d\n",
                  changed, heap, dma, check, retired, heap - retired, live, dma_live);
    return !changed || check || heap > retired || dma > 0 || live > 0 || dma_live > 0;
}
