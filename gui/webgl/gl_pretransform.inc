/* Recognise a straight-line Lambert vertex stage by its live scalar IR,
 * independent of names and dead declarations. A declaration only suggests
 * a slot. Prove every output expression, including the accumulation order,
 * before replacing any computation. */

#include <cz/smp.h>

enum { PRE_MISSING = -1000000 };

static int pre_op(const sl_prog_t *p, int op, int a, int b)
{
    if (a == PRE_MISSING || b == PRE_MISSING) return PRE_MISSING;
    if (op == SL_FMUL || op == SL_FADD || op == SL_FMIN || op == SL_FMAX) {
        if (a < 0 || (b >= 0 && b < a)) { int tmp = a; a = b; b = tmp; }
    }
    for (unsigned i = 0; i < p->nraw; ++i) {
        const sl_ins_t *v = &p->raw[i];
        if (v->op == op && v->a == a && v->b == b) return v->d;
    }
    return PRE_MISSING;
}

static int pre_const(const sl_prog_t *p, float f)
{
    u32 bits;
    memcpy(&bits, &f, sizeof(bits));
    for (unsigned i = 0; i < p->nk; ++i)
        if (p->k[i] == bits) return ~(int)i;
    return PRE_MISSING;
}

/* The fourth component of vec4(position,1) folds into an addition. */
static int pre_dot(const sl_prog_t *p, const int *x, int base, int stride, int n)
{
    int sum = PRE_MISSING;
    for (int j = 0; j < n; ++j) {
        int y = base < 0 ? x[j] : pre_op(p, SL_UNIF, base + j*stride, 0);
        int term = pre_op(p, SL_FMUL, x[j], y);
        sum = j ? pre_op(p, SL_FADD, sum, term) : term;
    }
    return sum;
}

