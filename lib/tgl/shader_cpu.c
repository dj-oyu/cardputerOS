/* A shader's operations on the CPU: the picture where there is no V3D (the
 * emulator, the PC), and what the tests hold the QPU code against.  16 pixels
 * at a time like the QPU, so loops end when the slowest of them is done. */
#include "shader.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/v3d.h>
#include <math.h>
#include <string.h>

typedef union { float f[16]; u32 u[16]; } lanes_t;

/* The V3D's: towards zero, and past 32 bits the low ones stay (run 63). */
static inline i32 to_int(float f) { return f < 2147483648.f && f >= -2147483648.f ? (i32)f : f < 9e18f && f > -9e18f ? (i32)(u32)(i64)f : 0; }

u32 sl_alu(u32 op, u32 x, u32 y)
{
    const tgl_cell_t a = { .u = x }, b = { .u = y };
    tgl_cell_t r = { .u = 0 };
    switch (op) {
    case SL_MOV: r = a; break;
    case SL_FADD: r.f = a.f + b.f; break;
    case SL_FSUB: r.f = a.f - b.f; break;
    case SL_FMUL: r.f = a.f * b.f; break;
    case SL_FMIN: r.f = fminf(a.f, b.f); break;
    case SL_FMAX: r.f = fmaxf(a.f, b.f); break;
    case SL_MAXABS: r.f = fmaxf(fabsf(a.f), fabsf(b.f)); break;
    case SL_FTOI: r.i = to_int(a.f); break;
    case SL_ITOF: r.f = (float)a.i; break;
    case SL_IADD: r.u = x + y; break;
    case SL_AND: r.u = x & y; break;
    case SL_OR: r.u = x | y; break;
    case SL_XOR: r.u = x ^ y; break;
    case SL_RCP: r.f = 1.f / a.f; break;
    case SL_RSQ: r.f = 1.f / sqrtf(a.f); break;
    case SL_EXP2: r.f = exp2f(a.f); break;
    case SL_LOG2: r.f = log2f(a.f); break;
    default: break;
    }
    return r.u;
}

#ifdef CZ_SELFTEST_TGL
int sl_like_v3d;
unsigned long long sl_steps;                    /* operations done, 16 pixels each */
static u32 alu_v3d(u32 op, u32 x, u32 y)
{
    const tgl_cell_t a = { .u = x }, b = { .u = y };
    tgl_cell_t r = { .u = sl_alu(op, x, y) };
    if (sl_like_v3d == 3) {                 /* exact, but x - x and x * 0 are 0 as when folded */
        if ((op == SL_FSUB && x == y) || (op == SL_FMUL && (a.f == 0 || b.f == 0)) || r.f != r.f) r.u = 0;
        return r.u;
    }
    if (op == SL_FADD) r.f = sl_chop((double)a.f + b.f);
    else if (op == SL_FSUB) r.f = sl_chop((double)a.f - b.f);
    else if (op == SL_FMUL) r.f = sl_product(a.f, b.f);
    else if (op >= SL_RCP && op <= SL_LOG2) r.f = sl_rough(r.f, x);
    return r.u;
}
#endif

/* What the TMU reads: clamped at the edges; between pixels in steps of 1/256. */
static u32 lookup(const sl_bind_t *bind, u32 unit, float s, float t)
{
    u32 w, h;
    const int tex = bind ? bind->tex[unit] : 0;
    cz_v3d_tex_size(tex, 0, &w, &h);
    if (!w) return 0;
    #define INSIDE(f, n) ((f) > 0 ? (f) < (float)(n) ? (u32)(f) : (n) - 1 : 0)
    if (!bind->linear[unit]) { const float x = s * (float)w, y = t * (float)h; return cz_v3d_tex_pixel(tex, 0, INSIDE(x, w), INSIDE(y, h)); }
    const float x = s * (float)w - .5f, y = t * (float)h - .5f;
    const u32 x0 = INSIDE(x, w), y0 = INSIDE(y, h), x1 = CZ_MIN(x0 + (x > 0), w - 1), y1 = CZ_MIN(y0 + (y > 0), h - 1);
    const u32 fx = x > 0 && x0 < x1 ? (u32)((x - (float)x0) * 256.f) : 0, fy = y > 0 && y0 < y1 ? (u32)((y - (float)y0) * 256.f) : 0;
    const u32 p[4] = { cz_v3d_tex_pixel(tex, 0, x0, y0), cz_v3d_tex_pixel(tex, 0, x1, y0), cz_v3d_tex_pixel(tex, 0, x0, y1), cz_v3d_tex_pixel(tex, 0, x1, y1) };
    u32 out = 0;
    for (int i = 0; i < 32; i += 8) {
        const u32 up = (p[0] >> i & 255) * (256 - fx) + (p[1] >> i & 255) * fx, low = (p[2] >> i & 255) * (256 - fx) + (p[3] >> i & 255) * fx;
        out |= (up * (256 - fy) + low * fy + 32768) >> 16 << i;
    }
    return out;
    #undef INSIDE
}

static u32 to_byte(float f) { return (u32)((f > 0 ? f < 1 ? f : 1.f : 0) * 255.f + .5f); }

