/* The V3D for host tests: draws a recorded frame with the formulas of the
 * vertex and fragment programs (tests/host/v3d proves those programs against
 * the same ones), pixel by pixel.  It stands in for lib/tgl/wire.c. */
#include "../../../lib/tgl/run_priv.h"
#include <cz/v3d_tex.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { RED, GREEN, BLUE, ALPHA, S, T, NVAR };
typedef struct { float x, y, z, w, v[NVAR]; } sv_t;
static float (*rgba)[4];
static float *depth;
static float sat(float v) { return v > 0 ? v < 1 ? v : 1 : 0; }

static sv_t shade(const cz_v3d_gl_draw_t *d, const cz_v3d_gl_vertex_t *v)
{
    const float *m = d->mvp;
    sv_t o;
    float *const c = &o.x;
    for (int i = 0; i < 4; i++) c[i] = m[i] * v->x + m[4 + i] * v->y + m[8 + i] * v->z + m[12 + i];
    const float col[NVAR] = { v->r, v->g, v->b, v->nz, v->nx, v->ny };
    memcpy(o.v, col, sizeof(col));
    if (!(d->how & CZ_V3D_HOW_FX)) o.v[ALPHA] = 1;
    if (!(d->how & CZ_V3D_HOW_FX) && d->lit) {
        float n[3], len = 0, dot = 0;
        for (int i = 0; i < 3; i++) { n[i] = d->nmat[i] * v->nx + d->nmat[3 + i] * v->ny + d->nmat[6 + i] * v->nz; len += n[i] * n[i]; }
        for (int i = 0; i < 3; i++) dot -= n[i] / sqrtf(len) * d->light[i];
        for (int i = 0; i < 3; i++) o.v[i] = sat(o.v[i] * (d->amb[i] + (dot > 0 ? dot : 0) * d->diff[i]));
    }
    return o;
}

/* ---- the texture unit ---- */
static int wrap(int i, int n, u32 mode)
{
    if (mode == CZ_V3D_TEX_REPEAT) return ((i % n) + n) % n;
    if (mode == CZ_V3D_TEX_MIRROR) { const int k = ((i % (2 * n)) + 2 * n) % (2 * n); return k < n ? k : 2 * n - 1 - k; }
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}
static void texel(const cz_v3d_gl_fx_t *x, u32 level, bool nearest, float s, float t, float out[4])
{
    u32 w, h;
    cz_v3d_tex_size((int)x->tex, level, &w, &h);
    const u32 ws = x->tex_mode & 3, wt = x->tex_mode >> 2 & 3;
    const float u = s * (float)w, v = t * (float)h;
    memset(out, 0, 16);
    for (int k = 0; k < (nearest ? 1 : 4); k++) {
        const float fu = nearest ? 0 : u - .5f - floorf(u - .5f), fv = nearest ? 0 : v - .5f - floorf(v - .5f);
        const int i = (int)floorf(nearest ? u : u - .5f) + (k & 1), j = (int)floorf(nearest ? v : v - .5f) + (k >> 1);
        const u32 p = cz_v3d_tex_pixel((int)x->tex, level, (u32)wrap(i, (int)w, ws), (u32)wrap(j, (int)h, wt));
        const float much = nearest ? 1 : (k & 1 ? fu : 1 - fu) * (k >> 1 ? fv : 1 - fv);
        for (int c = 0; c < 4; c++) out[c] += much * (float)(p >> 8 * c & 255) / 255;
    }
}
static void lookup(const cz_v3d_gl_fx_t *x, float s, float t, float lod, float out[4])
{
    const u32 min = x->tex_mode >> 4 & 7;
    const float most = (float)cz_v3d_tex_levels((int)x->tex) - 1;
    if (lod <= 0 || min == CZ_V3D_TEX_LINEAR || min == CZ_V3D_TEX_NEAREST) {
        texel(x, 0, lod <= 0 ? x->tex_mode >> 7 & 1 : min == CZ_V3D_TEX_NEAREST, s, t, out);
        return;
    }
    const bool near = min == CZ_V3D_TEX_NEAREST_MIP_NEAREST || min == CZ_V3D_TEX_NEAREST_MIP_LINEAR;
    if (min == CZ_V3D_TEX_NEAREST_MIP_NEAREST || min == CZ_V3D_TEX_LINEAR_MIP_NEAREST) { texel(x, (u32)fminf(lod + .5f, most), near, s, t, out); return; }
    const float l = fminf(lod, most), f = l - floorf(l);
    float b[4];
    texel(x, (u32)l, near, s, t, out);
    if (f > 0) { texel(x, (u32)l + 1, near, s, t, b); for (int c = 0; c < 4; c++) out[c] += (b[c] - out[c]) * f; }
}

