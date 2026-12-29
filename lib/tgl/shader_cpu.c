/* A shader's operations on the CPU: the picture where there is no V3D (the
 * emulator, the PC), and what the tests hold the QPU code against.  16 pixels
 * at a time like the QPU, so loops end when the slowest of them is done. */
#include "shader.h"
#include "shader_eval.h"
#ifndef CZ_USER_LIB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/v3d.h>
#include <cz/smp.h>
#endif
#include <math.h>
#include <string.h>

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
    case SL_UTOF: r.f = (float)x; break;
    case SL_USUB: r.u = x - y; break;
    case SL_UMUL: r.u = x * y; break;
    /* GLSL leaves zero divisors and oversized shifts undefined. Give
     * them a deterministic value even when evaluating masked branches. */
    case SL_UDIV: r.u = y ? x / y : 0; break;
    case SL_UMOD: r.u = y ? x % y : 0; break;
    case SL_USHL: r.u = x << (y & 31); break;
    case SL_USHR: r.u = x >> (y & 31); break;
    case SL_ULT: r.u = x < y ? ~0u : 0; break;
    case SL_UMIN: r.u = x < y ? x : y; break;
    case SL_UMAX: r.u = x > y ? x : y; break;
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

#ifndef CZ_USER_LIB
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
static inline u32 lookup(int tex, u32 w, u32 h, bool linear, float s, float t)
{
    if (!w) return 0;
    #define INSIDE(f, n) ((f) > 0 ? (f) < (float)(n) ? (u32)(f) : (n) - 1 : 0)
    if (!linear) { const float x = s * (float)w, y = t * (float)h; return cz_v3d_tex_pixel(tex, 0, INSIDE(x, w), INSIDE(y, h)); }
    const float x = s * (float)w - .5f, y = t * (float)h - .5f;
    const u32 x0 = INSIDE(x, w), y0 = INSIDE(y, h), x1 = CZ_MIN(x0 + (x > 0), w - 1), y1 = CZ_MIN(y0 + (y > 0), h - 1);
    const u32 fx = x > 0 && x0 < x1 ? (u32)((x - (float)x0) * 256.f) : 0, fy = y > 0 && y0 < y1 ? (u32)((y - (float)y0) * 256.f) : 0;
    if (!(fx | fy)) return cz_v3d_tex_pixel(tex, 0, x0, y0);
    const u32 p[4] = { cz_v3d_tex_pixel(tex, 0, x0, y0), cz_v3d_tex_pixel(tex, 0, x1, y0), cz_v3d_tex_pixel(tex, 0, x0, y1), cz_v3d_tex_pixel(tex, 0, x1, y1) };
    u32 out = 0;
    for (int i = 0; i < 32; i += 8) {
        const u32 up = (p[0] >> i & 255) * (256 - fx) + (p[1] >> i & 255) * fx, low = (p[2] >> i & 255) * (256 - fx) + (p[3] >> i & 255) * fx;
        out |= (up * (256 - fy) + low * fy + 32768) >> 16 << i;
    }
    return out;
    #undef INSIDE
}
#endif

#ifndef CZ_USER_LIB
static u32 to_byte(float f) { return (u32)((f > 0 ? f < 1 ? f : 1.f : 0) * 255.f + .5f); }
#endif

static inline tgl_cell_t stage_value(const sl_prog_t *p, const u32 *v, i32 id)
{
    return (tgl_cell_t){ .u = id < 0 ? p->k[~id] : v[id] };
}

/* One invocation uses the original scalar register numbers. A vertex may
 * leave several outputs alive and a discarded fragment must leave every
 * attachment unchanged. Neither goes through run16's byte-packed output. */
