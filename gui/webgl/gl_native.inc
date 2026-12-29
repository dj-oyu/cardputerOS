/* Linked draws reuse the original interleaved VBO whenever its layout is
 * exactly the hardware attribute record. Otherwise gather into the unused
 * vertex queue, never into a second GPU allocation. */
void cz_webgl_probe_force_qpu(cz_gl_ctx_t *c, bool force) { c->force_qpu = force; }

/* Only used by the offscreen sweep on aligned, private kernel contexts.
 * Compile/link before selecting the coverage backend. */
void cz_webgl_probe_cpu_coverage(cz_gl_ctx_t *c, bool cpu)
{
    c->emulated = cpu || cz_is_emulated() || (c->w & 7);
}

const float *cz_webgl_probe_z(cz_gl_ctx_t *c) { unpack_z(c, 0, c->w * c->h); return c->z[0]; }

gl_native_stats cz_webgl_probe_native(cz_gl_ctx_t *c, bool reference)
{
    c->reference = reference;
    return c->native;
}

/* Every state/buffer change passes outside() or gl_sync(). Check the
 * complete record interval even for a merge: the next call may overrun. */
static bool extend_stream(cz_gl_ctx_t *c, unsigned first, unsigned count)
{
    if (c->depth_test || first != c->batch_first + c->batch_count ||
        count > c->vert_max - c->batch_count)
        return false;
    sg_binary *b = sg_current();
    if (!b || !native_stream(c, b, first, count, NULL)) return false;
    c->batch_count += count;
    ++c->batch_calls;
    return true;
}

#include "gl_solid.inc"

static const u8 *native_image(void *object, unsigned face, unsigned level, u64 *serial)
{
    gl_image_t *im = &tex_face_chain(object, face)[level];
    *serial = im->serial;
    return tex_native_pixels(im);
}

/* VC4 stores one colour plane per pass. Retarget the final RGBA roots
 * in a private IR copy. Keep the shared compiler cache immutable. */
static sl_native_t *native_output(sg_binary *b, unsigned i)
{
    if (!i) return b->native;
    if (b->mrt_failed & (1u << i)) return NULL;
    if (b->mrt[i-1]) return b->mrt[i-1];
    sl_prog_t p = *b->fs.stage->program;
    if (p.nraw < 2 || p.nraw > SL_NATIVE_WORDS + 16) return NULL;
    sl_native_t *n = cz_malloc(sizeof(*n));
    p.raw = cz_malloc(p.nraw * sizeof(*p.raw));
    if (!n || !p.raw) { cz_free(n); cz_free(p.raw); return NULL; }
    *n = *b->native;
    memcpy(p.raw, b->fs.stage->program->raw, p.nraw * sizeof(*p.raw));
    const i32 *out = b->fs.stage->layout.outputs + 4*i;
    p.raw[p.nraw-2].a = out[3];
    p.raw[p.nraw-1].a = out[0];
    p.raw[p.nraw-1].b = out[1];
    p.raw[p.nraw-1].c = out[2];
    bool ok = sl_native_fragment(&p, &b->fs.stage->layout, b->from, n);
    cz_free(p.raw);
    if (!ok) {
        cz_free(n);
        b->mrt_failed |= 1u << i;
        return NULL;
    }
    return b->mrt[i-1] = n;
}

