/* Default and FBO surfaces are top-down RGB565. Scissor uses GL coordinates. */
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

/* DMA surfaces must not be touched outside the logical span, including the
 * last row of a target whose width isn't a multiple of eight. */
static void fill565_span(u16 *dst, int n, u16 col)
{
#ifdef __ARM_NEON
    while (n && ((uintptr_t)dst & 15)) {
        *dst++ = col;
        --n;
    }
    uint16x8_t pair = vdupq_n_u16(col);
    for (; n >= 8; n -= 8, dst += 8)
        vst1q_u16(dst, pair);
#endif
    for (int i = 0; i < n; ++i) dst[i] = col;
}

static u64 image_serial;

/* Clear all representations together. Reconstructing bottom-up RGBA via
 * texture_commit would reread every non-cacheable RGB565 pixel. */
static bool clear_rgba_targets(gl_texture_t *t, int n, u16 col, u8 low, const u8 rgba[4])
{
    unsigned mask = tex_draw_mask(t);
    if (!mask) return false;
    for (unsigned slots = mask; slots; slots &= slots-1) {
        unsigned k = __builtin_ctz(slots);
        gl_image_t *im = tex_slot(t, t->framebuffer, k);
        if (!t->fb[t->framebuffer].slot[k].tex || im->format != GL_RGBA ||
            im->bytes != 4 || !im->low || !im->alpha || !im->dma || !im->rgba ||
            im->w * im->h != n) return false;
    }
    u32 word;
    memcpy(&word, rgba, sizeof word);
    for (; mask; mask &= mask-1) {
        unsigned k = __builtin_ctz(mask);
        gl_image_t *im = tex_slot(t, t->framebuffer, k);
        fill565_span(im->dma, n, col);
        memset(im->alpha, rgba[3], n);
        memset(im->low, low, n);
        int i = 0;
#ifdef __ARM_NEON
        uint8x16_t pixels = vreinterpretq_u8_u32(vdupq_n_u32(word));
        for (; i+4 <= n; i+=4) vst1q_u8(im->rgba + 4*i, pixels);
#endif
        for (; i<n; ++i) memcpy(im->rgba + 4*i, &word, sizeof word);
        im->serial = ++image_serial;
        t->obj[t->fb[t->framebuffer].slot[k].tex].dirty.base = 0;
    }
    return true;
}

/* A linked draw with retain=false clears every tile itself. Until then
 * background is authoritative, including if glClearColor changes. */
static void resolve_clear(cz_gl_ctx_t *c)
{
    if (!c->pending_clear) return;
    fill565_span(c->out, c->w * c->h, c->background);
    c->pending_clear = false;
}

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
    if (es_draw_none(c)) return 0;
    return (c->mask[0] ? 224 : 0) | (c->mask[1] ? 24 : 0) | (c->mask[2] ? 7 : 0);
}
static u16 write_bits(cz_gl_ctx_t *c)
{
    if (es_draw_none(c)) return 0;
    return (c->mask[0] ? 0xf800 : 0) | (c->mask[1] ? 0x7e0 : 0) | (c->mask[2] ? 31 : 0);
}
static bool visible(cz_gl_ctx_t *c, int x, int y)
{
    return !c->scissor || ((unsigned)x - (unsigned)c->box[0] < (unsigned)c->box[2] &&
                           (unsigned)y - (unsigned)c->box[1] < (unsigned)c->box[3]);
}
/* Keep Z24S8 in place across GPU submissions. Only a software consumer
 * needs normalized depth. Stencil lives in its own plane. */
