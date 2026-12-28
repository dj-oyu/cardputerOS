/* Default and FBO surfaces are top-down RGB565. Scissor uses GL coordinates. */
static u16 to565(const float *v)
{
    return (u16)(((u16)(sat(v[0]) * 31 + .5f) << 11) | ((u16)(sat(v[1]) * 63 + .5f) << 5) |
                 (u16)(sat(v[2]) * 31 + .5f));
}
/* RGBA8 attachments retain the RGB bits discarded by the V3D 565 store. */
static u16 encode_color(const float *v, u8 *low, u8 mask)
{
    if (!low) return to565(v);
    u8 rgb[3];
    for (int i = 0; i < 3; i++) rgb[i] = (u8)(sat(v[i]) * 255 + .5f);
    *low = (*low & ~mask) | (tex_pack_low(rgb) & mask);
    return ((rgb[0] & 248) << 8) | ((rgb[1] & 252) << 3) | (rgb[2] >> 3);
}
static u8 low_mask(cz_gl_ctx_t *c)
{
    return (c->mask[0] ? 224 : 0) | (c->mask[1] ? 24 : 0) | (c->mask[2] ? 7 : 0);
}
static u16 write_bits(cz_gl_ctx_t *c)
{
    return (c->mask[0] ? 0xf800 : 0) | (c->mask[1] ? 0x7e0 : 0) | (c->mask[2] ? 31 : 0);
}
static bool visible(cz_gl_ctx_t *c, int x, int y)
{
    return !c->scissor || ((unsigned)x - (unsigned)c->box[0] < (unsigned)c->box[2] &&
                           (unsigned)y - (unsigned)c->box[1] < (unsigned)c->box[3]);
}
static bool storage(cz_gl_ctx_t *c, int d, int s, int n)
{
    if (d >= 0 && !c->z[d]) {
        c->z[d] = gl_depth_plane(n);
        if (!c->z[d])
            goto fail;
        for (int i = 0; i < n; i++)
            c->z[d][i] = 1;
    }
    if (s >= 0 && !c->st[s] && !(c->st[s] = cz_calloc(n, 1)))
        goto fail;
    return true;
fail:
    gl_error(GL_OUT_OF_MEMORY);
    c->failure = -CZ_ENOMEM;
    return false;
}
static bool restore_depth(cz_gl_ctx_t *c);
void glClear(u32 bits)
{
    if (!outside())
        return;
    if (bits & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT))
        return gl_error(GL_INVALID_VALUE);
    if (!bits || !gl_sync())
        return;
    cz_gl_ctx_t *c = g_ctx;
    int w, h;
    u16 *out = texture_target(c, &w, &h);
    if (!out)
        return gl_error(GL_INVALID_FRAMEBUFFER_OPERATION);
    int d = (bits & GL_DEPTH_BUFFER_BIT) && c->depth_write ? texture_depth_slot(c) : -1;
    int s = (bits & GL_STENCIL_BUFFER_BIT) ? texture_stencil_slot(c) : -1;
    if (!storage(c, d, s, w * h))
        return;
    if (d == 0) {
        if (!c->scissor)
            c->saved_count = 0;
        else if (!restore_depth(c))
            return;
    }
    u8 *low = texture_low(c), clear_low = 0, keep = low_mask(c);
    u16 mask = (bits & GL_COLOR_BUFFER_BIT) ? write_bits(c) : 0;
    u16 col = encode_color(c->clear, low ? &clear_low : NULL, 255);
    u8 *alpha = (bits & GL_COLOR_BUFFER_BIT) && c->mask[3] ? texture_alpha(c) : NULL;
    if (mask) {
        c->solid = !c->scissor && mask == 0xffff;
        c->background = col;
    }
    if (d >= 0)
        c->fresh_z = !c->scissor && c->depth_clear == 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (visible(c, x, h - 1 - y)) {
                int i = y * w + x;
                if (low && mask) low[i] = (low[i] & ~keep) | (clear_low & keep);
                if (alpha) alpha[i] = (u8)(sat(c->clear[3]) * 255 + .5f);
                if (mask)
                    out[i] = (out[i] & ~mask) | (col & mask);
                if (d >= 0)
                    c->z[d][i] = c->depth_clear;
                if (s >= 0)
                    c->st[s][i] = (c->st[s][i] & ~c->swrite) | (c->sclear & c->swrite);
            }
    if (mask || alpha)
        texture_commit(c);
}
static bool passes(int op, float a, float b)
{
    switch (op) {
    case GL_NEVER:
        return false;
    case GL_LESS:
        return a < b;
    case GL_LEQUAL:
        return a <= b;
    case GL_EQUAL:
        return a == b;
    case GL_GEQUAL:
        return a >= b;
    case GL_GREATER:
        return a > b;
    case GL_NOTEQUAL:
        return a != b;
    default:
        return true;
    }
}
static void stencil_update(u8 *p, int op, u8 ref, u8 write)
{
    int v = *p;
    switch (op) {
    case GL_ZERO:
        v = 0;
        break;
    case GL_REPLACE:
        v = ref;
        break;
    case GL_INCR:
        if (v < 255)
            v++;
        break;
    case GL_DECR:
        if (v > 0)
            v--;
        break;
    case GL_INCR_WRAP:
        v++;
        break;
    case GL_DECR_WRAP:
        v--;
        break;
    case GL_INVERT:
        v = ~v;
        break;
    }
    *p = (*p & ~write) | (v & write);
}
static float blend_factor(int f, float src, float dst, float alpha, float da, int channel)
{
    switch (f) {
    case GL_ONE: return 1;
    case GL_DST_ALPHA: return da;
    case GL_ONE_MINUS_DST_ALPHA: return 1 - da;
    case GL_SRC_ALPHA_SATURATE: return channel == 3 ? 1 : alpha < 1-da ? alpha : 1-da;
    case GL_CONSTANT_COLOR: return g_ctx->blend_color[channel];
    case GL_ONE_MINUS_CONSTANT_COLOR: return 1 - g_ctx->blend_color[channel];
    case GL_CONSTANT_ALPHA: return g_ctx->blend_color[3];
    case GL_ONE_MINUS_CONSTANT_ALPHA: return 1 - g_ctx->blend_color[3];
    case GL_SRC_COLOR:
        return src;
    case GL_ONE_MINUS_SRC_COLOR:
        return 1 - src;
    case GL_SRC_ALPHA:
        return alpha;
    case GL_ONE_MINUS_SRC_ALPHA:
        return 1 - alpha;
    case GL_DST_COLOR:
        return dst;
    case GL_ONE_MINUS_DST_COLOR:
        return 1 - dst;
    default:
        return 0;
    }
}
static void composite(cz_gl_ctx_t *c, u16 *p, u8 *alpha, u8 *low, float *rgba)
{
    if (c->blend) {
        float old[4] = {(*p >> 11) / 31.f, ((*p >> 5) & 63) / 63.f, (*p & 31) / 31.f,
                        alpha ? *alpha / 255.f : 1};
        if (low) {
            u8 rgb[] = {(*p >> 8) & 248, (*p >> 3) & 252, (*p << 3) & 248};
            tex_unpack_low(rgb, *low);
            for (int i = 0; i < 3; i++) old[i] = rgb[i] / 255.f;
        }
        for (int i = 0; i < (alpha ? 4 : 3); i++) {
            float a = sat(rgba[i]), b = old[i];
            float src = a * blend_factor(i == 3 ? c->src_alpha : c->src, a, b, sat(rgba[3]), old[3], i),
                  dst = b * blend_factor(i == 3 ? c->dst_alpha : c->dst, a, b, sat(rgba[3]), old[3], i);
            switch (i == 3 ? c->eq_alpha : c->equation) {
            case GL_MIN:
                rgba[i] = a < b ? a : b;
                break;
            case GL_MAX:
                rgba[i] = a > b ? a : b;
                break;
            case GL_FUNC_SUBTRACT:
                rgba[i] = src - dst;
                break;
            case GL_FUNC_REVERSE_SUBTRACT:
                rgba[i] = dst - src;
                break;
            default:
                rgba[i] = src + dst;
            }
        }
    }
    if (alpha && c->mask[3]) *alpha = (u8)(sat(rgba[3]) * 255 + .5f);
    u16 bits = write_bits(c);
    *p = (*p & ~bits) | (encode_color(rgba, low, low_mask(c)) & bits);
}
/* Derivatives of attributes in window space. Only V3D determines coverage. */
typedef struct {
    float dx[3], dy[3];
} gradients;
static bool slopes(const screen_vertex *v, gradients *g)
{
    float x1 = v[1].v.xs - v[0].v.xs, x2 = v[2].v.xs - v[0].v.xs, y1 = v[1].v.ys - v[0].v.ys,
          y2 = v[2].v.ys - v[0].v.ys;
    float det = x1 * y2 - x2 * y1;
    if (!det)
        return false;
    g->dx[1] = 16 * y2 / det;
    g->dx[2] = -16 * y1 / det;
    g->dx[0] = -g->dx[1] - g->dx[2];
    g->dy[1] = -16 * x2 / det;
    g->dy[2] = 16 * x1 / det;
    g->dy[0] = -g->dy[1] - g->dy[2];
    return true;
}
static void resolve(cz_gl_ctx_t *c, const screen_vertex *v, u16 *out, int w, int h, float *depth,
                    u8 *st)
{
    gradients g;
    if (!slopes(v, &g))
        return;
    bool back = st && c->back_faces[(v - c->queue) / 3];
    int func = back ? c->back_func : c->sfunc;
    const int *ops = back ? c->back_ops : c->sops;
    u8 ref = back ? c->back_ref : c->sref, mask = back ? c->back_mask : c->smask;
    u8 write = back ? c->back_write : c->swrite;
    u8 *alpha = out ? texture_alpha(c) : NULL;
    u8 *low = out ? texture_low(c) : NULL;
    bool programmable = shader_bound();
    int unit = !programmable && c->texture.enabled ? c->texture.active : -1;
    if (out && unit >= 0) {
        float a = 0, b = 0, d = 0, e = 0;
        for (int j = 0; j < 3; j++) {
            a += g.dx[j] * v[j].u;
            b += g.dx[j] * v[j].t;
            d += g.dy[j] * v[j].u;
            e += g.dy[j] * v[j].t;
        }
        texture_lod(c, unit, a, b, d, e);
    }
    u64 next_yield = cz_time_us() + 5000;
    for (int i = 0; i < w * h; i++) {
        if (programmable && (i & 31) == 0 && cz_time_us() >= next_yield) {
            cz_yield();
            next_yield = cz_time_us() + 5000;
        }
        if (!c->coverage[i])
            continue;
        int x = i % w, y = i / w;
        if (out && !visible(c, x, h - 1 - y))
            continue;
        float dx = x + .5f - v->v.xs / 16.f, dy = y + .5f - v->v.ys / 16.f;
        float k[3], z = 0, sum = 0;
        for (int j = 0; j < 3; j++) {
            float a = (j == 0) + dx * g.dx[j] + dy * g.dy[j];
            z += a * v[j].v.zs;
            k[j] = a * v[j].v.rhw;
            sum += k[j];
        }
        if (!(sum > 0))
            continue;
        z = sat(z);
        if (!out) {
            if (z < depth[i])
                depth[i] = z;
            continue;
        }
        float rgba[4] = {0}, s = 0, t = 0;
        if (programmable && !shader_fragment(c, (unsigned)(v-c->queue), k, sum, x, y, z, w, h, rgba)) {
            if (c->failure) return;
            continue;
        }
        if (st && !passes(func, ref & mask, st[i] & mask)) {
            stencil_update(&st[i], ops[0], ref, write);
            continue;
        }
        bool pass = !depth || passes(c->depth_func, z, depth[i]);
        if (st)
            stencil_update(&st[i], ops[pass ? 2 : 1], ref, write);
        if (!pass)
            continue;
        if (depth && c->depth_write)
            depth[i] = z;
        if (!programmable) for (int j = 0; j < 3; j++) {
            float a = k[j] / sum;
            rgba[0] += a * v[j].v.r;
            rgba[1] += a * v[j].v.g;
            rgba[2] += a * v[j].v.b;
            rgba[3] += a * v[j].alpha;
            s += a * v[j].u;
            t += a * v[j].t;
        }
        if (unit >= 0) texture_color(c, s, t, rgba);
        composite(c, &out[i], alpha ? alpha + i : NULL, low ? low + i : NULL, rgba);
    }
}
#include "gl_emu.inc"
static bool coverage_pass(cz_gl_ctx_t *c, screen_vertex *vertices, u32 count, u16 *out, int w,
                          int h, int d, int s)
{
    size_t pixels = (size_t)w * h;
    if (pixels > c->coverage_pixels) {
        cz_dma_free(c->coverage);
        c->coverage = cz_dma_alloc(pixels * sizeof(u16), 64);
        c->coverage_pixels = c->coverage ? pixels : 0;
    }
    if (!c->coverage) {
        gl_error(GL_OUT_OF_MEMORY);
        c->failure = -CZ_ENOMEM;
        return false;
    }
    cz_v3d_nv_vertex_t *vb = c->emulated ? NULL : cz_v3d_vertex_buffer(NULL);
    cz_v3d_frame_t f = {.verts = vb, .mode = CZ_V3D_PRIM_TRIANGLES, .w = w, .h = h};
    f.store_ms = true;
    f.out_rgb565 = c->coverage;
    f.count = 3;
    f.depth_test = false;
    f.clear_rgb565 = 0;
    for (u32 i = 0; i < count; i += 3) {
        if (c->emulated) {
            emu_coverage(vertices + i, c->coverage, w, h);
        } else {
            for (int j = 0; j < 3; j++) {
                vb[j] = vertices[i + j].v;
                vb[j].r = vb[j].g = vb[j].b = 1;
                vb[j].rhw = 1;
            }
            memset(c->coverage, 0, w * h * 2);
            c->failure = cz_v3d_submit_frame(&f, NULL);
            if (c->failure < 0) {
                gl_error(GL_INVALID_OPERATION);
                return false;
            }
        }
        resolve(c, vertices + i, out, w, h, d < 0 ? NULL : c->z[d], s < 0 ? NULL : c->st[s]);
        if (c->failure) return false;
        if (out)
            c->submitted++;
        if (i + 3 < count)
            cz_yield();
    }
    return true;
}
/* V3D tile depth is transient. Recreate it only if the next frame actually
 * consumes the previous depth instead of clearing it. */