/* ---- the fragment program ---- */
static float factor(u32 f, const float *s, const float *d, int k)
{
    switch (f) {
    case CZ_V3D_BLEND_ZERO: return 0;
    case CZ_V3D_BLEND_ONE: return 1;
    case CZ_V3D_BLEND_SRC_COLOR: return s[k];
    case CZ_V3D_BLEND_INV_SRC_COLOR: return 1 - s[k];
    case CZ_V3D_BLEND_DST_COLOR: return d[k];
    case CZ_V3D_BLEND_INV_DST_COLOR: return 1 - d[k];
    case CZ_V3D_BLEND_SRC_ALPHA: return s[3];
    case CZ_V3D_BLEND_INV_SRC_ALPHA: return 1 - s[3];
    case CZ_V3D_BLEND_DST_ALPHA: return d[3];
    case CZ_V3D_BLEND_INV_DST_ALPHA: return 1 - d[3];
    default: return k == 3 ? 1 : fminf(s[3], 1 - d[3]);
    }
}
static bool pixel(const cz_v3d_gl_fx_t *x, float *c, const float *t, float *d, float w)
{
    const u32 key = x->shader, env = CZ_V3D_FX_ENV(key), fog = CZ_V3D_FX_FOG(key);
    if (key & CZ_V3D_FX_TEX) {
        for (int k = 0; (key & CZ_V3D_FX_TEX_RGB) && k < 3; k++)
            c[k] = env == CZ_V3D_FX_ENV_MODULATE ? c[k] * t[k] : env == CZ_V3D_FX_ENV_REPLACE ? t[k] :
                   env == CZ_V3D_FX_ENV_DECAL ? c[k] * (1 - t[3]) + t[k] * t[3] : env == CZ_V3D_FX_ENV_BLEND ? c[k] * (1 - t[k]) + x->env[k] * t[k] : sat(c[k] + t[k]);
        if ((key & CZ_V3D_FX_TEX_A) && env != CZ_V3D_FX_ENV_DECAL) c[3] = env == CZ_V3D_FX_ENV_REPLACE ? t[3] : c[3] * t[3];
    }
    const float r = x->alpha_ref;
    const u32 at = CZ_V3D_FX_ALPHA(key);
    if ((at == CZ_V3D_FX_ALPHA_LESS && !(c[3] < r)) || (at == CZ_V3D_FX_ALPHA_LEQUAL && !(c[3] <= r)) || (at == CZ_V3D_FX_ALPHA_GREATER && !(c[3] > r)) ||
        (at == CZ_V3D_FX_ALPHA_GEQUAL && !(c[3] >= r)) || (at == CZ_V3D_FX_ALPHA_EQUAL && c[3] != r) || (at == CZ_V3D_FX_ALPHA_NOTEQUAL && c[3] == r)) return false;
    if (fog) {
        const float v = w * x->fog[0], f = sat(fog == CZ_V3D_FX_FOG_LINEAR ? x->fog[1] - v : exp2f(fog == CZ_V3D_FX_FOG_EXP ? v : -v * v));
        for (int k = 0; k < 3; k++) c[k] = f * c[k] + (1 - f) * x->fog_rgb[k];
    }
    float out[4];
    for (int k = 0; k < 4; k++) {
        out[k] = c[k];
        if (key & CZ_V3D_FX_BLEND) {
            const float s = c[k] * factor(CZ_V3D_FX_SRC(key), c, d, k), e = d[k] * factor(CZ_V3D_FX_DST(key), c, d, k);
            const u32 eq = CZ_V3D_FX_EQ(key);
            out[k] = eq == CZ_V3D_FX_EQ_ADD ? s + e : eq == CZ_V3D_FX_EQ_SUB ? s - e : eq == CZ_V3D_FX_EQ_REVSUB ? e - s : eq == CZ_V3D_FX_EQ_MIN ? fminf(c[k], d[k]) : fmaxf(c[k], d[k]);
        }
    }
    for (int k = 0; k < 4; k++) if (!(CZ_V3D_FX_MASK(key) >> k & 1)) d[k] = floorf(sat(out[k]) * 255 + .5f) / 255;
    return true;
}
static bool z_pass(u32 f, float z, float o)
{
    return f == 0 ? false : f == 1 ? z < o : f == 2 ? z == o : f == 3 ? z <= o : f == 4 ? z > o : f == 5 ? z != o : f == 6 ? z >= o : true;
}

