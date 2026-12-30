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
    if (c->stencil || (c->msaa4 && !resolve_candidate(c)) || c->batch_count >= c->vert_max ||
        count > c->vert_max - c->batch_count)
        return false;
    if (first != c->batch_first + c->batch_count) {
        /* Promote a previously contiguous range only when needed. */
        if (!append_indices(c, first, count, NULL, 0)) return false;
        for (unsigned i = 0; i < c->batch_count - count; ++i)
            c->batch_indices[i] = c->batch_first + i;
        return true;
    }
    sg_binary *b = sg_current();
    if (!b || !native_stream(c, b, first, count, NULL)) return false;
    c->batch_count += count;
    ++c->batch_calls;
    return true;
}

#include "gl_solid.inc"
#include "gl_native_store.inc"
#include "gl_native_zs.inc"
#include "gl_pitched.inc"
#include "gl_native_samples.inc"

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

/* A link may be used by different VAOs. If any instance column
 * becomes per-vertex, switch this private executable (and its fragment
 * variants) to the full VPM layout once. Never change the link cache. */
static bool native_choose_inputs(sg_binary *b, sl_native_t *program)
{
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        unsigned slot = s->result - 1;
        if (slot >= 32) return false;
        if (!(program->instance_mask & (1u << slot))) continue;
        for (int col = 0; col < sg_columns(s->type); ++col) {
            unsigned loc = s->location + col;
            if (loc >= ARR_ATTRIBUTES) return false;
            gl_array_source_t *a = &g_ctx->arrays.attrib[loc];
            if (!a->enabled || a->divisor) continue;
            sl_native_t *n = cz_calloc(1, sizeof(*n));
            if (!n) return false;
            bool ok = sl_native_vertex_vpm(b->vs.stage->program, &b->vs.stage->layout,
                                           n, program->sprites);
            if (ok) {
                sl_native_t *variants[] = {program, b->hdr, b->sample_mask,
                                           b->mrt[0], b->mrt[1], b->mrt[2]};
                for (unsigned j = 0; j < CZ_ARRAY_SIZE(variants); ++j) {
                    sl_native_t *v = variants[j];
                    if (!v || v->sprites != program->sprites) continue;
                    v->cs = n->cs;
                    v->vs = n->vs;
                    v->attribute_words = n->attribute_words;
                    v->instance_mask = 0;
                }
            }
            cz_free(n);
            return ok;
        }
    }
    return true;
}

/* Every instance has a separate submission. A divisor or a disabled
 * array guarantees a constant column throughout it. Never promote a
 * per-vertex column just because the shader declared it as a matrix. */
static bool native_wide_inputs(sg_binary *b, u32 mask, const u8 rows[32],
                               float *dst, float *instance, unsigned element)
{
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        int cols = sg_columns(s->type), width = sg_width(s->type) / cols;
        if (width < 1 || width > 4) return false;
        for (int col = 0; col < cols; ++col) {
            unsigned slot = s->result - 1 + col * width, loc = s->location + col;
            if (slot > 32u - width || loc >= ARR_ATTRIBUTES) return false;
            float v[4];
            if (mask & (1u << slot)) {
                if (!instance) continue;
                gl_array_source_t *a = &g_ctx->arrays.attrib[loc];
                if (a->enabled && !a->divisor) return false;
                if (!arrays_attrib(loc, 0, v)) return false;
                memcpy(instance + slot, v, width * sizeof(float));
            } else {
                if (rows[slot] > 8u - width || !arrays_attrib(loc, element, v)) return false;
                memcpy(dst + rows[slot], v, width * sizeof(float));
            }
        }
    }
    return true;
}

#include "gl_pretransform.inc"

/* Evaluate the expensive part once per input vertex. The ordinary queue
 * is idle while draining a packed batch, including during GPU execution.
 * The original stream remains available for fallback. */