static void unpack_z(cz_gl_ctx_t *c, int d, int n)
{
    if (d < 0 || !c->packed_z[d]) return;
    for (int i = 0; i < n; ++i) {
        u32 zs;
        memcpy(&zs, c->z[d] + i, sizeof zs);
        c->z[d][i] = (zs >> 8) * (1.f / 16777215.f);
    }
    c->packed_z[d] = false;
}
static bool storage(cz_gl_ctx_t *c, int d, int s, int n)
{
    unpack_z(c, d, n);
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
void glInvalidateFramebuffer(GLenum target, GLsizei count, const GLenum *attachments)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c || c->lost) return;
    if (c->in_begin) return gl_error(GL_INVALID_OPERATION);
    if (target != GL_FRAMEBUFFER && target != GL_READ_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER)
        return gl_error(GL_INVALID_ENUM);
    unsigned fbo = target == GL_READ_FRAMEBUFFER ? c->texture.read_framebuffer : c->texture.framebuffer;
    if (count < 0 || (count && !attachments)) return gl_error(GL_INVALID_VALUE);
    bool depth = false, color = false;
    for (int i = 0; i < count; i++) {
        GLenum a = attachments[i];
        if (fbo) {
            if ((a < GL_COLOR_ATTACHMENT0 || a > GL_COLOR_ATTACHMENT3) &&
                a != GL_DEPTH_ATTACHMENT && a != GL_STENCIL_ATTACHMENT)
                return gl_error(GL_INVALID_ENUM);
        } else {
            if (a == GL_DEPTH) depth = true;
            else if (a == GL_COLOR) color = true;
            else if (a != GL_STENCIL) return gl_error(GL_INVALID_ENUM);
        }
    }
    /* FBOs have CPU-backed attachments. Do not change draw state when
     * invalidating a different read surface. Validate every enum first. */
    if (fbo || c->texture.framebuffer || c->classic || c->failure) return;
    /* This queue writes only color and never has shader side effects. */
    if (color && c->layer_count) c->layer_count = 0;
    if (color && c->batch_count && (!c->depth_test || depth)) {
        /* Only side-effect-free linked triangles enter this queue.
         * Every attachment they write is dead, so skip the entire pass. */
        c->batch_int_xy = NULL;
        c->batch_xyz = false;
        c->batch_count = c->batch_stride = 0;
#ifndef CZ_USER_LIB
        c->packed_words = 0;
        c->batch_indexed = false;
        c->batch_projected = false;
        discard_uniform_runs(c);
#endif
    } else if (depth && c->batch_count && c->depth_test) {
        c->discard_depth = true;
        flush_stream(c);
        c->discard_depth = false;
    }
    if (c->failure || c->nverts || c->batch_count) return;
    if (depth) c->saved_count = 0;
    if (color && !c->rgba_default && !c->msaa4 && !c->sample_color) {
        /* An invalidated clear needs no store. The next tile draw can
         * start with a constant instead of loading the previous image. */
        c->pending_clear = false;
        c->solid = true;
        c->background = 0;
        damage_full(c);
    }
}