/* ---- triangles ---- */
static void raster(const cz_v3d_gl_draw_t *d, const sv_t *a, const sv_t *b, const sv_t *c, int w, int h)
{
    const bool fx = d->how & CZ_V3D_HOW_FX;
    const sv_t *v[3] = { a, b, c };
    float x[3], y[3], z[3], q[3];
    for (int i = 0; i < 3; i++) {
        q[i] = 1 / v[i]->w;                     /* the V3D's 12.4 positions: FTOI cuts towards the centre of the viewport */
        x[i] = d->vp[0] + d->vp[2] * .5f + truncf(v[i]->x * q[i] * d->vp[2] * 8) / 16;
        y[i] = d->vp[1] + d->vp[3] * .5f + truncf(v[i]->y * q[i] * d->vp[3] * -8) / 16;
        z[i] = (v[i]->z * q[i] + 1) * .5f;
    }
    float area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
    if (area == 0) return;
    const int faces = fx ? d->fx.faces : d->cull_back ? 1 : 3;
    if (!(faces & (area < 0 ? 1 : 2))) return;
    const float s = area > 0 ? 1 : -1;
    area *= s;
    int x0 = 0, y0 = 0, x1 = w, y1 = h;
    const int box[4] = { fx ? d->fx.clip[0] : (int)d->vp[0], fx ? d->fx.clip[1] : (int)d->vp[1], fx ? d->fx.clip[2] : (int)d->vp[2], fx ? d->fx.clip[3] : (int)d->vp[3] };
    x0 = CZ_MAX(x0, box[0]); y0 = CZ_MAX(y0, box[1]); x1 = CZ_MIN(x1, box[0] + box[2]); y1 = CZ_MIN(y1, box[1] + box[3]);
    x0 = CZ_MAX(x0, (int)floorf(fminf(x[0], fminf(x[1], x[2])))); x1 = CZ_MIN(x1, (int)ceilf(fmaxf(x[0], fmaxf(x[1], x[2]))));
    y0 = CZ_MAX(y0, (int)floorf(fminf(y[0], fminf(y[1], y[2])))); y1 = CZ_MIN(y1, (int)ceilf(fmaxf(y[0], fmaxf(y[1], y[2]))));
    float ex[3], ey[3];                         /* weight of corner i = its side */
    for (int i = 0; i < 3; i++) { const int j = (i + 1) % 3, k = (i + 2) % 3; ex[i] = -(y[k] - y[j]) * s; ey[i] = (x[k] - x[j]) * s; }
    float push = 0;
    const float zx = (z[0] * ex[0] + z[1] * ex[1] + z[2] * ex[2]) / area, zy = (z[0] * ey[0] + z[1] * ey[1] + z[2] * ey[2]) / area;
    if (fx && d->fx.offset) push = d->fx.offs[0] * fmaxf(fabsf(zx), fabsf(zy)) + d->fx.offs[1] / 16777216.f;
    float lod = 0;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float e[3];
            bool in = true;
            for (int i = 0; i < 3 && in; i++) {
                const int j = (i + 1) % 3;
                e[i] = ex[i] * ((float)px + .5f - x[j]) + ey[i] * ((float)py + .5f - y[j]);
                in = e[i] > 0 || (e[i] == 0 && (ex[i] < 0 || (ex[i] == 0 && ey[i] > 0)));      /* the chip: right, not left (seen); top (a guess) */
            }
            if (!in) continue;
            const float l[3] = { e[0] / area, e[1] / area, e[2] / area };
            const float zz = sat(z[0] * l[0] + z[1] * l[1] + z[2] * l[2] + push);
            const float zq = floorf(zz * 16777215.f) / 16777215.f;
            float *const zb = &depth[py * w + px];
            const u32 func = fx ? d->fx.zfunc : !d->depth_test ? 7 : d->how & CZ_V3D_HOW_LESS ? 1 : 3;
            if (!z_pass(func, zq, *zb)) continue;
            const float iw = q[0] * l[0] + q[1] * l[1] + q[2] * l[2], ww = 1 / iw;
            float var[NVAR];
            for (int k = 0; k < NVAR; k++) var[k] = (v[0]->v[k] * q[0] * l[0] + v[1]->v[k] * q[1] * l[1] + v[2]->v[k] * q[2] * l[2]) * ww;
            float *out = rgba[py * w + px];
            if (!fx) {
                for (int k = 0; k < 3; k++) out[k] = floorf(sat(var[k]) * 255 + .5f) / 255;
                out[3] = 1;
                if (d->depth_test) *zb = zq;
                continue;
            }
            float t[4] = { 0, 0, 0, 0 };
            if (d->fx.shader & CZ_V3D_FX_TEX) {
                u32 tw, th;
                float dx[2], dy[2];
                cz_v3d_tex_size((int)d->fx.tex, 0, &tw, &th);
                float ix = 0, iy = 0;
                for (int i = 0; i < 3; i++) { ix += q[i] * ex[i] / area; iy += q[i] * ey[i] / area; }
                for (int k = 0; k < 2; k++) {
                    float nx = 0, ny = 0;
                    for (int i = 0; i < 3; i++) { nx += v[i]->v[S + k] * q[i] * ex[i] / area; ny += v[i]->v[S + k] * q[i] * ey[i] / area; }
                    dx[k] = (nx - var[S + k] * ix) * ww * (float)(k ? th : tw);
                    dy[k] = (ny - var[S + k] * iy) * ww * (float)(k ? th : tw);
                }
                lod = log2f(fmaxf(1e-6f, fmaxf(hypotf(dx[0], dx[1]), hypotf(dy[0], dy[1]))));
                lookup(&d->fx, var[S], var[T], lod, t);
            }
            if (pixel(&d->fx, var, t, out, ww) && d->fx.zwrite) *zb = zq;
        }
}