bool sl_eval_stage(const sl_prog_t *p, const sl_stage_t *stage, const sl_eval_t *args,
                   float result[4], float *vary_out, bool *discard)
{
    if (!p || !stage || !args || !result || (p->nv && !args->scratch) ||
        p->cost > SL_MAX_COST) return false;
    u32 *v = args->scratch;
    const unsigned lanes = stage->derivatives ? 3 : 1;
    if (lanes > 1 && !args->neighbors) return false;
    float coords[3][4], samples[3][4] = {{0}};
    for (unsigned j = 0; j < lanes; ++j) {
        const sl_eval_t *lane = j ? args->neighbors + j-1 : args;
        if (!lane->scratch && p->nv) return false;
        if (p->nv) memset(lane->scratch, 0, p->nv * sizeof(*v));
        coords[j][0] = lane->x;
        coords[j][1] = lane->y;
        coords[j][2] = lane->z;
        coords[j][3] = lane->w;
    }
    const u32 slots = stage->vertex ? stage->attr_slots : stage->vary_slots;
    i32 sampled = -1;
    u32 fuel = 2 * SL_MAX_COST;
    for (u32 pc = 0; pc < p->nraw; pc++) {
        if (!fuel--) return false;
        const sl_ins_t *s = &p->raw[pc];
        /* Helpers follow the covered lane through loops and branches.
         * Derivatives in non-uniform control flow are undefined in GLSL. */
        switch (s->op) {
        case SL_LOOP: case SL_ENDSKIP: case SL_NOP:
        case SL_ALPHA: case SL_COLOR:
            continue;
        case SL_ENDLOOP:
            if (stage_value(p, v, s->a).u) pc = (u32)s->b;
            continue;
        case SL_SKIP:
            if (!sl_cond(s->cc, stage_value(p, v, s->a).u)) pc = (u32)s->b;
            continue;
        default: break;
        }
        /* LOD is shared across the helper lanes of an implicit 3D lookup.
         * Array layer selection is discrete and contributes no gradient. */
        float implicit = 0;
        bool explicit_lod = pc && p->raw[pc-1].op == SL_LOD;
        bool volume = s->op == SL_CUBE && s->cc < SL_STAGE_UNITS &&
                      ((stage->volume_mask | stage->array_mask) & (1u << s->cc));
        if (volume && !explicit_lod && lanes > 1) {
            float rho2 = 0;
            for (unsigned axis = 0; axis < 2; ++axis) {
                const u32 *helper = args->neighbors[axis].scratch;
                float sum = 0;
                for (unsigned k = 0; k < 3; ++k) {
                    i32 id = k == 0 ? s->a : k == 1 ? s->b : s->c;
                    float scale = k < 2 ? args->size[s->cc][k] : args->depth[s->cc];
                    float delta = (stage_value(p, helper, id).f - stage_value(p, v, id).f) * scale;
                    sum += delta * delta;
                }
                if (sum > rho2) rho2 = sum;
            }
            implicit = rho2 > 0 ? .5f * log2f(rho2) : -1000;
        }
        for (unsigned j = 0; j < lanes; ++j) {
            const sl_eval_t *lane = j ? args->neighbors + j-1 : args;
            u32 *v = lane->scratch;
            float *rgba = samples[j];
            tgl_cell_t r;
            switch (s->op) {
            case SL_UNIF: {
                u32 id = (u32)s->a;
                if (stage->vertex && id >= p->uniforms) return false;
                if (stage->vertex || id < SL_MAX_UNIFORMS) {
                    r.u = lane->uniforms ? lane->uniforms[id] : 0;
                } else if (id >= SL_U_TEX && id < SL_U_TEX + 2 * SL_STAGE_UNITS) {
                    u32 size = lane->size[(id - SL_U_TEX) / 2][id & 1];
                    r.f = (float)(size ? size : 1);
                } else {
                    r.u = sl_input(id, NULL, 0, 0, NULL, lane->width, lane->height);
                }
                break;
            }
            case SL_VARY:
                if ((u32)s->a < 4) r.f = coords[j][s->a];
                else if (s->a == SL_POINT_COORD || s->a == SL_POINT_COORD + 1)
                    r.f = lane->point_coord[s->a - SL_POINT_COORD];
                else {
                    if (!lane->input || (u32)s->a - 4 >= slots) return false;
                    r.f = lane->input[s->a - 4];
                }
                break;
            case SL_DERIV: {
                if (lanes != 3) return false;
                float center = stage_value(p, args->scratch, s->a).f;
                float dx = (stage_value(p, args->neighbors[0].scratch, s->a).f - center) * args->step_x;
                float dy = (stage_value(p, args->neighbors[1].scratch, s->a).f - center) * args->step_y;
                r.f = s->cc == 0 ? dx : s->cc == 1 ? dy : (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                break;
            }
            case SL_SEL:
                r = stage_value(p, v, sl_cond(s->cc, stage_value(p, v, s->a).u) ? s->b : s->c);
                break;
            case SL_LOD:
                r = stage_value(p, v, s->a);
                break;
            case SL_CUBE: case SL_TEX: {
                if (s->cc >= stage->nsampler) return false;
                sampled = s->d;
                float x = stage_value(p, v, s->a).f, y = stage_value(p, v, s->b).f;
                if (explicit_lod || volume) {
                    if (!lane->sample_lod) return false;
                    float lod = explicit_lod ? stage_value(p, v, p->raw[pc-1].b).f : implicit;
                    float z = s->op == SL_CUBE ? stage_value(p, v, s->c).f : 0;
                    lane->sample_lod(lane->ctx, s->cc, x, y, z, lod, rgba);
                } else if (s->op == SL_CUBE) {
                    if (!lane->cube) return false;
                    lane->cube(lane->ctx, s->cc, x, y, stage_value(p, v, s->c).f, rgba);
                } else {
                    if (!lane->sample) return false;
                    lane->sample(lane->ctx, s->cc, x, y, rgba);
                }
                r.u = 0;
                break;
            }
            case SL_BYTE:
                if (s->a != sampled || s->cc >= 4) return false;
                r.f = rgba[s->cc];
                break;
            default: {
                const bool one = s->op == SL_MOV || s->op == SL_FTOI || s->op == SL_ITOF || s->op == SL_UTOF ||
                                 (s->op >= SL_RCP && s->op <= SL_LOG2);
                r.u = sl_alu(s->op, stage_value(p, v, s->a).u, one ? 0 : stage_value(p, v, s->b).u);
                break;
            }
            }
            v[s->d] = r.u;
        }
    }
    for (u32 i = 0; i < 4; i++) result[i] = stage_value(p, v, stage->position[i]).f;
    if (stage->vertex && vary_out)
        for (u32 i = 0; i < stage->vary_slots; i++)
            vary_out[i] = stage_value(p, v, stage->outputs[i]).f;
    if (!stage->vertex && vary_out)
        for (u32 i = 1; i < 4; ++i) if (stage->color_mask & (1u << i))
            for (u32 j = 0; j < 4; ++j)
                vary_out[4*i+j] = stage_value(p, v, stage->outputs[4*i+j]).f;
    if (stage->vertex && args->point_size)
        *args->point_size = stage_value(p, v, stage->point_size).f;
    if (discard) *discard = !stage->vertex && stage_value(p, v, stage->discard).u != 0;
    return true;
}

/* ELF programs evaluate individual linked stages with their own sampler.
 * The sketch preview below uses kernel workers and V3D texture handles. */
#ifndef CZ_USER_LIB
typedef union { float f[16]; u32 u[16]; } lanes_t;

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
        case SL_TEX: {
            const lanes_t *a = SRC(s->a), *b = SRC(s->b);
            const int tex = bind ? bind->tex[s->cc] : 0;
            const bool linear = bind && bind->linear[s->cc];
            u32 w, h;
            cz_v3d_tex_size(tex, 0, &w, &h);
            EACH d->u[l] = lookup(tex, w, h, linear, a->f[l], b->f[l]);
            break;
        }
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
            const bool one = s->op == SL_MOV || s->op == SL_FTOI || s->op == SL_ITOF || s->op == SL_UTOF || (s->op >= SL_RCP && s->op <= SL_LOG2);
            const lanes_t *a = SRC(s->a), *b = one ? a : SRC(s->b);
            EACH d->u[l] = sl_alu(s->op, a->u[l], b->u[l]);
        }
        }
    }
}