void glClear(u32 bits)
{
    if (classic_bound()) return CLASSIC(glClear)(bits);
    if (!outside())
        return;
    if (bits & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT))
        return gl_error(GL_INVALID_VALUE);
    if (es_draw_none(g_ctx)) bits &= ~GL_COLOR_BUFFER_BIT;
    if (!bits) return;
    cz_gl_ctx_t *c = g_ctx;
    /* A full overwrite can replace a deferred clear without first
     * writing its pixels. Never bypass a draw or a partial update. */
    bool replace = c->pending_clear && !c->nverts && !c->failure &&
                   !c->texture.framebuffer && !c->scissor &&
                   (bits & GL_COLOR_BUFFER_BIT) && write_bits(c) == 0xffff;
    if (!replace && !gl_sync()) return;
    int w, h;
    u16 *out = texture_target(c, &w, &h);
    if (!out)
        return gl_error(GL_INVALID_FRAMEBUFFER_OPERATION);
    int d = (bits & GL_DEPTH_BUFFER_BIT) && c->depth_write ? texture_depth_slot(c) : -1;
    int s = (bits & GL_STENCIL_BUFFER_BIT) ? texture_stencil_slot(c) : -1;
    if (d >= 0 && !c->scissor) c->packed_z[d] = false;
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
    bool linear = c->rgba_default && !c->texture.framebuffer;
    u8 clear8[4];
    for (int k = 0; k < 4; ++k) clear8[k] = (u8)(sat(c->clear[k])*255 + .5f);
    if (c->texture.framebuffer && !c->scissor && mask == 0xffff && c->mask[3] &&
        !c->sample_color && clear_rgba_targets(&c->texture,w*h,col,clear_low,clear8)) {
        if (d >= 0)
            for (int i=0; i<w*h; ++i) c->z[d][i] = c->depth_clear;
        if (s >= 0)
            for (int i=0; i<w*h; ++i)
                c->st[s][i] = (c->st[s][i] & ~c->swrite) | (c->sclear & c->swrite);
        return;
    }
    if (!c->texture.framebuffer && (mask || (linear && (bits & GL_COLOR_BUFFER_BIT)))) {
        c->solid = !c->scissor && mask == 0xffff && (!linear || c->mask[3]);
        if (linear) memcpy(&c->clear_rgba, clear8, 4);
        c->background = col;
        if (c->solid && !linear && !c->msaa4) damage_clear(c, col);
        else damage_full(c);
    }
    if (d == 0)
        c->fresh_z = !c->scissor && c->depth_clear == 1;
    /* RGB565, with independent depth and stencil planes. A linked
     * draw consumes background. Readback and CPU paths use resolve_clear. */
    if (!c->texture.framebuffer && !linear && !c->sample_color && mask == 0xffff) {
        if (!c->scissor) {
            c->pending_clear = !c->msaa4 && (shader_bound() || c->layer);
            if (!c->pending_clear) fill565_span(out, w*h, col);
            if (d >= 0)
                for (int i = 0; i < w*h; ++i) c->z[d][i] = c->depth_clear;
            if (s >= 0 && c->swrite == 255)
                memset(c->st[s], c->sclear, w*h);
            else if (s >= 0 && c->swrite)
                for (int i = 0; i < w*h; ++i)
                    c->st[s][i] = (c->st[s][i] & ~c->swrite) | (c->sclear & c->swrite);
            return;
        }
        if (d < 0 && s < 0) {
            /* Clip in GL coordinates. Endpoints can exceed INT_MAX. */
            int x0 = CZ_MAX(0, c->box[0]), y0 = CZ_MAX(0, c->box[1]);
            int x1 = CZ_MIN(w, (i64)c->box[0] + c->box[2]);
            int y1 = CZ_MIN(h, (i64)c->box[1] + c->box[3]);
            if (x0 < x1)
                for (int y = y0; y < y1; ++y)
                    fill565_span(out + (h-1-y)*w + x0, x1-x0, col);
            return;
        }
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (visible(c, x, h - 1 - y)) {
                int i = y * w + x;
                if (!c->texture.framebuffer && c->sample_color)
                    sample_clear(c, i, w*h, mask, col, d, s);
                if (low && mask) low[i] = (low[i] & ~keep) | (clear_low & keep);
                if (alpha) alpha[i] = (u8)(sat(c->clear[3]) * 255 + .5f);
                if (linear && (bits & GL_COLOR_BUFFER_BIT)) {
                    for (int k = 0; k < 4; ++k)
                        if (c->mask[k]) ((u8 *)out)[4*i+k] = clear8[k];
                } else if (mask)
                    out[i] = (out[i] & ~mask) | (col & mask);
                if (d >= 0)
                    c->z[d][i] = c->depth_clear;
                if (s >= 0)
                    c->st[s][i] = (c->st[s][i] & ~c->swrite) | (c->sclear & c->swrite);
            }
    if ((bits & GL_COLOR_BUFFER_BIT) && c->texture.framebuffer) {
        gl_texture_t *t = &c->texture;
        for (unsigned slots = tex_draw_mask(t); slots; slots &= slots-1) {
            gl_image_t *im = tex_slot(t, t->framebuffer, __builtin_ctz(slots));
            if (im->dma == out) continue;
            u8 extra_low = 0;
            u16 extra = encode_color(c->clear, im->low ? &extra_low : NULL, 255);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) if (visible(c, x, h-1-y)) {
                    int i = y*w+x;
                    im->dma[i] = (im->dma[i] & ~mask) | (extra & mask);
                    if (im->low) im->low[i] = (im->low[i] & ~keep) | (extra_low & keep);
                    if (im->alpha && c->mask[3]) im->alpha[i] = clear8[3];
                }
        }
    }
    if ((bits & GL_COLOR_BUFFER_BIT) && (mask || c->mask[3]))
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
    if (alpha && c->mask[3] && !es_draw_none(c)) *alpha = (u8)(sat(rgba[3]) * 255 + .5f);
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
static void fixed_shade(cz_gl_ctx_t *c, const screen_vertex *v, const float *k,
                        float sum, int unit, float rgba[4])
{
    float s = 0, t = 0;
    for (int j = 0; j < 3; j++) {
        float a = k[j] / sum;
        rgba[0] += a * v[j].v.r;
        rgba[1] += a * v[j].v.g;
        rgba[2] += a * v[j].v.b;
        rgba[3] += a * v[j].alpha;
        s += a * v[j].u;
        t += a * v[j].t;
    }
    if (unit >= 0) texture_color(c, s, t, rgba);
}
static void resolve(cz_gl_ctx_t *c, const screen_vertex *v, u16 *out, int w, int h, float *depth,
                    u8 *st, int sample, float sx, float sy)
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
    unsigned destinations = tex_draw_mask(&c->texture);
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
        float dx = x + sx - v->v.xs / 16.f, dy = y + sy - v->v.ys / 16.f;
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
        float rgba[4] = {0};
        if (programmable && !shader_fragment(c, (unsigned)(v-c->queue), k, sum, x, y, z, w, h, rgba, g.dx, g.dy)) {
            if (c->failure) return;
            continue;
        }
        bool alpha_test = sample >= 0 && c->alpha_coverage;
        if (!programmable && alpha_test)
            fixed_shade(c, v, k, sum, unit, rgba);
        if (alpha_test && sample >= (int)(sat(rgba[3])*4 + .5f))
            continue;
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
        if (!programmable && !alpha_test)
            fixed_shade(c, v, k, sum, unit, rgba);
        unsigned colors = destinations & (programmable ? c->texture.fragment_mask : 1u);
        if (!colors) continue;
        if (c->texture.framebuffer && destinations != 1) {
            /* Coverage, discard, stencil and depth ran once above. Only the
             * blend operation reads each destination independently. */
            for (; colors; colors &= colors-1) {
                unsigned j = __builtin_ctz(colors);
                gl_image_t *im = tex_slot(&c->texture, c->texture.framebuffer, j);
                composite(c, &im->dma[i], im->alpha ? im->alpha+i : NULL,
                          im->low ? im->low+i : NULL, j ? c->texture.fragment+4*j : rgba);
            }
        } else if (c->rgba_default && !c->texture.framebuffer) {
            u8 *pixel = (u8 *)out + 4*i;
            u16 rgb = ((pixel[0] & 248) << 8) | ((pixel[1] & 252) << 3) | (pixel[2] >> 3);
            u8 bits = tex_pack_low(pixel);
            composite(c, &rgb, pixel + 3, &bits, rgba);
            pixel[0] = rgb >> 8;
            pixel[1] = rgb >> 3;
            pixel[2] = rgb << 3;
            tex_unpack_low(pixel, bits);
        } else composite(c, &out[i], alpha ? alpha + i : NULL, low ? low + i : NULL, rgba);
    }
}
#include "gl_emu.inc"
/* Use four subpixel positions and run fragment, stencil and depth tests
 * independently. Shift only the coverage edges, retaining varying offsets
 * into the original vertex queue. */