static sv_t cut(const sv_t *a, const sv_t *b, float t)
{
    sv_t r;
    const float *x = &a->x, *y = &b->x;
    float *o = &r.x;
    for (u32 i = 0; i < sizeof(r) / 4; i++) o[i] = x[i] + (y[i] - x[i]) * t;
    return r;
}
/* Cut at the near and far planes, and where W is not above 0. */
static void clip(const cz_v3d_gl_draw_t *d, const sv_t *t, int w, int h)
{
    sv_t p[2][8];
    int n = 3, k = 0;
    memcpy(p[0], t, 3 * sizeof(*t));
    for (int plane = 0; plane < 3; plane++, k ^= 1) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            const sv_t *a = &p[k][i], *b = &p[k][(i + 1) % n];
            const float da = plane == 0 ? a->w - 1e-6f : plane == 1 ? a->w + a->z : a->w - a->z, db = plane == 0 ? b->w - 1e-6f : plane == 1 ? b->w + b->z : b->w - b->z;
            if (da >= 0) p[k ^ 1][m++] = *a;
            if ((da >= 0) != (db >= 0)) p[k ^ 1][m++] = cut(a, b, da / (da - db));
        }
        n = m;
    }
    for (int i = 1; i + 1 < n; i++) raster(d, &p[k][0], &p[k][i], &p[k][i + 1], w, h);
}

void tgl_wireframe(const cz_gl_frame_info_t *f, u16 *fb, int w, int h)
{
    rgba = malloc((size_t)(w * h) * sizeof(*rgba));
    depth = malloc((size_t)(w * h) * sizeof(*depth));
    for (int i = 0; i < w * h; i++) {
        depth[i] = 1;
        rgba[i][0] = (float)(fb[i] >> 11) / 31; rgba[i][1] = (float)(fb[i] >> 5 & 63) / 63; rgba[i][2] = (float)(fb[i] & 31) / 31;
        rgba[i][3] = 1;
    }
    for (u32 i = 0; i < f->num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f->draws[i];
        const cz_v3d_gl_vertex_t *v = f->verts + d->first;
        const bool list = d->mode == CZ_V3D_PRIM_TRIANGLES, fan = d->mode == CZ_V3D_PRIM_TRIANGLE_FAN;
        for (u32 k = 0; k + 2 < d->count; k += list ? 3 : 1) {
            const u32 odd = !list && !fan && (k & 1);
            const sv_t t[3] = { shade(d, &v[fan ? 0 : k + odd]), shade(d, &v[fan ? k + 1 : k + 1 - odd]), shade(d, &v[k + 2]) };
            clip(d, t, w, h);
        }
    }
    /* the chip also dithers by one step: not here */
    for (int i = 0; i < w * h; i++) fb[i] = cz_v3d_565(rgba[i][0], rgba[i][1], rgba[i][2]);
    free(rgba);
    free(depth);
}
