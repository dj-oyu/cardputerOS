/* sketch [-n FRAMES] [-o FILE.png] < FILE.c, sketch --api: tglRun() and tglApi() on the PC, for the agent
 * without a device (examples/zclaw/dogfood.mjs).  Prints the report of `tgl
 * run` and a second line: what the sketch's shaders would take on the V3D, from
 * the operations that really ran.  900: four shaders measured in run 63, within 20%. */
#include "../../../lib/tgl/run_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern unsigned long long sl_steps;
static double us;
static unsigned worst, words;

/* Counted where the shader is drawn: its words per operation are known there. */
bool __real_sl_draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, u16 *px, int w, int h, int step);
bool __wrap_sl_draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, u16 *px, int w, int h, int step)
{
    if (t > .95f) step = 1;         /* the frame that is kept: no blocks */
    sl_steps = 0;
    const bool ok = __real_sl_draw(p, u, t, frame, bind, px, w, h, step);
    /* 12 QPUs, 250 MHz, 4 clocks an instruction for 16 pixels: 750, and loops pack better */
    us = (double)sl_steps * step * step * p->words / CZ_MAX(p->n, 1u) / 900.;
    worst = p->cost;
    words = p->words;
    return ok;
}

int main(int n, char **v)
{
    static char src[TGL_SOURCE_MAX + 1], out[16384];
    int frames = 30;
    const char *png = NULL;
    if (n > 1 && !strcmp(v[1], "--api")) {
        const tgl_api_t *a;
        for (int i = 0; (a = tgl_api(i)); i++) puts(a->decl);
        return 0;
    }
    for (int i = 1; i + 1 < n; i += 2) {
        if (!strcmp(v[i], "-n")) frames = atoi(v[i + 1]);
        if (!strcmp(v[i], "-o")) png = v[i + 1];
    }
    const size_t len = fread(src, 1, TGL_SOURCE_MAX, stdin);
    const int rc = tgl_report(src, len, frames, png, NULL, NULL, out, sizeof(out));
    printf("%s\n{\"shader_us\":%.0f,\"worst\":%u,\"words\":%u}\n", out, us, worst, words);
    return rc;
}