static bool restore_depth(cz_gl_ctx_t *c)
{
    if (!c->saved_count)
        return true;
    if (!coverage_pass(c, c->saved, c->saved_count, NULL, c->w, c->h, 0, -1))
        return false;
    c->saved_count = 0;
    return true;
}
#include "gl_batch.inc"
static bool submit_queued(bool final)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c || !c->nverts)
        return c && !c->failure;
    u32 count = c->nverts;
    c->nverts = 0;
    int w, h;
    u16 *out = texture_target(c, &w, &h);
    if (!out) {
        gl_error(GL_INVALID_FRAMEBUFFER_OPERATION);
        c->failure = -CZ_EINVAL;
        return false;
    }
    int d = c->depth_test ? texture_depth_slot(c) : -1,
        s = c->stencil ? texture_stencil_slot(c) : -1;
    bool direct = !c->emulated && !shader_bound() && final && c->solid && !c->texture.framebuffer && !c->blend && !c->scissor &&
                  s < 0 && write_bits(c) == 65535 &&
                  (shader_bound() ? shader_sampler() < 0 : !c->texture.enabled) &&
                  (d < 0 || (c->fresh_z && c->depth_write && c->depth_func == GL_LEQUAL));
    cz_v3d_nv_vertex_t *vb = c->emulated ? NULL : cz_v3d_vertex_buffer(NULL);
    if (direct && d == 0) {
        if (!c->saved)
            c->saved = cz_calloc(c->vert_max, sizeof(*c->saved));
        if (!c->saved)
            direct = false;
    }
    cz_v3d_frame_t f = {.verts = vb,
                        .mode = CZ_V3D_PRIM_TRIANGLES,
                        .w = w,
                        .h = h,
                        .out_rgb565 = out,
                        .count = count,
                        .clear_rgb565 = c->background,
                        .msaa4 = c->msaa4, .store_ms = c->msaa4,
                        .depth_test = d >= 0};
    if (!c->emulated && !shader_bound() && !direct && d < 0 && s < 0 && !c->texture.framebuffer &&
        (!shader_bound() || shader_second_sampler() < 0) && web_batch(c, count))
        return !c->failure;
    if (!c->emulated && !shader_bound() && !direct && d < 0 && s == 0 && !c->texture.framebuffer && !c->msaa4 &&
        web_stencil(c, count))
        return !c->failure;
    if (!direct) {
        if (!storage(c, d, s, w * h))
            return false;
        if (d == 0 && !restore_depth(c))
            return false;
        if (!coverage_pass(c, c->queue, count, out, w, h, d, s))
            return false;
    }
    if (direct) {
        for (u32 i = 0; i < count; i++) vb[i] = c->queue[i].v;
        c->failure = cz_v3d_submit_frame(&f, NULL);
        if (c->failure >= 0) {
            c->submitted += count / 3;
            if (d == 0) {
                memcpy(c->saved, c->queue, count * sizeof(*c->saved));
                c->saved_count = count;
            }
        }
    }
    c->solid = false;
    if (d >= 0 && c->depth_write)
        c->fresh_z = false;
    texture_commit(c);
    if (c->failure < 0) {
        gl_error(GL_INVALID_OPERATION);
        return false;
    }
    return true;
}
static bool submit_batch(bool final)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c) return false;
    if (!c->nverts) return !c->failure;
    if (submitting || (frame_owner && frame_owner != c)) {
        c->failure = -CZ_EBUSY;
        gl_error(GL_INVALID_OPERATION);
        return false;
    }
    submitting = c;
    bool ok = submit_queued(final);
    if (c->failure == -CZ_ETIMEDOUT || c->failure == -CZ_EIO) c->lost = true;
    submitting = NULL;
    cz_waitq_wake_all(&frame_events);
    return ok;
}
static bool gl_sync(void) { return submit_batch(false); }
void glFlush(void)
{
    if (outside())
        gl_sync();
}
void glFinish(void) { glFlush(); }
