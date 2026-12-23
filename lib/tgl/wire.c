/* The picture of a sketch where there is no V3D (QEMU, the emulator): the
 * edges of the triangles the GPU would get, from the same vertex buffer and
 * the same matrices.  Lines only: TinyGL has no software rasterizer. */
#include "run_priv.h"
#include <math.h>

typedef struct { float x, y, z, w; } v4_t;
typedef struct { float x, y; } pt_t;

static float clamp01(float v) { return v > 0 ? v < 1 ? v : 1 : 0; }     /* NaN: 0 */

static u16 colour(const cz_v3d_gl_draw_t *d, const cz_v3d_gl_vertex_t *v)
{
    float c[3] = { v->r, v->g, v->b };
    if (d->lit) {                       /* the vertex shader's GL_LIGHT0      */
        float n[3], len = 0, dot = 0;
        for (int i = 0; i < 3; i++) {
            n[i] = d->nmat[i] * v->nx + d->nmat[3 + i] * v->ny + d->nmat[6 + i] * v->nz;
            len += n[i] * n[i];
        }
        if (len > 1e-12f) {
            len = sqrtf(len);
            for (int i = 0; i < 3; i++) dot -= n[i] / len * d->light[i];
            for (int i = 0; i < 3; i++) c[i] *= d->amb[i] + (dot > 0 ? dot : 0) * d->diff[i];
        }
    }
    return (u16)((u32)(clamp01(c[0]) * 31.f + .5f) << 11 | (u32)(clamp01(c[1]) * 63.f + .5f) << 5 |
                 (u32)(clamp01(c[2]) * 31.f + .5f));
}

static v4_t project(const float *m, const cz_v3d_gl_vertex_t *v)
{
    float r[4];
    for (int i = 0; i < 4; i++) r[i] = m[i] * v->x + m[4 + i] * v->y + m[8 + i] * v->z + m[12 + i];
    return (v4_t){ r[0], r[1], r[2], r[3] };
}

static pt_t screen(const cz_v3d_gl_draw_t *d, v4_t v)
{
    return (pt_t){ d->vp[0] + (v.x / v.w * .5f + .5f) * d->vp[2], d->vp[1] + (.5f - v.y / v.w * .5f) * d->vp[3] };
}

static bool in_front(v4_t v) { return v.w > 1e-5f && v.z >= -v.w; }

static bool edge(float p, float q, float *t0, float *t1)
{
    if (p == 0) return q >= 0;
    const float r = q / p;
    if (p < 0) { if (r > *t1) return false; if (r > *t0) *t0 = r; }
    else { if (r < *t0) return false; if (r < *t1) *t1 = r; }
    return true;
}

static void line(u16 *fb, int w, int h, pt_t a, pt_t b, u16 c)
{
    const float dx = b.x - a.x, dy = b.y - a.y;
    float t0 = 0, t1 = 1;
    if (!isfinite(dx) || !isfinite(dy)) return;
    if (!edge(-dx, a.x, &t0, &t1) || !edge(dx, (float)(w - 1) - a.x, &t0, &t1) ||
        !edge(-dy, a.y, &t0, &t1) || !edge(dy, (float)(h - 1) - a.y, &t0, &t1)) return;
    const float x0 = a.x + dx * t0, y0 = a.y + dy * t0, x1 = a.x + dx * t1, y1 = a.y + dy * t1;
    const float span = fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
    const int n = (int)span + 1;
    const float sx = (x1 - x0) / (float)n, sy = (y1 - y0) / (float)n;
    for (int i = 0; i <= n; i++) {
        const int x = (int)(x0 + sx * (float)i + .5f), y = (int)(y0 + sy * (float)i + .5f);
        if (x >= 0 && x < w && y >= 0 && y < h) fb[y * w + x] = c;
    }
}

static void side(u16 *fb, int w, int h, const cz_v3d_gl_draw_t *d, v4_t a, v4_t b, u16 c)
{
    const bool fa = in_front(a), fb_ = in_front(b);
    if (!fa && !fb_) return;
    if (fa != fb_) {                    /* cut at the near plane z = -w       */
        const float da = a.z + a.w, db = b.z + b.w, t = da / (da - db);
        v4_t m = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
        if (!(m.w > 1e-5f)) return;
        if (fa) b = m; else a = m;
    }
    line(fb, w, h, screen(d, a), screen(d, b), c);
}

void tgl_wireframe(const cz_gl_frame_info_t *f, u16 *fb, int w, int h)
{
    for (u32 i = 0; i < f->num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f->draws[i];
        const cz_v3d_gl_vertex_t *v = f->verts + d->first;
        const bool list = d->mode == CZ_V3D_PRIM_TRIANGLES, fan = d->mode == CZ_V3D_PRIM_TRIANGLE_FAN;
        for (u32 k = 0; k + 2 < d->count; k += list ? 3 : 1) {
            /* odd triangles of a strip turn the other way */
            const u32 odd = !list && !fan && (k & 1);
            const cz_v3d_gl_vertex_t *t[3] = { &v[fan ? 0 : k + odd], &v[fan ? k + 1 : k + 1 - odd], &v[k + 2] };
            const v4_t p[3] = { project(d->mvp, t[0]), project(d->mvp, t[1]), project(d->mvp, t[2]) };
            if (d->cull_back && in_front(p[0]) && in_front(p[1]) && in_front(p[2])) {
                const pt_t a = screen(d, p[0]), b = screen(d, p[1]), c = screen(d, p[2]);
                /* y runs down: counter-clockwise has a negative area */
                if ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) >= 0) continue;
            }
            for (int e = 0; e < 3; e++) side(fb, w, h, d, p[e], p[(e + 1) % 3], colour(d, t[e]));
        }
    }
}