static bool pre_match(const sg_binary *b, pre_layout *q)
{
    const sl_stage_t *s = &b->vs.stage->layout;
    const sl_prog_t *p = b->vs.stage->program;
    if (!p || !p->raw || s->nblock || s->vary_slots != 3 ||
        s->attr_slots < 6 || s->attr_slots > 8 || p->nraw > 256 ||
        p->nv > 512 || p->uniforms > SL_VERTEX_UNIFORMS) return false;
    /* No loop-carried values or redefinitions. */
    bool defined[512] = {false};
    for (unsigned i = 0; i < p->nraw; ++i) {
        const sl_ins_t *v = &p->raw[i];
        if (v->op == SL_ALPHA || v->op == SL_COLOR) continue;
        if ((unsigned)v->d >= p->nv || defined[v->d]) return false;
        defined[v->d] = true;
    }
    unsigned attributes = 0, matrices = 0, arrays = 0;
    bool rotation = false, ambient = false;
    for (unsigned i = 0; i < s->nattr; ++i) {
        const sl_field_t *a = &s->attr[i];
        if (a->type != GL_FLOAT_VEC3 || pre_op(p, SL_VARY, 4+a->offset, 0) == PRE_MISSING) continue;
        if (attributes++) q->normal = a->offset;
        else q->pos = a->offset;
    }
    for (unsigned i = 0; i < s->nuniform; ++i) {
        const sl_field_t *u = &s->uniform[i];
        unsigned off = u->offset;
        if (pre_op(p, SL_UNIF, off, 0) == PRE_MISSING) continue;
        if (u->type == GL_FLOAT_MAT4) {
            if (matrices++) q->projection = off;
            else q->model = off;
        } else if (u->type == GL_FLOAT_MAT3) {
            q->rotation = off;
            rotation = true;
        } else if (u->type == GL_FLOAT_VEC3 && u->is_array) {
            if (arrays++) {
                if (u->count != q->lights) return false;
                q->direction = off;
            } else {
                q->lights = u->count;
                q->colour = off;
            }
        } else if (u->type == GL_FLOAT_VEC3) {
            q->ambient = off;
            ambient = true;
        }
    }
    if (attributes != 2 || matrices != 2 || arrays != 2 || !ambient || !rotation ||
        !q->lights || q->lights > 4) return false;
    int pos[3], normal[3], view[4], n[3];
    for (int i = 0; i < 3; ++i) {
        pos[i] = pre_op(p, SL_VARY, 4 + q->pos + i, 0);
        normal[i] = pre_op(p, SL_VARY, 4 + q->normal + i, 0);
    }
    for (int i = 0; i < 4; ++i)
        view[i] = pre_op(p, SL_FADD, pre_dot(p, pos, q->model+i, 4, 3),
                         pre_op(p, SL_UNIF, q->model+12+i, 0));
    for (int i = 0; i < 4; ++i)
        if (pre_dot(p, view, q->projection+i, 4, 4) != s->position[i]) return false;
    for (int i = 0; i < 3; ++i) n[i] = pre_dot(p, normal, q->rotation+i, 3, 3);
    int len = pre_op(p, SL_FMAX, pre_dot(p, n, -1, 0, 3), pre_const(p, 1e-20f));
    int inv = pre_op(p, SL_RSQ, len, 0);
    for (int i = 0; i < 3; ++i) n[i] = pre_op(p, SL_FMUL, n[i], inv);
    int rgb[3] = {0};
    for (unsigned j = 0; j < q->lights; ++j) {
        int dot = pre_dot(p, n, q->direction+3*j, 1, 3);
        int sat = pre_op(p, SL_FMIN, pre_op(p, SL_FMAX, dot, pre_const(p, 0)), pre_const(p, 1));
        for (int i = 0; i < 3; ++i) {
            int l = pre_op(p, SL_FMUL, pre_op(p, SL_UNIF, q->colour+3*j+i, 0), sat);
            rgb[i] = j ? pre_op(p, SL_FADD, rgb[i], l) : l;
        }
    }
    for (int i = 0; i < 3; ++i)
        if (pre_op(p, SL_FADD, rgb[i], pre_op(p, SL_UNIF, q->ambient+i, 0)) != s->outputs[i])
            return false;
    return true;
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif
typedef float pre_vec __attribute__((vector_size(16)));

static inline pre_vec pre_load(const u32 *words, unsigned n)
{
    pre_vec r = {0};
    __builtin_memcpy(&r, words, n*sizeof(float));
    return r;
}

static inline float pre_dot3(pre_vec x, pre_vec y)
{
    pre_vec xy = x*y;
    return (xy[0] + xy[1]) + xy[2];
}

typedef struct {
    const cz_v3d_linked_draw_t *draw;
    float *out;
    pre_layout layout;
    unsigned stride;
    unsigned base[CZ_MAX_CORES + 1], first[CZ_MAX_CORES + 1];
} pre_work;

/* Workers own disjoint ranges. Only the immutable source stream and
 * uniform snapshots are read across cores. Keep the two matrix products
 * separate to preserve rounding at shared triangle edges. */
static void pre_group(void *arg, int group, int core)
{
    (void)core;
    const pre_work *work = arg;
    const cz_v3d_linked_draw_t *d = work->draw;
    const pre_layout q = work->layout;
    unsigned stride = work->stride, cursor = work->base[group];
    float *out = work->out + 8u * cursor;
    for (unsigned r = work->first[group]; r < work->first[group+1]; ++r) {
        const cz_v3d_linked_range_t *run = &d->ranges[r];
        const u32 *u = run->vertex_uniforms;
        unsigned count = run->count;
        pre_vec m[4], p[4], rot[3], colour[4], dir[4];
        for (int k = 0; k < 4; ++k) {
            m[k] = pre_load(u + q.model + 4*k, 4);
            p[k] = pre_load(u + q.projection + 4*k, 4);
        }
        for (int k = 0; k < 3; ++k) rot[k] = pre_load(u + q.rotation + 3*k, 3);
        for (unsigned j = 0; j < q.lights; ++j) {
            colour[j] = pre_load(u + q.colour + 3*j, 3);
            dir[j] = pre_load(u + q.direction + 3*j, 3);
        }
        pre_vec ambient = pre_load(u + q.ambient, 3), light = {0};
        /* Adjacent flat faces normally reuse the same normal. Its lighting
         * is valid only while the current uniform range remains active. */
        float last[3] = {0};
        for (unsigned i = 0; i < count; ++i, ++cursor) {
            const float *src = d->vertices + (size_t)cursor * (stride/sizeof(float));
            const float *x = src + q.pos, *a = src + q.normal;
            pre_vec v = m[0]*x[0] + m[1]*x[1] + m[2]*x[2] + m[3];
            pre_vec clip = p[0]*v[0] + p[1]*v[1] + p[2]*v[2] + p[3]*v[3];
            if (!i || last[0] != a[0] || last[1] != a[1] || last[2] != a[2]) {
                pre_vec n = rot[0]*a[0] + rot[1]*a[1] + rot[2]*a[2];
                float len = pre_dot3(n,n);
                n *= 1.f / __builtin_sqrtf(len < 1e-20f ? 1e-20f : len);
                for (unsigned j = 0; j < q.lights; ++j) {
                    float dot = pre_dot3(n, dir[j]);
                    pre_vec lit = colour[j] * (dot < 0.f ? 0.f : dot > 1.f ? 1.f : dot);
                    light = j ? light + lit : lit;
                }
                light += ambient;
                __builtin_memcpy(last, a, sizeof(last));
            }
            __builtin_memcpy(out, &clip, sizeof(clip));
            __builtin_memcpy(out+4, &light, sizeof(light));
            out += 8;
        }
    }
}

static bool gl_pretransform(sg_binary *b, const cz_v3d_linked_draw_t *d, float *out)
{
    if (!d->ranges || !d->range_count || d->indices || d->instance || d->line_width || d->program->sprites ||
        d->program->vary != 3 || !d->vertices || !out) return false;
    /* Program IR and layout are immutable until relink. Cache misses too. */
    if (!b->pre_checked) {
        b->pre_match = pre_match(b, &b->pre);
        b->pre_checked = true;
    }
    if (!b->pre_match) return false;
    const pre_layout q = b->pre;
    unsigned stride = d->vertex_stride ? d->vertex_stride : 32;
    if (stride % sizeof(float) || stride < sizeof(float)*b->vs.stage->layout.attr_slots) return false;
    pre_work work = {.draw=d, .out=out, .layout=q, .stride=stride};
    unsigned cursor = 0, groups = 1;
    unsigned target = d->count >= 2048 ? CZ_MAX_CORES : d->count >= 1024 ? 2 : 1;
    for (unsigned r = 0; r < d->range_count; ++r) {
        const cz_v3d_linked_range_t *run = &d->ranges[r];
        if (!run->vertex_uniforms || !run->count || run->count > d->count - cursor) return false;
        if (groups < target && cursor >= d->count * groups / target) {
            work.first[groups] = r;
            work.base[groups++] = cursor;
        }
        cursor += run->count;
    }
    if (cursor != d->count) return false;
    work.first[groups] = d->range_count;
    if (groups == 1) pre_group(&work, 0, 0);
    else cz_parallel_for(groups, pre_group, &work);
    return true;
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif
