/* EL0 supplies scalar attributes, uniforms and source text. Only the
 * kernel selects executable instructions, buffers and bus addresses.
 * Unsupported state continues through the private CPU implementation. */
#ifdef CZ_USER_LIB
extern int cz__gl_elf_submit(u32 *, const char *, const cz_v3d_linked_draw_t *, bool);
#else
#include "gl_project.inc"
#include "gl_project_guard.inc"
#include <cz/smp.h>
#include <cz/services.h>
#include "gl_project_jobs.inc"
/* CPU-readable and GPU-readable indices, charged to the owning context.
 * Cache entries are hints. Never assume a client kept memory unchanged
 * between calls, even when both pointer and index are identical. */
/* XY fits in signed shorts after the projection range check. Keep
 * the common-plane mask alongside the ID in the same 16-byte slot. */
struct projected_ref { i16 x, y; u16 id, outside; };
struct layer_compact {
    /* High 48 bits are the raw XYZ, low 16 bits a one-based vertex ID. */
    struct layer_hit { u64 xyz_id, rg; u32 blue; } hit[128];
    unsigned vertices, run, base;
    /* A slot owns a snapshot of exactly one short XYZ and its transform
     * generation. The ID addresses an immutable record in layer_stream. */
    struct projected_point {
        u64 key;
        struct projected_ref ref;
    } projected[128];
    layer_projection projection;
    unsigned epoch;
    bool matched, valid;
    struct project_queue *jobs;
    unsigned limit;
    u16 indices[];
};
#endif

static bool elf_submit_stream(cz_gl_ctx_t *c, sg_binary *b, const float *stream,
                              unsigned stride, unsigned count)
{
    u8 faces = 3;
    if (c->cull_back) {
        if (c->cull == GL_FRONT_AND_BACK) return true;
        faces = (c->cull == GL_BACK) == (c->front == GL_CCW) ? 1 : 2;
    }
    cz_v3d_linked_draw_t d = {
        .program = b->native, .vertex_uniform_count = b->vs.stage->program->uniforms,
        .vertex_uniforms = b->values[0], .fragment_uniforms = b->values[1],
        .vertices = stream, .vertex_stride = stride, .count = count,
        .width = c->w, .height = c->h, .out = c->out, .clear = c->background,
        .faces = faces, .retain = !c->solid
    };
    /* Keep the original shader, but factor the viewport centre out of
     * its proven ortho transform. Only the private FIFO copy changes. */
    u32 matrix[16];
    if (stream == c->layer_stream && c->batch_pixels) {
        memcpy(matrix, b->values[0], sizeof(matrix));
        float sx = 1.f/(8*c->w), sy = -1.f/(8*c->h);
        memcpy(matrix, &sx, 4);
        memcpy(matrix+5, &sy, 4);
        matrix[12] = matrix[13] = 0;
        d.vertex_uniforms = matrix;
    }
    if (c->scissor && !cz_v3d_linked_scissor(&d, c->box)) return true;
    submitting = c;
#ifdef CZ_USER_LIB
    int rc = cz__gl_elf_submit(&b->handle, b->linked_sources, &d, c->layer);
    if (rc == -CZ_ENOSYS) b->unsupported = true;
#else
    if (c->runs && c->runs->n) {
        d.ranges = c->runs->range;
        d.range_count = c->runs->n;
    }
    if (c->compact && c->compact->vertices && c->compact->vertices < count) {
        d.indices = c->compact->indices;
        d.vertex_count = c->compact->vertices;
    }
    int rc = cz_v3d_submit_linked(&d);
#endif
    submitting = NULL;
    cz_waitq_wake_all(&frame_events);
    if (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM || rc == -CZ_EBUSY || rc == -CZ_ENODEV)
        return false;
    if (rc) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return true;
    }
#ifndef CZ_USER_LIB
    if (d.indices) {
        c->native.indexed_elements += count;
        c->native.indexed_vertices += d.vertex_count;
    }
    if (d.range_count || d.indices) damage_full(c);
    else
#endif
        damage_stream(c, b, stream, count, stride);
    c->pending_clear = c->solid = false;
    c->submitted += count / 3;
    c->native.draws += c->batch_calls;
    ++c->native.submits;
    if (stream != c->layer_stream) c->native.direct += c->batch_calls;
    return true;
}

/* The entry points may release client memory and change generic attributes
 * immediately. Even a late refusal at link time must replay the snapshot,
 * never the VAO or index address that supplied it. */
static bool elf_flush_gather(cz_gl_ctx_t *c, unsigned count)
{
    unsigned stride = c->batch_stride;
    c->batch_stride = 0;
#ifndef CZ_USER_LIB
    if (c->batch_projected) {
        c->batch_projected = false;
        if (c->lost || c->failure) return false;
        /* Same private program as layer_submit, retaining the index list.
         * Never feed these XY records to the client's XYZ replay path. */
        sg_binary *layer = c->layer_private;
        float scale[] = { 2.f/(16*c->w), 2.f/(16*c->h) };
        memcpy(layer->values[0], scale, sizeof scale);
        if (submitting || (frame_owner && frame_owner != c) ||
            !elf_submit_stream(c, layer, c->layer_stream, LAYER_WORDS*sizeof(float), count)) {
            c->failure = -CZ_EIO;
            gl_error(GL_INVALID_OPERATION);
            return false;
        }
        if (!c->failure) {
            c->native.projected_triangles += count / 3;
            c->native.reuse_hits += count - c->compact->vertices;
            c->native.reuse_checks += c->compact->vertices;
        }
        return !c->failure;
    }
#endif
    sg_binary *b = sg_current();
    if (c->lost || c->failure || !b) return false;
    if (!c->nverts && !submitting && (!frame_owner || frame_owner == c) &&
        elf_submit_stream(c, b, c->layer_stream, stride, count))
        return !c->failure;
    c->native.scalar_draws += c->batch_calls;
    bool inside = c->in_begin;
    if (!inside) glBegin(GL_TRIANGLES);
    if (!c->in_begin) return false;
#ifndef CZ_USER_LIB
    /* On a driver refusal retain the captured attributes and uniforms.
     * The caller may already have recycled all client-side storage. */
    u32 *vs = b->values[0], *fs = b->values[1];
    unsigned ri = 0, end = 0;
#endif
    const float *v = c->layer_stream;
    for (unsigned i = 0; i < count && !c->failure; ++i, v += stride / sizeof(float)) {
#ifndef CZ_USER_LIB
        if (i == end && c->runs && ri < c->runs->n) {
            const cz_v3d_linked_range_t *range = &c->runs->range[ri++];
            b->values[0] = (u32 *)range->vertex_uniforms;
            b->values[1] = (u32 *)range->fragment_uniforms;
            end += range->count;
        }
        if (c->compact && c->compact->vertices)
            v = c->layer_stream + c->compact->indices[i] * 6;
#endif
        float restored[5];
        const float *input = v;
        if (c->batch_pixels) {
            memcpy(restored, v, sizeof(restored));
            for (int j = 0; j < 2; ++j)
                restored[j] = (roundf(v[j]) + c->layer_center[j]) * .0625f;
            input = restored;
        }
        if (!shader_input_vertex(b, input)) {
            c->failure = -CZ_EINVAL;
            gl_error(GL_INVALID_OPERATION);
        }
    }
#ifndef CZ_USER_LIB
    b->values[0] = vs;
    b->values[1] = fs;
#endif
    if (!inside) glEnd();
    return !c->failure;
}

/* Layout proof for two- or three-component positions plus a constant RGB
 * attribute. Locations and packed offsets must both agree. No assumptions
 * about the meaning of the shader, its uniforms or the input coordinates. */
static bool elf_position_layout(const sg_binary *b, int size)
{
    unsigned mask = 0;
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        const sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        if (s->location == 0 && s->type == size && s->result == 1) mask |= 1;
        else if (s->location == 1 && s->type == 3 && s->result == size + 1) mask |= 2;
        else return false;
    }
    return mask == 3;
}

/* C: reject repeated XY pairs in the integer pixel layer. Distinct
 * collinear points go through clipping and coverage just like float
 * arrays. Equal input pairs remain equal even after FP32 conversion.
 * The common-plane tests compare against exactly representable edges. */
static inline bool pixel_triangle_reject(const cz_gl_ctx_t *c, int top, layer_point a,
                                         layer_point b, layer_point d)
{
    _Static_assert(sizeof(layer_point) == sizeof(u64), "two packed GL_INT coordinates");
    u64 p, q, r;
    __builtin_memcpy(&p, &a, sizeof p);
    __builtin_memcpy(&q, &b, sizeof q);
    __builtin_memcpy(&r, &d, sizeof r);
    int bottom = top + c->h;
    return p == q || p == r || q == r ||
           (a.x < 0 && b.x < 0 && d.x < 0) ||
           (a.x >= c->w && b.x >= c->w && d.x >= c->w) ||
           (a.y < top && b.y < top && d.y < top) ||
           (a.y >= bottom && b.y >= bottom && d.y >= bottom);
}

/* Round before the orthographic multiply. In particular a half-step
 * near an edge can move to the other side of the tie in clip space. */
static inline void pixel_snap(float *xy, const cz_gl_ctx_t *c)
{
#if defined(__aarch64__) && defined(__ARM_NEON)
    float32x2_t offset = {0, (float)c->layer_top};
    float32x2_t local = vsub_f32(vld1_f32(xy), offset);
    float32x2_t centre = {(float)c->w*8, (float)c->h*8};
    float32x2_t v = vsub_f32(vrnda_f32(vmul_n_f32(local,16)), centre);
    vst1_f32(xy, vadd_f32(v, vbsl_f32(vcltz_f32(v),vdup_n_f32(-.25f),vdup_n_f32(.25f))));
#else
    for (int j = 0; j < 2; ++j) {
        float v = roundf(xy[j]*16.f) - c->layer_center[j];
        xy[j] = v + (v < 0 ? -.25f : .25f);
    }
#endif
}

static bool xyz_layout(const cz_gl_ctx_t *c)
{
    const gl_array_source_t *s = &c->arrays.attrib[0];
    return s->enabled && !s->divisor &&
        s->components == 3 && s->type == GL_SHORT && s->stride == 6 && !s->normalized &&
        !c->arrays.attrib[1].enabled;
}

static bool xyz_client(const cz_gl_ctx_t *c)
{
    const gl_array_source_t *s = &c->arrays.attrib[0];
    return xyz_layout(c) && !s->buffer && s->pointer &&
        s->pointer <= (uintptr_t)-1 - 65536u * 6u;
}

#ifndef CZ_USER_LIB
/* Keep the element count for uniform boundaries, statistics and replay.
 * Each run gets a disjoint interval of vertex IDs, including when a
 * shader uses identical positions with a different transform. */
static inline struct projected_ref projected_at(struct layer_compact *p, const u8 *src, const u8 *at, bool exact)
{
    u16 index;
    u32 xy;
    i16 z;
    __builtin_memcpy(&index, at, 2);
    __builtin_memcpy(&xy, src + 6*index, 4);
    __builtin_memcpy(&z, src + 6*index + 4, 2);
    struct projected_point *slot = &p->projected[index % CZ_ARRAY_SIZE(p->projected)];
    u64 key = ((u64)(u16)z << 48) | ((u64)xy << 16) | p->epoch;
    if (slot->key != key) {
        const layer_projection *t = &p->projection;
        i16 x = (i16)xy, y = (i16)(xy >> 16);
        layer_point xy_out;
        /* Identity rotation is exact for all accepted integer offsets. */
        if (t->sn == 0 && t->co == 16384)
            xy_out = layer_project_pixel(t, x + t->ox, y + t->oy, z);
        else
            xy_out = exact ? layer_project_exact(t, x, y, z) : layer_project(t, x, y, z);
        /* Valid coordinates are bounded by the viewport centre +/- 2047.
         * Never cache the out-of-range sentinel in a narrowed coordinate. */
        if (xy_out.x == -2147483647 - 1) return (struct projected_ref){.outside = 16};
        unsigned mask = (xy_out.x < 0) | ((xy_out.x >= 2*t->cx) << 1) |
                        ((xy_out.y < 0) << 2) | ((xy_out.y >= 2*t->cy) << 3);
        slot->key = key;
        slot->ref = (struct projected_ref){xy_out.x, xy_out.y, 0, mask};
    }
    return slot->ref;
}

static inline void projection_update(cz_gl_ctx_t *c, struct layer_compact *p)
{
    if (c->projection_dirty) {
        c->projection_dirty = false;
        if (++p->epoch > 65535) {
            memset(p->projected, 0, sizeof p->projected);
            p->epoch = 1;
        }
        p->valid = layer_projection_set(&p->projection, sg_bound_binary(c));
        p->projection.cx = c->w / 2;
        p->projection.cy = c->h / 2;
    }
}

static inline bool project_triangle(cz_gl_ctx_t *c, struct layer_compact *p,
                                    const u8 *src, const u8 *indices, bool exact,
                                    struct projected_ref v[3])
{
    projection_update(c, p);
    if (!p->valid) return false;
    v[0] = projected_at(p, src, indices, exact);
    v[1] = projected_at(p, src, indices + 2, exact);
    v[2] = projected_at(p, src, indices + 4, exact);
    return !((v[0].outside | v[1].outside | v[2].outside) & 16u);
}

static inline bool projected_outside(const struct projected_ref v[3])
{
    u32 x, y, z;
    __builtin_memcpy(&x, v, 4);
    __builtin_memcpy(&y, v+1, 4);
    __builtin_memcpy(&z, v+2, 4);
    return x == y || y == z || x == z ||
           (v[0].outside & v[1].outside & v[2].outside);
}

/* Workers produce private streams. Join only in draw order, translating
 * local indices into the layer prefix without reading back its vertices. */