static void run16(const sl_prog_t *p, lanes_t *v, const lanes_t *k, const u32 *in, const sl_bind_t *bind, const float *x, float y, u32 out[16])
{
#define SRC(r) ((r) >= 0 ? &v[r] : &k[~(r)])
#define EACH for (int l = 0; l < 16; l++)
    u32 inputs = 0;
    EACH out[l] = 255u << 24;
    for (u32 pc = 0; pc < p->n; pc++) {
        const sl_ins_t *s = &p->ins[pc];
        lanes_t *d = s->d >= 0 ? &v[s->d] : NULL;
#ifdef CZ_SELFTEST_TGL
        sl_steps++;
        const bool fn = s->op >= SL_RCP && s->op <= SL_LOG2;
        if (sl_like_v3d && (fn || s->op == SL_FADD || s->op == SL_FSUB || s->op == SL_FMUL)) {
            const lanes_t *a = SRC(s->a), *b = fn ? a : SRC(s->b);
            EACH d->u[l] = alu_v3d(s->op, a->u[l], b->u[l]);
            continue;
        }
#endif
        switch (s->op) {
        case SL_UNIF: EACH d->u[l] = in[inputs]; inputs++; break;
        case SL_VARY: EACH d->f[l] = s->a ? y : x[l]; break;
        case SL_LOOP: case SL_ENDSKIP: case SL_NOP: break;
        case SL_ENDLOOP: {
            const lanes_t *a = SRC(s->a);
            u32 any = 0;
            EACH any |= a->u[l];
            if (any) pc = (u32)s->b;
            break;
        }
        case SL_SKIP: {
            const lanes_t *a = SRC(s->a);
            u32 any = 0;
            EACH any |= sl_cond(s->cc, a->u[l]);
            if (!any) pc = (u32)s->b;
            break;
        }
        case SL_SEL: {
            const lanes_t *a = SRC(s->a), *b = SRC(s->b), *c = SRC(s->c);
            const u32 flip = s->cc & 1 ? ~0u : 0;
            if (s->cc <= SL_ZC) EACH { const u32 m = (a->u[l] ? 0 : ~0u) ^ flip; d->u[l] = (b->u[l] & m) | (c->u[l] & ~m); }
            else EACH { const u32 m = (u32)((i32)a->u[l] >> 31) ^ flip; d->u[l] = (b->u[l] & m) | (c->u[l] & ~m); }
            break;
        }
        case SL_TEX: { const lanes_t *a = SRC(s->a), *b = SRC(s->b); EACH d->u[l] = lookup(bind, s->cc, a->f[l], b->f[l]); break; }
        case SL_BYTE: { const lanes_t *a = SRC(s->a); EACH d->f[l] = (float)(a->u[l] >> (8 * s->cc) & 255) / 255.f; break; }
        case SL_ALPHA: { const lanes_t *a = SRC(s->a); EACH out[l] = to_byte(a->f[l]) << 24; break; }
        case SL_COLOR: {
            const lanes_t *a = SRC(s->a), *b = SRC(s->b), *c = SRC(s->c);
            EACH out[l] |= to_byte(a->f[l]) | to_byte(b->f[l]) << 8 | to_byte(c->f[l]) << 16;
            break;
        }
#define TWO(OP, E) case OP: { const lanes_t *a = SRC(s->a), *b = SRC(s->b); EACH E; break; }
        TWO(SL_FADD, d->f[l] = a->f[l] + b->f[l])
        TWO(SL_FSUB, d->f[l] = a->f[l] - b->f[l])
        TWO(SL_FMUL, d->f[l] = a->f[l] * b->f[l])
        TWO(SL_FMIN, d->f[l] = fminf(a->f[l], b->f[l]))
        TWO(SL_FMAX, d->f[l] = fmaxf(a->f[l], b->f[l]))
        TWO(SL_AND, d->u[l] = a->u[l] & b->u[l])
        default: {
            const bool one = s->op == SL_MOV || s->op == SL_FTOI || s->op == SL_ITOF || (s->op >= SL_RCP && s->op <= SL_LOG2);
            const lanes_t *a = SRC(s->a), *b = one ? a : SRC(s->b);
            EACH d->u[l] = sl_alu(s->op, a->u[l], b->u[l]);
        }
        }
    }
}

static bool draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int target, u16 *px, int w, int h, int step)
{
    lanes_t *v = cz_malloc((size_t)(p->nv + p->nk) * sizeof(*v)), *k = v + p->nv;
    if (!v) return false;
    memset(v, 0, p->nv * sizeof(*v));
    for (u32 i = 0; i < p->nk; i++) EACH k[i].u[l] = p->k[i];
    u32 in[SL_MAX_INPUTS];
    sl_inputs(p, u, t, frame, bind, w, h, in);
    for (int y = 0; y < h; y += step) {
        for (int x = 0; x < w; x += 16 * step) {
            float at[16];
            u32 c[16];
            EACH at[l] = (float)(x + l * step) + .5f;
            run16(p, v, k, in, bind, at, target ? (float)y + .5f : (float)(h - y) - .5f, c);
            if (target) { (void)cz_v3d_tex_write(target, 0, (u32)x, (u32)y, (u32)CZ_MIN(16, w - x), 1, c, 16); continue; }
            for (int l = 0; l < 16 && x + l * step < w; l++) {
                const u16 q = cz_v3d_565_of8(c[l] & 255, c[l] >> 8 & 255, c[l] >> 16 & 255);
                for (int i = 0; i < step && x + l * step + i < w; i++) px[y * w + x + l * step + i] = q;
            }
        }
        for (int i = 1; !target && i < step && y + i < h; i++) memcpy(px + (y + i) * w, px + y * w, (size_t)w * 2);
        cz_yield();
    }
    cz_free(v);
    return true;
}

bool sl_draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, u16 *px, int w, int h, int step)
{
    return draw(p, u, t, frame, bind, 0, px, w, h, step);
}
bool sl_draw_target(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int target)
{
    u32 w, h;
    cz_v3d_tex_size(target, 0, &w, &h);
    return w && draw(p, u, t, frame, bind, target, NULL, (int)w, (int)h, 1);
}