static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width)
{
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
    if (!indices && c->shader.fullscreen) {
        resolve_clear(c);
        damage_full(c);
        return fullscreen_draw(first, count);
    }
#endif
    bool points = c->mode == GL_POINTS;
    gl_texture_t *t = &c->texture;
    gl_image_t *im = t->framebuffer ? tex_attachment(t) : NULL;
    if (t->framebuffer && (!im || !im->rgba || !im->dma || im->bytes != 4)) return false;
    int w = im ? im->w : c->w, h = im ? im->h : c->h;
    bool partial = c->viewport[0] || c->viewport[1] || c->viewport[2] != w || c->viewport[3] != h;
    unsigned over = 0;
    if (c->blend) {
        if (c->equation != GL_FUNC_ADD || c->dst != GL_ONE_MINUS_SRC_ALPHA ||
            (c->src != GL_SRC_ALPHA && c->src != GL_ONE)) return false;
        over = c->src == GL_ONE ? 1 : 2;
        if (im || c->rgba_default) {
            if (c->eq_alpha != GL_FUNC_ADD || c->dst_alpha != c->dst) return false;
            if (c->src_alpha != c->src) {
                if (over != 2 || c->src_alpha != GL_ONE) return false;
                over = 3;
            }
        }
    }
    unsigned targets = tex_draw_mask(t);
    if (!b || c->emulated || !targets || (targets & ~b->fs.stage->layout.color_mask) ||
        (!points && !b->native) || c->reference || c->failure || c->nverts ||
        /* GL quads start at the bottom, VC4 raster quads at the top. */
        (b->fs.stage->layout.derivatives && (h & 1)) ||
        ((im || c->rgba_default) && !c->mask[3]) ||
        c->msaa4 || c->stencil || (w & 7) || w > 512 || h > 512 ||
        c->offset || write_bits(c) != 65535 || c->range[0] != 0 || c->range[1] != 1 ||
        c->viewport[0] < 0 || c->viewport[1] < 0 || c->viewport[2] <= 0 || c->viewport[3] <= 0 ||
        c->viewport[0] > w - c->viewport[2] || c->viewport[1] > h - c->viewport[3] ||
        (points ? count > c->vert_max / 6 : count % 3 || count > 65535u) ||
        submitting || (frame_owner && frame_owner != c)) return false;
    if (targets != 1) {
        /* No repeated depth/stencil side effects or texture feedback.
         * Validate every pass before the first attachment is touched. */
        if (!im || points || c->depth_test || c->blend || b->fs.stage->layout.nsampler) return false;
        for (unsigned mask = targets; mask; mask &= mask-1) {
            unsigned k = __builtin_ctz(mask);
            gl_image_t *dst = tex_slot(t, t->framebuffer, k);
            if (!dst->dma || !dst->rgba || dst->bytes != 4 || dst->fp ||
                dst->w != w || dst->h != h || !native_output(b, k)) return false;
        }
    }
    int slot = c->depth_test ? texture_depth_slot(c) : -1;
    bool reload = slot >= 0 && (slot || !c->fresh_z);
    if (slot >= 0 && (!c->depth_write || (!slot && c->saved_count) ||
        (c->depth_func != GL_LEQUAL && c->depth_func != GL_LESS))) return false;
    /* FX face bits use the same inverted viewport Y as the classic GL path.
     * Sprite expansion produces triangles but points are never face culled. */
    u8 faces = 3;
    if (!points && c->cull_back) {
        if (c->cull == GL_FRONT_AND_BACK) return true;
        faces = (c->cull == GL_BACK) == (c->front == GL_CCW) ? 1 : 2;
    }
    if (points && !b->sprite_tried) {
        sl_native_t *n = cz_calloc(1, sizeof(*n));
        if (!n) return false;
        b->sprite_tried = true;
        if (sl_native_sprite(b->vs.stage->program, &b->vs.stage->layout, n) &&
            sl_native_fragment(b->fs.stage->program, &b->fs.stage->layout, b->from, n))
            b->sprite = n;
        else cz_free(n);
    }
    sl_native_t *program = points ? b->sprite : b->native;
    if (!program) return false;
    cz_v3d_batch_t atlas[SL_NATIVE_TEXTURES];
    unsigned textures = b->fs.stage->layout.nsampler;
    if (textures > SL_NATIVE_TEXTURES) return false;
    for (unsigned j = 0; j < textures; j++) {
        unsigned unit = b->units[j];
        if (unit >= TEX_UNITS) return false;
        bool cube = (b->fs.stage->layout.cube_mask >> j) & 1u;
        bool array = (b->fs.stage->layout.array_mask >> j) & 1u;
        bool volume = (b->fs.stage->layout.volume_mask >> j) & 1u;
        unsigned name = array ? t->array_bound[unit] : volume ? t->volume_bound[unit] :
                        cube ? t->cube_bound[unit] : t->bound[unit];
        gl_texobj_t *tex = &c->texture.obj[name];
        const gl_sampler_t *filter = tex_sampler(&c->texture, unit, tex);
        gl_image_t *im = &tex->image[0];
        if (tex->base_level || tex->max_level < TEX_LEVELS - 1 || filter->min_lod > 0 ||
            filter->max_lod < TEX_LEVELS - 1 || filter->compare_mode != GL_NONE) return false;
        int slice = 0;
        if (volume || array) {
            /* No Z filtering or mip selection. Keep CPU slice semantics and
             * let the TMU consume the original contiguous XY image. */
            if (!t->volume_ready[unit] || im->depth < 1 || im->fp || im->bytes != 4 ||
                filter->min != filter->mag || (filter->min != GL_NEAREST &&
                !(array && filter->min == GL_LINEAR))) return false;
            unsigned selector = program->layer_selector[j];
            u32 bits = selector ? b->values[1][selector-1] : program->layer_bits[j];
            float z;
            memcpy(&z, &bits, sizeof(z));
            if (!isfinite(z)) return false;
            float layer = array ? CZ_MIN(CZ_MAX(z,0), im->depth-1) + .5f :
                                  tex_wrap(z, filter->wrap_r)*im->depth;
            slice = tex_index((int)floorf(layer), im->depth, filter->wrap_r);
        }
        if (im->fp && (filter->min != GL_NEAREST || filter->mag != GL_NEAREST)) return false;
        if (!tex_native_pixels(im) || (cube && (!tex->extra || im->w != im->h))) return false;
        unsigned min;
        switch (filter->min) { /* AG100-R table 19 */
        case GL_LINEAR: min = 0; break;
        case GL_NEAREST: min = 1; break;
        case GL_NEAREST_MIPMAP_NEAREST: min = 2; break;
        case GL_NEAREST_MIPMAP_LINEAR: min = 3; break;
        case GL_LINEAR_MIPMAP_NEAREST: min = 4; break;
        case GL_LINEAR_MIPMAP_LINEAR: min = 5; break;
        default: return false;
        }
        unsigned last = 0;
        int w = im->w, h = im->h;
        for (;;) {
            for (unsigned face = 0; face < (cube ? 6u : 1u); ++face) {
                gl_image_t *level = &tex_face_chain(tex, face)[last];
                if (level->fp != im->fp || !tex_native_pixels(level) || level->w != w || level->h != h ||
                    level->format != im->format) return false;
            }
            if (min < 2 || (w == 1 && h == 1) ||
                (tex->immutable && last + 1 >= (unsigned)tex->immutable)) break;
            if (++last == TEX_LEVELS) return false;
            w = tex_half(w);
            h = tex_half(h);
        }
        atlas[j] = (cz_v3d_batch_t){
            .pixels = tex_native_pixels(im) + (size_t)slice * im->w * im->h * 4,
            .width = im->w, .height = im->h, .bytes = 4,
            .serial = im->serial + slice, .dirty = tex->dirty, .cube = cube, .last_level = last,
            .object = tex, .image = native_image,
            .mode = batch_wrap(filter->wrap_s) | (batch_wrap(filter->wrap_t) << 2) |
                    (min << 4) | ((filter->mag == GL_NEAREST) << 7)
        };
    }
    unsigned vertex_stride = 32;
    const float *stream = indices || points ? NULL : native_stream(c, b, first, count, &vertex_stride);
    /* Delay a depth-tested VBO until the next barrier so the application
     * can discard tile depth before it is spilled to DRAM. Never merge these
     * draws. Color-only ranges queue only if another triangle fits. */
    if (!im && stream && !c->draining && !textures && !c->rgba_default &&
        (c->depth_test || (count + 3 <= c->vert_max && native_stream(c, b, first, count + 3, NULL)))) {
        c->batch_first = first;
        c->batch_count = count;
        c->batch_calls = 1;
        return true;
    }
    if (!stream) {
        /* A replay outside glBegin must go through arrays_draw before
         * gathering individual attributes or using software fallback. */
        if (c->draining && !c->in_begin) return false;
        /* Only direct VBO records bypass the software queue capacity. */
        if (!points && count > c->vert_max) return false;
        float *packed = (float *)c->queue;
        unsigned stride = points ? 48 : 8;
        for (unsigned i = 0; i < count; ++i) {
            float *dst = packed + i * stride;
            memset(dst, 0, 32);
            unsigned element = indices ? arrays_index(indices, width, i) : first + i;
            if (!stage_inputs(b, dst, element)) return false;
            if (points) {
                static const i8 corners[6][2] = {{-1,-1},{-1,1},{1,1},{-1,-1},{1,1},{1,-1}};
                for (int k = 0; k < 6; ++k) {
                    if (k) memcpy(dst + k*8, dst, 6*sizeof(float));
                    dst[k*8+6] = corners[k][0];
                    dst[k*8+7] = corners[k][1];
                }
            }
        }
        if (points) count *= 6;
        stream = packed;
    }
    if (!over && !im && !partial && !c->force_qpu && !c->scissor && vertex_stride == 32 && !points && count == 6 && !textures && !c->depth_test &&
        !c->rgba_default && !c->cull_back && native_solid_rect(c, b, stream)) {
        c->submitted += 2;
        damage_stream(c, b, stream, count, vertex_stride);
        ++c->native.rectangles;
        return true;
    }
    bool keep_depth = slot >= 0 && (reload || !c->discard_depth);
    if (keep_depth && !c->z[slot] && !storage(c, slot, -1, w*h)) return true;
    cz_v3d_linked_draw_t d = {
        .program=program, .source_over=over, .vertex_uniform_count=b->vs.stage->program->uniforms,
        .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
        .vertices=stream, .vertex_stride=vertex_stride, .count=count, .width=w, .height=h, .out=c->out,
        .vp_x=c->viewport[0], .vp_y=h-c->viewport[1]-c->viewport[3],
        .vp_w=c->viewport[2], .vp_h=c->viewport[3],
        .clear=c->background, .depth=slot >= 0, .packed_depth=true, .reload_depth=reload, .lequal=c->depth_func == GL_LEQUAL,
        .depth_out=keep_depth ? c->z[slot] : NULL, .texture=textures ? atlas : NULL,
        .rgba=im || c->rgba_default, .clear_rgba=c->clear_rgba,
        .texture_count=textures, .faces=faces, .retain=im || !c->solid
    };
    if (c->scissor && !cz_v3d_linked_scissor(&d, c->box)) return true;
    /* GL images are bottom-up, the rasterizer writes top-down. Avoid
     * quantizing the low colour bits and alpha during the row reversal. */
    float *surface = NULL;
    if (im) {
        surface = gl_depth_plane(w*h);
        if (!surface) return false;
        d.out = (u16 *)surface;
    }
    if (reload && !c->packed_z[slot]) {
        for (int i = 0; i < w*h; ++i) {
            u32 zs = (u32)(sat(c->z[slot][i]) * 16777215.f) << 8;
            memcpy(c->z[slot] + i, &zs, sizeof zs);
        }
        c->packed_z[slot] = true;
    }
    int rc = 0;
    unsigned passes = 0;
    for (unsigned mask = targets; mask; mask &= mask-1) {
        unsigned k = __builtin_ctz(mask);
        if (im) {
            im = tex_slot(t, t->framebuffer, k);
            if (k) d.program = b->mrt[k-1];
            for (int y = 0; y < h; ++y)
                memcpy(surface + y*w, im->rgba + 4*(h-1-y)*w, 4*w);
        }
        submitting = c;
        rc = cz_v3d_submit_linked(&d);
        submitting = NULL;
        cz_waitq_wake_all(&frame_events);
        if (rc) break;
        ++passes;
        if (im) {
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    tex_write(im, x, h-1-y, (u8 *)(surface + y*w + x));
            im->serial = ++image_serial;
            unsigned id = t->fb[t->framebuffer].slot[k].tex;
            if (id) t->obj[id].dirty.base = 0;
        }
    }
    if (surface) gl_depth_release(surface);
    c->native.error = rc;
    if (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM) return false;
    if (rc < 0) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return true;
    }
    for (unsigned j = 0; j < textures; ++j) {
        if (atlas[j].cube) continue;
        gl_texobj_t *tex = atlas[j].object;
        if (tex->image[0].serial == atlas[j].serial) tex->dirty.base = 0;
    }
    if (keep_depth) c->packed_z[slot] = true;
    if (!im) {
        if (points || partial) damage_full(c);
        else damage_stream(c, b, stream, count, vertex_stride);
        c->pending_clear = false;
        c->solid = false;
    }
    if (slot == 0) {
        c->fresh_z = false;
        c->saved_count = 0;
    }
    c->submitted += count / 3;
    unsigned calls = c->draining ? c->batch_calls : 1;
    c->native.draws += calls;
    c->native.submits += passes;
    if (stream != (const float *)c->queue) c->native.direct += calls;
    c->native.cs = program->cs.words;
    c->native.vs = program->vs.words;
    c->native.fs = program->fs.words;
    return true;
}
