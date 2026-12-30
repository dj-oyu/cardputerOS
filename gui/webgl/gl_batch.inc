/* One atlas, no depth or stencil. Retained targets reload each RGB565
 * tile. Multisampling requires a full clear to start a new sample set. */
#include <cz/v3d_batch.h>

static unsigned batch_wrap(int mode)
{
    return mode == GL_REPEAT ? 0u : mode == GL_CLAMP_TO_EDGE ? 1u : 2u;
}

static bool web_batch(cz_gl_ctx_t *c, unsigned count)
{
    _Static_assert(sizeof(screen_vertex) == 36, "NV RGBA/ST stride");
    if ((!c->solid && (c->msaa4 || (c->w & 1))) || write_bits(c) != 65535 || cz_platform() != CZ_PLATFORM_HW)
        return false;
    if (c->blend && (c->equation != GL_FUNC_ADD || c->dst != GL_ONE_MINUS_SRC_ALPHA ||
                     (c->src != GL_ONE && c->src != GL_SRC_ALPHA)))
        return false;
    bool program = shader_bound();
    if (!program && c->texture.env != GL_MODULATE)
        return false;
    int unit = program ? shader_sampler(0) : c->texture.enabled ? c->texture.active : -1;
    if (unit < 0 || unit >= TEX_UNITS)
        return false;
    if (program && (shader_volume(0) || shader_cube(0))) return false;
    gl_texobj_t *tex = &c->texture.obj[c->texture.bound[unit]];
    const gl_sampler_t *sampler = tex_sampler(&c->texture, unit, tex);
    gl_image_t *im = &tex->image[0];
    if (tex->base_level || sampler->min_lod > 0 || sampler->max_lod < 0 || im->format == GL_RED ||
        !im->rgba || im->fp || (im->bytes != 4 && (im->bytes != 1 || program)) ||
        (sampler->min != GL_LINEAR && sampler->min != GL_NEAREST))
        return false;
    int x0 = 0, y0 = 0, x1 = c->w, y1 = c->h;
    if (c->scissor) {
        x0 = CZ_MAX(0, c->box[0]);
        y0 = CZ_MAX(0, c->box[1]);
        x1 = CZ_MIN(c->w, (i64)c->box[0] + c->box[2]);
        y1 = CZ_MIN(c->h, (i64)c->box[1] + c->box[3]);
        if (x1 <= x0 || y1 <= y0)
            return true;
    }
    cz_v3d_batch_t b = {
        .vertices = c->queue, .retain = !c->solid, .x = x0, .y = c->h - y1, .w = x1-x0, .h = y1-y0,
        .blend = !c->blend ? CZ_V3D_BATCH_REPLACE :
                 c->src == GL_ONE ? CZ_V3D_BATCH_PREMUL : CZ_V3D_BATCH_STRAIGHT,
        .pixels = im->rgba, .serial = im->serial, .width = im->w, .height = im->h, .bytes = im->bytes,
        .mode = batch_wrap(sampler->wrap_s) | (batch_wrap(sampler->wrap_t) << 2) |
                ((sampler->min == GL_NEAREST) << 4) | ((sampler->mag == GL_NEAREST) << 7)
    };
    cz_v3d_frame_t f = {.w = c->w, .h = c->h, .out_rgb565 = c->out, .count = count,
                        .clear_rgb565 = c->background, .mode = CZ_V3D_PRIM_TRIANGLES, .store_ms = true,
                        .msaa4 = c->msaa4};
    int rc = cz_v3d_submit_batch(&f, &b);
    if (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM)
        return false;
    c->solid = false;
    if (rc < 0) {
        c->failure = rc;
        gl_error(GL_INVALID_OPERATION);
    } else {
        c->submitted += count / 3;
    }
    return true;
}

static bool web_stencil(cz_gl_ctx_t *c, unsigned count)
{
    if (cz_platform() != CZ_PLATFORM_HW || write_bits(c) || c->scissor ||
        c->sfunc != GL_ALWAYS || c->back_func != GL_ALWAYS ||
        c->swrite != 255 || c->back_write != 255 || c->sops[2] != c->back_ops[2] ||
        (c->sops[2] == GL_REPLACE && c->sref != c->back_ref))
        return false;
    unsigned op;
    switch (c->sops[2]) {
    case GL_ZERO: op = 0; break;
    case GL_REPLACE: op = 2; break;
    case GL_INCR: op = 3; break;
    case GL_DECR: op = 4; break;
    case GL_INVERT: op = 5; break;
    case GL_INCR_WRAP: op = 6; break;
    case GL_DECR_WRAP: op = 7; break;
    default: return false;
    }
    int pixels = c->w * c->h;
    if (!storage(c, -1, 0, pixels)) return true;
    u8 *st = c->st[0];
    for (int i = 1; i < pixels; i++)
        if (st[i] != st[0]) return false;
    cz_v3d_batch_t b = {.vertices = c->queue, .w = c->w, .h = c->h, .stencil = st,
                        .initial = st[0], .op = op, .ref = c->sref};
    cz_v3d_frame_t f = {.w = c->w, .h = c->h, .out_rgb565 = c->out, .count = count};
    int rc = cz_v3d_submit_batch(&f, &b);
    if (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM) return false;
    if (rc < 0) {
        c->failure = rc;
        gl_error(GL_INVALID_OPERATION);
    } else {
        c->submitted += count / 3;
    }
    return true;
}