static bool native_share_vertices(cz_gl_ctx_t *c, sg_binary *b, cz_v3d_linked_draw_t *d)
{
    if (!c->buffers_only || c->nverts || d->program != b->native ||
        d->indices || d->instance || d->texture_count || d->direct ||
        d->vertices == (const float *)c->queue || d->line_width ||
        d->program->sprites || d->program->vary > 8 ||
        d->program->vs.words < 100 || d->count < 96) return false;
    unsigned stride = CZ_MAX(8u, 4u + d->program->vary) * sizeof(float);
    if (d->count > c->vert_max * sizeof(*c->queue) / stride) return false;
    float *shared = (float *)c->queue;
    if (!gl_pretransform(b, d, shared)) return false;
    if (!b->shared_vertex) {
        sl_native_t *p = cz_malloc(sizeof(*p));
        if (!p) return false;
        *p = *d->program;
        if (!sl_native_prevertex(p, false)) {
            cz_free(p);
            return false;
        }
        b->shared_vertex = p;
    }
    d->program = b->shared_vertex;
    d->vertices = shared;
    d->vertex_stride = stride;
    return true;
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
    bool expand = !points && c->mode != GL_TRIANGLES;
    bool lines = c->mode == GL_LINES || c->mode == GL_LINE_STRIP || c->mode == GL_LINE_LOOP;
    unsigned original = count;
    if (lines) {
        if (count < 2) return true;
        if (count > c->vert_max || !(c->width >= 1 && c->width <= 64)) return false;
        count = c->mode == GL_LINES ? count & ~1u : 2*(count - (c->mode == GL_LINE_STRIP));
    } else if (expand) {
        if (count < 3 || count > c->vert_max) return false;
        count = c->mode == GL_QUADS ? count/4*6 : (count-2)*3;
        if (!count || count > c->vert_max) return false;
    } else if (!points) {
        count -= count % 3;
        if (!count) return true;
    }
    gl_texture_t *t = &c->texture;
    gl_image_t *im = t->framebuffer ? tex_attachment(t) : NULL;
    if (t->framebuffer && (!im || !im->rgba || !im->dma || im->bytes != 4)) return false;
    int w = im ? im->w : c->w, h = im ? im->h : c->h;
    int st = c->stencil ? texture_stencil_slot(c) : -1;
    bool msaa = c->msaa4 && !im;
    /* The resolved MS store has no way to restore individual samples. */
    if (msaa && c->rgba_default && !c->buffers_only) return false;
    bool retained = msaa && (!c->solid || c->blend || st >= 0 || sample_active(c) ||
                             (w & 7));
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
    if (!b || (c->emulated && (!(c->w & 7) || cz_is_emulated())) || !targets || (targets & ~b->fs.stage->layout.color_mask) ||
        (!points && !b->native) || c->reference || c->failure || c->nverts ||
        ((im || c->rgba_default) && !c->mask[3]) ||
        w > 512 || h > 512 ||
        c->offset || write_bits(c) != 65535 || c->range[0] != 0 || c->range[1] != 1 ||
        c->viewport[0] < 0 || c->viewport[1] < 0 || c->viewport[2] <= 0 || c->viewport[3] <= 0 ||
        c->viewport[0] > w - c->viewport[2] || c->viewport[1] > h - c->viewport[3] ||
        (points ? count > c->vert_max / 6 : count % (lines ? 2u : 3u) || count > 65535u) ||
        submitting || (frame_owner && frame_owner != c)) return false;
    if (targets != 1) {
        /* No repeated depth/stencil side effects or texture feedback.
         * Validate every pass before the first attachment is touched. */
        if (!im || points || b->fs.stage->layout.volume_mask || b->fs.stage->layout.array_mask) return false;
        for (unsigned mask = targets; mask; mask &= mask-1) {
            unsigned k = __builtin_ctz(mask);
            gl_image_t *dst = tex_slot(t, t->framebuffer, k);
            if (!dst->dma || !dst->rgba || dst->bytes != 4 || dst->fp ||
                dst->w != w || dst->h != h || !native_output(b, k)) return false;
        }
    }
    int slot = c->depth_test ? texture_depth_slot(c) : -1;
    bool reload = st >= 0 || (slot >= 0 && (slot || !c->fresh_z));
    if (slot == 0 && c->saved_count) return false;
    if (msaa && slot >= 0 && (reload || (c->depth_write && !c->discard_depth))) retained = true;
    /* FX face bits use the same inverted viewport Y as the classic GL path.
     * Sprite expansion produces triangles but points are never face culled. */
    u8 faces = 3;
    if (!points && !lines && c->cull_back) {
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
    if (!program || (program->instance_mask && !native_choose_inputs(b, program))) return false;
    sl_native_plane_t planes[SL_NATIVE_TEXTURES];
    sl_native_image_t shape[SL_NATIVE_TEXTURES] = {{0}};
    bool hdr = !program->fs.words;
    bool direct_ok = !points && !(b->fs.stage->layout.cube_mask);
    cz_v3d_batch_t atlas[SL_NATIVE_TEXTURES];
    unsigned textures = b->fs.stage->layout.nsampler;
    if (textures > SL_NATIVE_TEXTURES) return false;
    unsigned descriptors = textures;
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
        if (tex->base_level > tex_last(tex) || filter->compare_mode != GL_NONE) return false;
        int level = tex->base_level;
        int mode = filter->min;
        gl_image_t *im = &tex->image[level];
        bool explicit_lod = (program->lod_mask >> j) & 1u;
        bool single_level = mode == filter->mag && (mode == GL_NEAREST || mode == GL_LINEAR);
        bool implicit_lod = (program->implicit_mask >> j) & 1u;
        float fraction = 0;
        if ((!explicit_lod || program->lod_selector[j] != 255) &&
            (!implicit_lod || (!cube && (volume || array || im->fp || im->bytes != 4 || hdr) &&
                               program->gradient[j] != 255)) &&
            (explicit_lod || (implicit_lod && !single_level))) {
            float lod = 0;
            if (explicit_lod) {
                unsigned selector = program->lod_selector[j];
                u32 bits = selector ? b->values[1][selector-1] : program->lod_bits[j];
                memcpy(&lod,&bits,sizeof lod);
                if (!isfinite(lod)) lod = 0;
                lod = CZ_MIN(CZ_MAX(lod,filter->min_lod),filter->max_lod);
            }
            if (implicit_lod) {
                float sum[3] = {0};
                float scale[3] = {im->w, im->h, array ? 0 : im->depth};
                for (unsigned k=0; k<3; ++k) {
                    unsigned axis = (program->gradient[j] >> (2*k)) & 3u;
                    if (axis > 2) return false;
                    sum[axis] += scale[k]*scale[k];
                }
                float rho2 = CZ_MAX(sum[1],sum[2]);
                float gradient = rho2 > 0 ? .5f*log2f(rho2) : -1000.f;
                gradient = CZ_MIN(CZ_MAX(gradient,filter->min_lod),filter->max_lod);
                if (explicit_lod && lod != gradient && !single_level) return false;
                lod = gradient;
            }
            hdr = true;
            mode = lod > 0 ? filter->min : filter->mag;
            if (mode >= GL_NEAREST_MIPMAP_NEAREST) {
                int end = level;
                int n = CZ_MAX(im->w,im->h);
                if (volume) n = CZ_MAX(n,im->depth);
                while (n > 1 && end < tex_last(tex)) { ++end; n >>= 1; }
                lod = CZ_MIN(CZ_MAX(lod,0),end-level);
                bool blend = mode == GL_LINEAR_MIPMAP_LINEAR || mode == GL_NEAREST_MIPMAP_LINEAR;
                int relative = blend ? (int)lod : (int)(lod+.5f);
                if (blend) fraction = lod - relative;
                level += relative;
                im = &tex->image[level];
                mode = mode == GL_LINEAR_MIPMAP_NEAREST || mode == GL_LINEAR_MIPMAP_LINEAR ?
                       GL_LINEAR : GL_NEAREST;
            }
            single_level = true;
        } else if (level || tex->max_level < TEX_LEVELS-1 || filter->min_lod > 0 ||
                   filter->max_lod < TEX_LEVELS-1) {
            if (!single_level) return false;
            hdr = true;
        }
        /* Fixed Z can use a tiled 2D view. Per-lane Z and floating
         * inputs can instead fetch bounded linear addresses. If any
         * sampler requires that path, describe all of them together. */
        if ((volume || array) && (!t->volume_ready[unit] || im->depth < 1)) return false;
        if (im->fp && !im->fp_packed && (volume || array || filter->min != GL_NEAREST ||
            filter->mag != GL_NEAREST || !tex_native_pixels(im))) hdr = true;
        if (volume && filter->min == GL_LINEAR) hdr = true;
        int depth = volume || array ? im->depth : 1;
        int bytes = im->fp_packed ? 4 : im->bytes;
        int fp = im->fp_packed ? 0 : im->fp;
        int components = im->fp_packed || im->format == GL_RGBA ? 4 :
                         im->format == GL_RGB ? 3 : im->format == GL_RG ? 2 :
                         im->format == GL_RED ? 1 : 0;
        unsigned channels = SL_CHANNELS_RGB;
        if (!im->fp_packed) {
            if (im->format == GL_ALPHA) { channels = SL_CHANNELS_ALPHA; components = 1; }
            if (im->format == GL_LUMINANCE || im->format == GL_LUMINANCE_ALPHA) {
                channels = SL_CHANNELS_LUMINANCE;
                components = im->format == GL_LUMINANCE ? 1 : 2;
            }
            if (im->format == GL_RGB && !fp && bytes == 2) channels = SL_CHANNELS_565;
        }
        if (bytes != 4) hdr = true;
        if (!im->rgba || !components || !single_level || (fp && bytes != fp*components))
            direct_ok = false;
        if (direct_ok) {
            shape[j] = (sl_native_image_t){.w=im->w, .h=im->h, .depth=depth, .array=array,
                .word_bytes=bytes, .linear=mode == GL_LINEAR, .fp=fp, .components=components, .channels=channels};
            int wraps[3] = {filter->wrap_s,filter->wrap_t,filter->wrap_r};
            for (int i=0; i<3; ++i)
                shape[j].wrap[i] = wraps[i] == GL_REPEAT ? SL_AXIS_REPEAT :
                                  wraps[i] == GL_MIRRORED_REPEAT ? SL_AXIS_MIRROR : SL_AXIS_CLAMP;
            planes[j] = (sl_native_plane_t){im->rgba, ((u32)im->w*im->h*depth*bytes+3) & ~3u};
            if (fraction > 0) {
                if (descriptors == SL_NATIVE_TEXTURES || level >= tex_last(tex)) return false;
                const gl_image_t *next = &tex->image[level+1];
                if (!next->rgba || next->bytes != im->bytes || next->fp != im->fp ||
                    next->fp_packed != im->fp_packed || next->format != im->format) return false;
                unsigned idx = descriptors++;
                shape[idx] = shape[j];
                shape[idx].w = next->w;
                shape[idx].h = next->h;
                shape[idx].depth = volume || array ? next->depth : 1;
                shape[j].next_mip = idx+1;
                shape[j].fraction = fraction;
                planes[idx] = (sl_native_plane_t){next->rgba,
                    ((u32)next->w*next->h*shape[idx].depth*bytes+3) & ~3u};
            }
        }
        if (hdr) continue;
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
    /* Per-output specializations share the original sampler descriptors.
     * A lazily replaced FS may use a different TMU layout. */
    if (targets != 1 && (hdr || program != b->native)) return false;
    if (hdr) {
        if (!direct_ok || !textures) return false;
        if (!b->hdr || memcmp(b->hdr->direct,shape,sizeof(shape))) {
            sl_native_t *n = cz_malloc(sizeof(*n));
            if (!n) return false;
            *n = *program;
            if (!sl_native_direct(b->fs.stage->program,&b->fs.stage->layout,b->from,n,shape)) {
                cz_free(n);
                return false;
            }
            cz_free(b->hdr);
            b->hdr = n;
        }
        program = b->hdr;
    }
    if (!program->fs.words) return false;
    unsigned vertex_stride = 32;
    u32 spill = program->instance_mask;
    float instance[32];
    u8 rows[32];
    if (spill) {
        memset(instance, 0, sizeof(instance));
        unsigned row = 0;
        for (unsigned i = 0; i < 32; ++i)
            if (!(spill & (1u << i))) rows[i] = row++;
    }
    const float *stream = NULL;
    if (c->draining && c->packed_words) {
        stream = c->batch_packed;
        vertex_stride = c->packed_words * sizeof(float);
    } else if (!indices && !points && !expand && !spill) {
        stream = native_stream(c, b, first, count, &vertex_stride);
    }
    /* With stable program, textures and draw state the tile list preserves
     * triangle order (including depth testing). Keep contiguous records
     * zero-copy. Small split VBOs and indexed draws gather once on flush. */
    bool small = count <= 36 && !im && (!msaa || resolve_candidate(c)) && !c->stencil && !spill &&
                 !c->draining && c->mode == GL_TRIANGLES && !c->arrays.instance;
    if (small && !stream && append_indices(c, first, count, indices, width)) return true;
    if (!im && stream && !c->draining &&
        /* A later draw can reuse the final VBO range with a new transform. */
        (small ||
         (!textures && !c->rgba_default &&
          (c->depth_test || (count + 3 <= c->vert_max && native_stream(c, b, first, count + 3, NULL)))))) {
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
        unsigned words = CZ_MAX(8u, (unsigned)program->attribute_words);
        unsigned stride = points ? 6*words : words;
        if (count > (size_t)c->vert_max * sizeof(*c->queue) / (stride * sizeof(float))) return false;
        vertex_stride = words * sizeof(float);
        for (unsigned i = 0; i < count; ++i) {
            float *dst = packed + i * stride;
            memset(dst, 0, vertex_stride);
            unsigned j = i;
            if (lines) {
                if (c->mode != GL_LINES) {
                    j = i/2 + i%2;
                    if (j == original) j = 0;
                }
            } else if (expand) {
                unsigned tri = i/3, corner = i%3;
                if (c->mode == GL_TRIANGLE_FAN) j = corner ? tri + corner : 0;
                else if (c->mode == GL_TRIANGLE_STRIP)
                    j = tri + (corner == 2 ? 2 : (corner ^ (tri & 1)));
                else {
                    static const u8 quad[] = {0,1,2,0,2,3};
                    j = i/6*4 + quad[i%6];
                }
            }
            unsigned element = indices ? arrays_index(indices, width, j) : first + j;
            if (spill) {
                if (!native_wide_inputs(b, spill, rows, dst, i ? NULL : instance, element)) return false;
            } else if (!stage_inputs(b, dst, element)) return false;
            if (points) {
                static const i8 corners[6][2] = {{-1,-1},{-1,1},{1,1},{-1,-1},{1,1},{1,-1}};
                for (int k = 0; k < 6; ++k) {
                    float *corner = dst + k*words;
                    if (k) memcpy(corner, dst, (words-2)*sizeof(float));
                    corner[words-2] = corners[k][0];
                    corner[words-1] = corners[k][1];
                }
            }
        }
        if (points) count *= 6;
        stream = packed;
    }
    /* Browser surfaces without retained samples may downgrade before the
     * first store if a state change or a capacity limit split the batch.
     * Keep depth for the remainder of the frame in that case. */
    if (retained && c->buffers_only && !sample_active(c)) {
        c->msaa4 = msaa = retained = false;
    }
    if (msaa && c->rgba_default && retained) return false;
    struct uniform_runs *runs = c->draining ? c->runs : NULL;
    bool ranged = runs && runs->n;
    if (!ranged && !msaa && st < 0 && !expand && !over && !im && !partial && !c->force_qpu && !c->scissor && vertex_stride == 32 && !points && count == 6 && !textures && !c->depth_test &&
        !c->rgba_default && !c->cull_back && !spill && native_solid_rect(c, b, stream)) {
        c->submitted += 2;
        damage_stream(c, b, stream, count, vertex_stride);
        ++c->native.rectangles;
        return true;
    }
    bool keep_depth = slot >= 0 && (reload || (c->depth_write && !c->discard_depth));
    if (st >= 0 && !c->st[st] && !storage(c, -1, st, w*h)) return true;
    if (keep_depth && !c->z[slot] && !storage(c, slot, -1, w*h)) return true;
    cz_v3d_linked_draw_t d = {
        .ranges=ranged ? runs->range : NULL, .range_count=ranged ? runs->n : 0,
        .line_width=lines ? c->width : 0, .instance=spill ? instance : NULL,
        .program=program, .source_over=over, .vertex_uniform_count=b->vs.stage->program->uniforms,
        .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
        .vertices=stream, .vertex_stride=vertex_stride, .count=count, .width=w, .height=h, .out=c->out,
        .vp_x=c->viewport[0], .vp_y=h-c->viewport[1]-c->viewport[3],
        .vp_w=c->viewport[2], .vp_h=c->viewport[3],
        .clear=c->background, .depth=slot >= 0 || st >= 0, .packed_depth=true, .reload_depth=reload,
        .depth_func=slot < 0 ? 8 : c->depth_func - GL_NEVER + 1,
        .depth_read_only=slot < 0 || !c->depth_write, .msaa4=msaa,
        .depth_out=keep_depth ? c->z[slot] : NULL, .texture=textures && !hdr ? atlas : NULL,
        .direct=hdr ? planes : NULL,
        .rgba=im || c->rgba_default, .clear_rgba=c->clear_rgba,
        .texture_count=hdr ? 0 : textures, .faces=faces, .retain=im || !c->solid
    };
    if (c->scissor && !cz_v3d_linked_scissor(&d, c->box)) return true;
    if (retained) return native_samples(c,b,&d,slot,st);
    if (ranged && !im && st < 0 && !c->layer) native_share_vertices(c, b, &d);
    /* GL images are bottom-up, the rasterizer writes top-down. Avoid
     * quantizing the low colour bits and alpha during the row reversal. */
    float *surface = NULL;
    if (im) {
        surface = gl_depth_plane(w*h);
        if (!surface) return false;
        d.out = (u16 *)surface;
    }
    /* Every colour pass needs the original depth. Only the last pass
     * commits its result, so equal-depth fragments behave like one draw. */
    float *scratch_z = NULL;
    if (reload && (targets & (targets-1))) {
        scratch_z = gl_depth_plane(w*h);
        if (!scratch_z) { gl_depth_release(surface); return false; }
    }
    float *stencil_only = NULL;
    if (st >= 0 && slot < 0) {
        stencil_only = gl_depth_plane(w*h);
        if (!stencil_only) {
            if (surface) gl_depth_release(surface);
            if (scratch_z) gl_depth_release(scratch_z);
            return false;
        }
        memset(stencil_only, 0, w*h*sizeof(float));
        d.depth_out = stencil_only;
    }
    if (slot >= 0 && reload && !c->packed_z[slot]) {
        for (int i = 0; i < w*h; ++i) {
            u32 zs = (u32)(sat(c->z[slot][i]) * 16777215.f) << 8;
            memcpy(c->z[slot] + i, &zs, sizeof zs);
        }
        c->packed_z[slot] = true;
    }
    float *original_zs = d.depth_out;
    if (st >= 0) {
        native_stencil_setup(&d,c);
        native_stencil_pack(original_zs,c->st[st],w*h);
    }
    int rc = 0;
    unsigned passes = 0;
    for (unsigned mask = targets; mask; mask &= mask-1) {
        unsigned k = __builtin_ctz(mask);
        if (scratch_z) {
            d.depth_out = original_zs;
            if (mask & (mask-1)) {
                memcpy(scratch_z, original_zs, w*h*sizeof(float));
                d.depth_out = scratch_z;
            }
        }
        if (im) {
            im = tex_slot(t, t->framebuffer, k);
            if (k) d.program = b->mrt[k-1];
            for (int y = 0; y < h; ++y)
                memcpy(surface + y*w, im->rgba + 4*(h-1-y)*w, 4*w);
        }
        submitting = c;
        rc = submit_pitched(&d, b->fs.stage->layout.derivatives);
        submitting = NULL;
        cz_waitq_wake_all(&frame_events);
        if (rc) break;
        ++passes;
        if (im) {
            native_store_rgba(im, (const u8 *)surface);
            im->serial = ++image_serial;
            unsigned id = t->fb[t->framebuffer].slot[k].tex;
            if (id) t->obj[id].dirty.base = 0;
        }
    }
    if (!rc && st >= 0) native_stencil_read(c->st[st],original_zs,w*h);
    if (stencil_only) gl_depth_release(stencil_only);
    if (scratch_z) gl_depth_release(scratch_z);
    if (surface) gl_depth_release(surface);
    c->native.error = rc;
    if (!passes && (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM)) return false;
    if (rc < 0) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return true;
    }
    for (unsigned j = 0; j < textures; ++j) {
        if (hdr || atlas[j].cube) continue;
        gl_texobj_t *tex = atlas[j].object;
        if (tex->image[0].serial == atlas[j].serial) tex->dirty.base = 0;
    }
    if (keep_depth) c->packed_z[slot] = true;
    if (!im) {
        if (points || lines || partial || spill || ranged) damage_full(c);
        else damage_stream(c, b, stream, count, vertex_stride);
        c->pending_clear = false;
        c->solid = false;
    }
    if (slot == 0 && c->depth_write) {
        c->fresh_z = false;
        c->saved_count = 0;
    }
    c->submitted += lines ? count : count / 3;
    unsigned calls = c->draining ? c->batch_calls : 1;
    c->native.draws += calls;
    c->native.submits += passes;
    if (stream != (const float *)c->queue && !c->packed_words) c->native.direct += calls;
    c->native.cs = d.program->cs.words;
    c->native.vs = d.program->vs.words;
    c->native.fs = d.program->fs.words;
    return true;
}
