/* glsl_oracle.py: pixel() is the shader as C++, text[] its source.  Prints the
 * share of pixels that sl_draw() has in another colour, -1 if it is refused. */
#include "../../../lib/tgl/shader.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const char text[];
extern void pixel(float x, float y, float t, float w, float h, int frame, float *c);

int main(void)
{
    static u16 px[320 * 170];
    const bool small = !strstr(text, "mainImage");         /* a random one: small numbers */
    const int W = small ? 48 : 320, H = small ? 32 : 170, STEP = small ? 1 : 5;
    static u32 u[SL_MAX_UNIFORMS];
    const tgl_cell_t v = { .f = .7f };
    for (int i = 0; i < SL_MAX_UNIFORMS; i++) u[i] = v.u;
    tgl_error_t err;
    sl_prog_t *p = sl_compile(text, strlen(text), &err);
    if (!p || !sl_qpu(p, &err)) { printf("-1 %d: %s\n", err.line, err.msg); return 0; }
    /* a wide shader's 16 lanes must not touch each other: every pixel, some rows */
    if (!sl_draw(p, u, 1.3f, 7, NULL, px, W, H, 1)) return 1;
    int off = 0, all = 0, fx = 0, fy = 0;
    for (int y = 2; y < H; y += STEP) for (int x = 0; x < W; x += small ? 1 : 3) {
        float c[3];
        pixel((float)x + .5f, (float)(H - y) - .5f, 1.3f, (float)W, (float)H, 7, c);
        if (!isfinite(c[0]) || !isfinite(c[1]) || !isfinite(c[2])) continue;
        const int got[3] = { px[y * W + x] >> 11, px[y * W + x] >> 6 & 31, px[y * W + x] & 31 };
        bool bad = false;
        for (int i = 0; i < 3; i++) if (fabsf(fminf(fmaxf(c[i], 0), 1) * 31 - (float)got[i]) > 2.1f) bad = true;
        all++;
        if (bad && !off++) { fx = x; fy = y; }
    }
    printf("%.4f first at %d,%d of %d\n", all ? (double)off / all : 0, fx, fy, all);
    return 0;
}