static void project_drain(cz_gl_ctx_t *c)
{
    struct layer_compact *p = c->compact;
    struct project_queue *q = p->jobs;
    if (!q || !q->count) return;
    q->first_stream = c->layer_stream + p->vertices*LAYER_WORDS;
    if (project_busy(&q->load, cz_time_us(), q->count))
        cz_pm_request_boost(180);
    project_run(q);
    unsigned n = p->vertices, accepted = 0;
    u16 *out = p->indices + c->batch_count;
    for (unsigned i = 0; i*q->span < q->count; ++i) {
        const struct project_block *block = &q->blocks[i];
        if (!block->count) continue;
        if (i)
            memcpy(c->layer_stream + n*LAYER_WORDS, block->stream,
                   block->vertices * LAYER_WORDS * sizeof(float));
        unsigned j = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
        for (; j+8 <= block->count; j+=8)
            vst1q_u16(out+j, vaddq_u16(vld1q_u16(block->indices+j), vdupq_n_u16(n)));
#endif
        for (; j < block->count; ++j) out[j] = n + block->indices[j];
        out += block->count;
        accepted += block->count / 3;
        n += block->vertices;
    }
    c->native.rejected_triangles += q->count - accepted;
    c->submitted += q->count - accepted;
    c->batch_count += 3*accepted;
    c->batch_calls += accepted;
    p->vertices = p->base = n;
    q->count = 0;
}

/* Once projected, vertex identity depends only on screen XY and RGB.
 * Keep the viewport centre out of the lookup. On a miss, apply the same
 * quarter-subpixel bias as layer_pack before conversion to float. */
static __attribute__((noinline)) bool append_projected_slow(cz_gl_ctx_t *c, const u8 *indices)
{
    struct layer_compact *p = c->compact;
    if (c->batch_count + 3 > p->limit ||
        p->vertices + 3 > c->layer_capacity) return false;
    const gl_array_source_t *attr = &c->arrays.attrib[0];
    const u8 *src = (const u8 *)attr->pointer;
    if (attr->buffer) {
        /* A new draw can reference a different part of the VBO. Check
         * storage, mapping and range before reading any of its vertices. */
        u16 ids[3];
        __builtin_memcpy(ids, indices, sizeof ids);
        unsigned last = CZ_MAX(ids[0], CZ_MAX(ids[1], ids[2]));
        src = arrays_address(attr->buffer, attr->pointer, 6, 0, (last + 1u) * 6u);
        if (!src) return false;
    }
    if (p->jobs && c->batch_count) {
        struct project_queue *q = p->jobs;
        unsigned need = 3*(q->count+1);
        if (q->count == PROJECT_LIMIT || c->batch_count + need > p->limit ||
            p->vertices + need > c->layer_capacity) {
            project_drain(c);
            if (c->batch_count + 3 > p->limit ||
                p->vertices + 3 > c->layer_capacity) return false;
        }
        if (!q->count)
            q->room = CZ_MIN(p->limit - c->batch_count, c->layer_capacity - p->vertices) / 3;
        bool changed = c->projection_dirty;
        projection_update(c, p);
        if (p->valid && project_push(q, &p->projection, src, indices, c->arrays.current[1], changed, c->pending_rgb))
            return true;
        project_drain(c);
    }
    struct projected_ref v[3];
    if (!project_triangle(c, p, src, indices, true, v)) return false;
    if (c->batch_count && projected_outside(v)) {
        ++c->submitted;
        ++c->native.rejected_triangles;
        return true;
    }
    u64 rg;
    u32 blue;
    resolve_rgb(c);
    __builtin_memcpy(&rg, c->arrays.current[1], 8);
    __builtin_memcpy(&blue, c->arrays.current[1]+2, 4);
    unsigned n = p->vertices;
    u16 *out = p->indices + c->batch_count;
    float *dst = c->layer_stream + n*LAYER_WORDS;
#if defined(__aarch64__) && defined(__ARM_NEON)
    int32x2_t centre = { p->projection.cx, p->projection.cy };
#endif
    /* IDs increase monotonically. Everything above base was emitted
     * with the current RGB. A colour change closes the interval without
     * clearing the position table or changing previous vertices. */
    if (!n || ((p->hit[0].rg ^ rg) | (p->hit[0].blue ^ blue))) {
        p->base = n;
        p->hit[0].rg = rg;
        p->hit[0].blue = blue;
    }
    unsigned base = p->base;
    /* There are exactly three references. Keep the output cursor still
     * on a hit and let each slot use fixed offsets into the snapshots. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 3
#endif
    for (unsigned i = 0; i < 3; ++i) {
        if (v[i].id > base) {
            out[i] = v[i].id - 1;
            continue;
        }
#if defined(__aarch64__) && defined(__ARM_NEON)
        /* Widen XY together, avoiding scalar halfword loads and lane
         * moves. The high lanes (ID and clip mask) are discarded. */
        int16x4_t ref;
        __builtin_memcpy(&ref, &v[i], sizeof ref);
        int32x2_t point = vget_low_s32(vmovl_s16(ref));
        int32x2_t delta = vsub_s32(point, centre);
        int32x2_t bias = vorr_s32(vshr_n_s32(delta, 31), vdup_n_s32(1));
        vst1_f32(dst, vcvt_n_f32_s32(vadd_s32(vshl_n_s32(delta, 6), bias), 2));
#else
        int x = v[i].x - p->projection.cx, y = v[i].y - p->projection.cy;
        dst[0] = x*16.f + (x < 0 ? -.25f : .25f);
        dst[1] = y*16.f + (y < 0 ? -.25f : .25f);
#endif
        __builtin_memcpy(dst+2, &rg, 8);
        __builtin_memcpy(dst+4, &blue, 4);
        dst += LAYER_WORDS;
        out[i] = n++;
        /* The last reference to a slot necessarily owns its key. If
         * two indices collide, the later key change also cleared its ID
         * before this loop, so the later store always wins. */
        p->projected[indices[2*i] % CZ_ARRAY_SIZE(p->projected)].ref.id = n;
    }
    p->vertices = n;
    c->batch_count += 3;
    ++c->batch_calls;
    return true;
}