static bool masked_pass(cz_gl_ctx_t *c, screen_vertex *vertices, u32 count, int w, int h,
                        int d, int s)
{
    const int n = w*h;
    if (!sample_storage(c, n, d, s)) return false;
    const int samples = (int)(c->sample_value * 4 + .5f);
    for (int j = 0; j < 4; ++j) {
        if (c->sample_coverage && ((j < samples) == c->sample_invert)) continue;
        const int x = (j & 1) ? 12 : 4, y = (j & 2) ? 12 : 4;
        float *depth = d < 0 ? NULL : j ? c->sample_depth + (j-1)*n : c->z[0];
        u8 *st = s < 0 ? NULL : j ? c->sample_stencil + (j-1)*n : c->st[0];
        for (u32 i = 0; i < count; i += 3) {
            screen_vertex shifted[3];
            for (int k = 0; k < 3; ++k) {
                shifted[k] = vertices[i+k];
                shifted[k].v.xs = CZ_MAX(-32768, CZ_MIN(32767, shifted[k].v.xs + 8 - x));
                shifted[k].v.ys = CZ_MAX(-32768, CZ_MIN(32767, shifted[k].v.ys + 8 - y));
            }
            emu_coverage(shifted, c->coverage, w, h);
            resolve(c, vertices+i, c->sample_color+j*n, w, h, depth, st, j, x/16.f, y/16.f);
            if (c->failure) return false;
            cz_yield();
        }
    }
    sample_resolve(c, n);
    c->submitted += count / 3;
    return true;
}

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
    if (out && sample_active(c)) return masked_pass(c, vertices, count, w, h, d, s);
    /* Linear RGB565 tile stores require a 16-byte row stride, including
     * temporary coverage for user-sized texture/renderbuffer attachments. */
    bool cpu = c->emulated || (w & 7);
    cz_v3d_nv_vertex_t *vb = cpu ? NULL : cz_v3d_vertex_buffer(NULL);
    cz_v3d_frame_t f = {.verts = vb, .mode = CZ_V3D_PRIM_TRIANGLES, .w = w, .h = h};
    f.store_ms = true;
    f.out_rgb565 = c->coverage;
    f.count = 3;
    f.depth_test = false;
    f.clear_rgb565 = 0;
    for (u32 i = 0; i < count; i += 3) {
        if (cpu) {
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
        resolve(c, vertices + i, out, w, h, d < 0 ? NULL : c->z[d], s < 0 ? NULL : c->st[s], -1, .5f, .5f);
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
#ifndef CZ_USER_LIB
#include "gl_batch.inc"
#endif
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
    bool panel_size = w <= CZ_LCD_WIDTH && h <= CZ_LCD_HEIGHT;
    bool direct = !c->rgba_default && (!c->msaa4 || panel_size) && !sample_active(c) && !c->emulated && !shader_bound() && final && c->solid && !c->texture.framebuffer && !c->blend && !c->scissor &&
                  s < 0 && write_bits(c) == 65535 &&
                  (shader_bound() ? shader_sampler(0) < 0 : !c->texture.enabled) &&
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
#ifndef CZ_USER_LIB
    if (!c->rgba_default && !c->emulated && !shader_bound() && !direct && d < 0 && s < 0 && !c->texture.framebuffer &&
        (!c->msaa4 || panel_size) && !sample_active(c) && web_batch(c, count))
        return !c->failure;
    if (!c->rgba_default && !c->emulated && !shader_bound() && !direct && d < 0 && s == 0 && !c->texture.framebuffer && !c->msaa4 &&
        panel_size && web_stencil(c, count))
        return !c->failure;
#endif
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
    if (c->batch_count) flush_stream(c);
    if (c->layer_count && !c->in_begin) layer_flush(c);
    resolve_clear(c);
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
static bool gl_sync(void)
{
    cz_gl_ctx_t *c = g_ctx;
    if (c) c->layer_ready = false;
    return submit_batch(false);
}
void glFlush(void)
{
    if (outside())
        gl_sync();
}
void glFinish(void) { glFlush(); }
