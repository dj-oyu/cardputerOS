/* Offscreen glyph workload. Compare every pixel, without an LCD transfer. */
#pragma once
#include <cz/webgl.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/v3d.h>
#include <string.h>

typedef struct {
    u64 upload_us, frame_us, cpu_us;
    unsigned wrong, vertices;
} web_times;

static int probe_web(web_times *t)
{
    enum { W = 320, H = 146, GW = 8, GH = 12 };
    *t = (web_times){0};
    cz_gl_ctx_t *c = cz_gl_create(W, H);
    if (!c) return -CZ_ENOMEM;
    int rc = -CZ_ENOMEM;
    u16 *ref = cz_malloc(W * H * sizeof(*ref));
    if (!ref) goto done;
    u8 atlas[GW * GH];
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            atlas[y*GW+x] = x == 1 || (y == 10 && x < 7) || (y == 5 && x < 5) ? 255 : 0;
    rc = cz_gl_begin_frame_wait(c, 100);
    if (rc) goto done;
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glColor4f(1, 1, 1, 1);
    glOrtho(0, W, 0, H, -1, 1);
    unsigned id = 0;
    u64 start = cz_time_us();
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, GW, GH, 0, GL_ALPHA, GL_UNSIGNED_BYTE, atlas);
    t->upload_us = cz_time_us() - start;
    start = cz_time_us();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(3, 0, W-6, H);
    glBegin(GL_QUADS);
    for (int i = 0; i < 400; i++) {
        int x = i%40*GW, y = 13 + i/40*GH;
        glTexCoord2f(0,0); glVertex2f(x, y);
        glTexCoord2f(1,0); glVertex2f(x+GW, y);
        glTexCoord2f(1,1); glVertex2f(x+GW, y+GH);
        glTexCoord2f(0,1); glVertex2f(x, y+GH);
    }
    glEnd();
    cz_gl_fence_t f = cz_gl_submit(c);
    rc = f ? cz_gl_fence_wait(f, cz_is_emulated() ? 20000 : 2000) : -CZ_EIO;
    t->frame_us = cz_time_us() - start;
    if (rc) goto done;
    cz_v3d_stats_t stats;
    if (!cz_is_emulated() && cz_v3d_last_stats(&stats)) t->vertices = stats.vertex_count;
    start = cz_time_us();
    memset(ref, 0, W * H * sizeof(*ref));
    for (int y = 0; y < 10*GH; y++)
        for (int x = 3; x < W-3; x++)
            if (atlas[(y%GH)*GW+x%GW]) ref[(H-14-y)*W+x] = 0xffff;
    t->cpu_us = cz_time_us() - start;
    const u16 *actual = cz_gl_output(c);
    if (!actual) { rc = -CZ_EIO; goto done; }
    for (int i = 0; i < W*H; i++) t->wrong += actual[i] != ref[i];
    if (t->wrong || glGetError() || (!cz_is_emulated() && t->vertices != 2400) || cz_gl_triangles_last(c) != 800)
        rc = -CZ_EPROTO;
done:
    cz_free(ref);
    cz_gl_destroy(c);
    return rc;
}