static void shade_row(const sl_prog_t *p, lanes_t *v, const u32 *in, const sl_bind_t *bind,
                      int target, u16 *px, int w, int h, int step, int y)
{
    const lanes_t *k = v + p->nv;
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
}

static void init_lanes(const sl_prog_t *p, lanes_t *v)
{
    lanes_t *k = v + p->nv;
    memset(v, 0, p->nv * sizeof(*v));
    for (u32 i = 0; i < p->nk; i++) EACH k[i].u[l] = p->k[i];
}

static bool draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int target, u16 *px, int w, int h, int step)
{
    lanes_t *v = cz_malloc((size_t)(p->nv + p->nk) * sizeof(*v));
    if (!v) return false;
    init_lanes(p, v);
    u32 in[SL_MAX_INPUTS];
    sl_inputs(p, u, t, frame, bind, w, h, in);
    for (int y = 0; y < h; y += step) {
        shade_row(p, v, in, bind, target, px, w, h, step, y);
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

#if !__STDC_HOSTED__ && !defined(CZ_SELFTEST_TGL)
/* Native filters only. No GL context, heap, yield or I/O inside a unit.
 * The texture functions here are pure tiled RAM accesses. Inputs remain
 * immutable throughout the job, and no two units store the same texel. */
typedef struct {
    const sl_prog_t *p;
    const sl_bind_t *bind;
    lanes_t *lanes;
    u16 *px;
    int target, w, h;
    u32 in[SL_MAX_INPUTS];
} preview_job_t;

static void preview_row(void *ctx, int y, int core)
{
    preview_job_t *j = ctx;
    lanes_t *v = j->lanes + core * (j->p->nv + j->p->nk);
    shade_row(j->p, v, j->in, j->bind, j->target, j->px, j->w, j->h, 1, y);
}
#endif

bool sl_filter_preview(const sl_prog_t *p, const u32 *u, float t, u32 frame,
                       const sl_bind_t *bind, int target, u16 *px, int w, int h, void **workspace)
{
#if !__STDC_HOSTED__ && !defined(CZ_SELFTEST_TGL)
    /* Keep the reference path for large programs and tiny previews. */
    if (p->nv + p->nk <= 1024 && h >= 16 && w >= 32 && p->cost <= 1200) {
        const size_t per_core = p->nv + p->nk;
        if (!*workspace) {
            lanes_t *lanes = cz_malloc(per_core * CZ_MAX_CORES * sizeof(*lanes));
            if (lanes) {
                for (int i = 0; i < CZ_MAX_CORES; i++) init_lanes(p, lanes + i * per_core);
                *workspace = lanes;
            }
        }
        if (*workspace) {
            preview_job_t job = { p, bind, *workspace, px, target, w, h, {0} };
            sl_inputs(p, u, t, frame, bind, w, h, job.in);
            cz_parallel_for(h, preview_row, &job);
            return true;
        }
    }
#else
    (void)workspace;
#endif
    return draw(p, u, t, frame, bind, target, px, w, h, 1);
}
#endif