/* A queued prefix already reserved worst-case space for all three
 * vertices of every remaining face. Do not cross a transform change or
 * a VBO range check on this path. */
static inline bool queue_projected(cz_gl_ctx_t *c, const u8 *indices)
{
    struct project_queue *q = c->compact->jobs;
    if (q && q->count && q->count < q->room && !c->projection_dirty &&
        !c->arrays.attrib[0].buffer) {
        if (project_push(q, &c->compact->projection,
                         (const u8 *)c->arrays.attrib[0].pointer, indices,
                         c->arrays.current[1], false, c->pending_rgb)) return true;
    }
    return false;
}

static bool append_projected(cz_gl_ctx_t *c, const u8 *indices)
{
    return queue_projected(c, indices) || append_projected_slow(c, indices);
}

static __attribute__((noinline)) void draw_projected_retry(cz_gl_ctx_t *c, const u8 *indices)
{
    if (!append_projected_slow(c, indices))
        elements_general(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
}

/* Tail-call both paths so a queued triangle need not preserve its
 * client pointer across the fallback or a worker join. */
static __attribute__((noinline)) void draw_projected_one(cz_gl_ctx_t *c, const u8 *indices)
{
    if (!queue_projected(c, indices))
        draw_projected_retry(c, indices);
}

static bool compact_append(cz_gl_ctx_t *c, const u8 *indices, unsigned count)
{
    struct layer_compact *p = c->compact;
    if (c->batch_count + count > p->limit ||
        (p->vertices + count) * 6 > c->layer_capacity * LAYER_WORDS) return false;
    unsigned run = c->runs ? c->runs->n : 0;
    if (run != p->run) {
        p->base = p->vertices;
        p->run = run;
    }
    const u8 *src = (const u8 *)c->arrays.attrib[0].pointer;
    struct projected_ref v[3];
    if (p->matched && count == 3 && c->batch_count &&
        project_triangle(c, p, src, indices, false, v) &&
        projected_outside(v)) {
        ++c->submitted;
        ++c->native.rejected_triangles;
        return true;
    }
    /* Take one bit-exact RGB snapshot per call. Keep it beside the
     * position to avoid a dependent read of an older stream vertex. */
    u64 rg;
    u32 blue;
    resolve_rgb(c);
    __builtin_memcpy(&rg, c->arrays.current[1], 8);
    __builtin_memcpy(&blue, c->arrays.current[1]+2, 4);
    unsigned base = p->base;
    float *stream = c->layer_stream;
    u16 *out = p->indices + c->batch_count;
    unsigned n = p->vertices;
    for (unsigned i = 0; i < count; ++i) {
        u16 index;
        u32 xy;
        i16 z;
        __builtin_memcpy(&index, indices + 2*i, 2);
        __builtin_memcpy(&xy, src + 6*index, 4);
        __builtin_memcpy(&z, src + 6*index + 4, 2);
        u64 xyz = ((u64)xy << 16) | ((u64)(u16)z << 48);
        struct layer_hit *slot = &p->hit[index % CZ_ARRAY_SIZE(p->hit)];
        unsigned id = (u16)slot->xyz_id;
        u64 diff = ((slot->xyz_id ^ xyz) >> 16) | (slot->rg ^ rg) | (slot->blue ^ blue);
        if (id > base && !diff) {
            out[i] = id - 1;
            continue;
        }
        float *dst = stream + n*6;
        dst[0] = (i16)xy;
        dst[1] = (i16)(xy >> 16);
        dst[2] = z;
        __builtin_memcpy(dst+3, &rg, 8);
        __builtin_memcpy(dst+5, &blue, 4);
        out[i] = n++;
        slot->xyz_id = xyz | n;
        slot->rg = rg;
        slot->blue = blue;
    }
    p->vertices = n;
    c->batch_count += count;
    ++c->batch_calls;
    return true;
}

/* Grow only between submissions. No cached ID survives compact_begin. */
static bool compact_reserve(cz_gl_ctx_t *c)
{
    if (c->compact) return true;
    unsigned limit = c->layer_capacity > LAYER_CAPACITY ? 32768 : 16384;
    for (;;) {
        size_t bytes = sizeof(*c->compact) + limit * sizeof(u16);
        c->compact = cz_malloc(bytes + sizeof(struct project_queue));
        if (c->compact) {
            c->compact->jobs = (struct project_queue *)((u8 *)c->compact + bytes);
            c->compact->jobs->count = 0;
            c->compact->jobs->load = (struct project_load){0};
        } else {
            c->compact = cz_malloc(bytes);
            if (c->compact) c->compact->jobs = NULL;
        }
        if (c->compact) {
            c->compact->vertices = 0;
            c->compact->limit = limit;
            return true;
        }
        if (limit == 16384) return false;
        limit = 16384;
    }
}

static bool compact_begin(cz_gl_ctx_t *c, const u8 *indices, unsigned count)
{
    if (!compact_reserve(c)) return false;
    if (c->compact->jobs) c->compact->jobs->count = 0;
    c->compact->matched = layer_projection_match(c, sg_current());
    if (c->compact->matched) {
        c->projection_dirty = true;
        c->compact->epoch = 65535;
    }
    c->compact->vertices = c->compact->run = c->compact->base = c->batch_calls = 0;
    c->batch_projected = count == 3 && c->compact->matched &&
        layer_rgb_ok(c, sg_current(), false) && append_projected(c, indices);
    if (!c->batch_projected) {
        if (c->arrays.attrib[0].buffer) return false;
        memset(c->compact->hit, 0, sizeof(c->compact->hit));
        /* Do not reuse exact samples in the conservative culling path. */
        c->projection_dirty = true;
        if (!compact_append(c, indices, count)) return false;
    }
    /* Logical input stride selects the XYZ append path. The submitted
     * stride is five words for a projected batch. */
    c->batch_stride = 6 * sizeof(float);
    c->batch_first = 1;
    c->batch_pixels = false;
    return true;
}
#endif

/* Subsequent small u16 draws append directly to the existing packed
 * stream. Validate pointer arithmetic even when indices are unaligned. */
static bool elf_append_xyz(cz_gl_ctx_t *c, const u8 *indices, unsigned count)
{
    if (!c->batch_first) return false;
#ifndef CZ_USER_LIB
    if (c->batch_projected) {
        if (count != 3 || !xyz_layout(c) ||
            (!c->arrays.attrib[0].buffer && !xyz_client(c)) ||
            !append_projected(c, indices)) return false;
        c->batch_xyz = true;
        return true;
    }
#endif
    if (!xyz_client(c)) return false;
#ifndef CZ_USER_LIB
    if (c->compact && c->compact->vertices)
        return compact_append(c, indices, count);
#endif
    const gl_array_source_t *s = &c->arrays.attrib[0];
    resolve_rgb(c);
    if ((c->batch_count + count) * 6 > c->layer_capacity * LAYER_WORDS) return false;
    float *dst = c->layer_stream + c->batch_count * 6;
    for (unsigned i = 0; i < count; ++i, dst += 6) {
        u16 index;
        i16 xyz[3];
        __builtin_memcpy(&index, indices + 2*i, 2);
        __builtin_memcpy(xyz, (const u8 *)s->pointer + 6*index, sizeof(xyz));
        dst[0] = xyz[0];
        dst[1] = xyz[1];
        dst[2] = xyz[2];
        __builtin_memcpy(dst+3, c->arrays.current[1], 3*sizeof(float));
    }
    c->batch_count += count;
    ++c->batch_calls;
    return true;
}

static bool elf_append_xy(cz_gl_ctx_t *c, const u8 *indices, unsigned count)
{
    const gl_array_source_t *s = &c->arrays.attrib[0];
    /* A gathered batch holds the program, VAO, element binding and
     * enable/divisor state until flush. Pointer setters can run without
     * flushing, so both setters revoke the proof, as do clear and the
     * buffers-only transition. Never reuse client data across calls. */
    const u8 *src = c->batch_int_xy;
    if (c->batch_count + count > c->layer_capacity) return false;
    float *dst = c->layer_stream + c->batch_count * 5;
    const bool integral = src || s->type == GL_INT;
    if (!src) {
        if (!c->batch_first || !s->enabled || s->buffer || !s->pointer || s->divisor ||
            s->components != 2 || s->stride != 8 || c->arrays.attrib[1].enabled ||
            (s->type != GL_FLOAT && (!integral || s->normalized)) ||
            s->pointer > (uintptr_t)-1 - 65536u * 8u) return false;
        src = (const u8 *)s->pointer;
        if (integral) c->batch_int_xy = src;
    }
    resolve_rgb(c);
    const float r = c->arrays.current[1][0], g = c->arrays.current[1][1], b = c->arrays.current[1][2];
    /* The two triangles of a quad often share an edge. Reuse the two
     * already snapped records within this call, preserving index order.
     * Indices and client coordinates need not be aligned. */
    u16 quad[6];
    if (count == 6 && !integral && c->batch_pixels) __builtin_memcpy(quad, indices, sizeof quad);
    if (count == 6 && !integral && c->batch_pixels && quad[3] == quad[0] && quad[4] == quad[2]) {
        for (int i = 0; i < 4; ++i) {
            unsigned j = i == 3 ? 5 : i;
            float *v = dst + 5*j;
            __builtin_memcpy(v, src + quad[j]*8, 8);
            pixel_snap(v, c);
            __builtin_memcpy(v+2, c->arrays.current[1], 12);
        }
        __builtin_memcpy(dst+15, dst, 20);
        __builtin_memcpy(dst+20, dst+10, 20);
    } else if (integral && count == 3) {
        layer_point p = layer_load(src, indices), q = layer_load(src, indices+2);
        layer_point t = layer_load(src, indices+4);
        if (c->batch_pixels && pixel_triangle_reject(c, c->layer_top, p, q, t)) {
            ++c->submitted;
            return true;
        }
        if (c->batch_pixels) {
#if defined(__aarch64__) && defined(__ARM_NEON)
            int32x2_t x, y, z;
            __builtin_memcpy(&x, &p, sizeof x);
            __builtin_memcpy(&y, &q, sizeof y);
            __builtin_memcpy(&z, &t, sizeof z);
            int32x4_t a = vcombine_s32(x, y);
            const float *color = c->arrays.current[1];
            layer_pack(dst, vmulq_n_f32(vcvtq_f32_s32(a),16), vmul_n_f32(vcvt_f32_s32(z),16),
                       vld1_f32(c->layer_center),color,color,color);
#else
            layer_point pts[] = {p,q,t};
            for (int j=0;j<3;j++) {
                dst[5*j] = pts[j].x;
                dst[5*j+1] = pts[j].y;
                pixel_snap(dst+5*j,c);
                memcpy(dst+5*j+2,c->arrays.current[1],12);
            }
#endif
        } else {
            dst[0] = (float)p.x; dst[1] = (float)p.y;
            dst[5] = (float)q.x; dst[6] = (float)q.y;
            dst[10] = (float)t.x; dst[11] = (float)t.y;
            dst[2] = dst[7] = dst[12] = r;
            dst[3] = dst[8] = dst[13] = g;
            dst[4] = dst[9] = dst[14] = b;
        }
    } else for (unsigned i = 0; i < count; ++i, dst += 5) {
        u16 index;
        __builtin_memcpy(&index, indices + 2*i, 2);
        if (integral) {
            i32 xy[2];
            __builtin_memcpy(xy, src + index * 8, 8);
            dst[0] = (float)xy[0];
            dst[1] = (float)xy[1];
        } else {
            __builtin_memcpy(dst, src + index * 8, 8);
        }
        if (c->batch_pixels) pixel_snap(dst, c);
        dst[2] = r;
        dst[3] = g;
        dst[4] = b;
    }
    c->batch_count += count;
    ++c->batch_calls;
    return true;
}

static bool stream_eligible(cz_gl_ctx_t *c, const sg_binary *b, unsigned count)
{
    if (!b || !b->vs.stage || !b->fs.stage) return false;
#ifdef CZ_USER_LIB
    if (!b->linked_sources || b->unsupported) return false;
#else
    if (!b->native || b->native->instance_mask || b->fs.stage->layout.nsampler ||
        c->reference || c->force_qpu) return false;
#endif
    if (c->mode != GL_TRIANGLES ||
        !count || count % 3 || count > 65535 || c->failure || c->nverts || c->rgba_default ||
        (b->fs.stage->layout.derivatives && (c->h & 1)) ||
        b->fs.stage->layout.color_mask > 1 || c->texture.fb[0].draw_xor ||
        c->texture.framebuffer || c->msaa4 || c->blend || c->stencil ||
        c->depth_test || c->offset || write_bits(c) != 65535 || c->range[0] != 0 ||
        c->range[1] != 1 || c->viewport[0] || c->viewport[1] ||
        c->viewport[2] != c->w || c->viewport[3] != c->h || (c->w & 7) ||
        c->w > CZ_LCD_WIDTH || c->h > CZ_LCD_HEIGHT || submitting ||
        (frame_owner && frame_owner != c)) return false;

    return true;
}

#ifndef CZ_USER_LIB
/* Snapped pixels and projected XYZ share a private XY/RGB stream. Keep
 * the prefix in place and convert only its implicit indices. No shader
 * state from the old program may be needed after the switch. */
static bool layer_continue_pixels(cz_gl_ctx_t *c, sg_binary *next)
{
    unsigned n = c->batch_count;
    if (!n || !c->batch_pixels || c->batch_stride != 5 * sizeof(float) ||
        !c->batch_first || c->batch_indexed || c->batch_projected || c->draining ||
        c->lost || c->layer_count || (c->runs && c->runs->n) ||
        n + 3 > c->layer_capacity || !stream_eligible(c, next, 3) ||
        !elf_position_layout(next, 3) || !layer_projection_match(c, next) ||
        !layer_rgb_ok(c, next, false) || !layer_rgb_ok(c, sg_current(), true) ||
        !compact_reserve(c) || n + 3 > c->compact->limit) return false;

    struct layer_compact *p = c->compact;
    for (unsigned i = 0; i < n; ++i) p->indices[i] = i;
    if (p->jobs) p->jobs->count = 0;
    p->vertices = p->base = n;
    p->run = 0;
    p->hit[0] = (struct layer_hit){0};
    p->matched = true;
    p->epoch = 65535;
    c->projection_dirty = true;
    c->batch_stride = 6 * sizeof(float);
    c->batch_pixels = c->batch_xyz = c->layer_ready = false;
    c->batch_int_xy = NULL;
    c->batch_projected = true;
    return true;
}
#endif

static bool stream_gather(cz_gl_ctx_t *c, sg_binary *b, unsigned first, unsigned count,
                          const u8 *indices, size_t width)
{
    unsigned words = b->vs.stage->layout.attr_slots;
    if (c->draining || c->layer_count || c->batch_count || !words || words > 8) return false;
    if (!c->layer_stream) c->layer_stream = layer_map(c);
    if (!c->layer_stream) return false;
    /* stage_inputs normally targets a 32-word scratch array. Bound each
     * complete field before writing directly into compact records. */
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        const sg_symbol *s = &b->vs.symbols[i];
        if (s->kind == SG_ATTR && (s->result < 1 ||
            (unsigned)(s->result - 1 + sg_width(s->type)) > words)) return false;
    }
#ifndef CZ_USER_LIB
    if (c->compact) c->compact->vertices = 0;
    if (words == 6 && indices && width == 2 &&
        (xyz_client(c) || (count == 3 && c->arrays.attrib[0].buffer && xyz_layout(c))) &&
        elf_position_layout(b, 3) &&
        compact_begin(c, indices, count)) return true;
#endif
    unsigned pos = 0;
    while (pos < count) {
        unsigned capacity = c->layer_capacity * LAYER_WORDS / words;
        unsigned n = CZ_MIN(count - pos, capacity - capacity % 3);
        for (unsigned i = 0; i < n; ++i) {
            unsigned element = indices ? arrays_index(indices, width, pos+i) : first+pos+i;
            if (stage_inputs(b, c->layer_stream + i * words, element)) continue;
            if (!pos) return false;
            /* Never duplicate an already submitted prefix on late failure. */
            c->failure = -CZ_EINVAL;
            gl_error(GL_INVALID_OPERATION);
            return true;
        }
        c->batch_stride = words * sizeof(float);
        c->batch_first = (words == 5 || words == 6) && elf_position_layout(b, words - 3);
        c->batch_pixels = c->layer && words == 5 && c->batch_first && layer_pixel_matrix(c, b);
        if (c->batch_pixels)
            for (unsigned i = 0; i < n; i++) pixel_snap(c->layer_stream + i*words, c);
        c->batch_count = n;
        c->batch_calls = pos == 0;
        pos += n;
        if (pos != count || c->nverts) {
            flush_stream(c);
            if (c->failure || c->lost) return true;
            if (pos != count && !c->nverts) layer_make_room(c);
        }
    }
    return true;
}

/* A layer already owns a shared vertex stream. Use it for expanded
 * elements in either execution domain. Leave direct VBOs in place. */
static bool layer_gather(cz_gl_ctx_t *c, unsigned first, unsigned count,
                         const u8 *indices, size_t width)
{
    if (!c->layer || !indices) return false;
    sg_binary *b = sg_current();
    return stream_eligible(c, b, count) && stream_gather(c, b, first, count, indices, width);
}

#ifdef CZ_USER_LIB
static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width)
{
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
    if (!stream_eligible(c, b, count)) return false;
    unsigned stride;
    const float *stream = indices ? NULL : native_stream(c, b, first, count, &stride);
    if (!stream || !c->arrays.stream.buffer->shared)
        return stream_gather(c, b, first, count, indices, width);
    /* State and mapping barriers keep the shared VBO alive. */
    if (c->draining) return elf_submit_stream(c, b, stream, stride, count);
    c->batch_stride = 0;
    c->batch_first = first;
    c->batch_count = count;
    c->batch_calls = 1;
    return true;
}
#endif
