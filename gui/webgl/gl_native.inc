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

const float *cz_webgl_probe_z(cz_gl_ctx_t *c) { return c->z[0]; }

gl_native_stats cz_webgl_probe_native(cz_gl_ctx_t *c, bool reference)
{
    c->reference = reference;
    return c->native;
}

static const float *native_stream(cz_gl_ctx_t *c, sg_binary *b, unsigned first, unsigned count,
                                  unsigned *stride_out)
{
    gl_stream_layout_t *layout = &c->arrays.stream;
    if (layout->buffer && layout->program == c->shader.current) {
        const u8 *last = arrays_address(layout->buffer, layout->start, layout->stride,
                                        first + count - 1, layout->bytes);
        if (!last) return NULL;
        if (stride_out) *stride_out = layout->stride;
        return (const float *)(last - (size_t)(count - 1) * layout->stride);
    }
    gl_buffer_t *buffer = NULL;
    uintptr_t start = 0;
    unsigned stride = 0, bytes = b->vs.stage->layout.attr_slots * sizeof(float);
    for (int i = 0; i < b->vs.symbols_n; i++) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        if ((unsigned)s->location >= ARR_ATTRIBUTES || !s->result) return NULL;
        gl_array_source_t *a = &c->arrays.attrib[s->location];
        unsigned off = (s->result - 1) * sizeof(float);
        if (off > bytes || s->type * sizeof(float) > bytes - off ||
            !a->enabled || a->divisor || !a->buffer || a->type != GL_FLOAT || a->components != s->type ||
            a->stride < bytes || a->stride > 255 || (a->stride & 3u) || a->pointer < off) return NULL;
        if (buffer && (buffer != a->buffer || start != a->pointer - off || stride != a->stride))
            return NULL;
        stride = (unsigned)a->stride;
        buffer = a->buffer;
        start = a->pointer - off;
    }
    if (!buffer || (start & 3) || !arrays_address(buffer, start, stride, first + count - 1, bytes))
        return NULL;
    *layout = (gl_stream_layout_t){buffer, start, c->shader.current, stride, bytes};
    if (stride_out) *stride_out = stride;
    return (const float *)arrays_address(buffer, start, stride, first, bytes);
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

static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width)
{
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
    if (!indices && c->shader.fullscreen) {
        resolve_clear(c);
        return fullscreen_draw(first, count);
    }
#endif
    bool points = c->mode == GL_POINTS;
    if (!b || c->emulated || (!points && !b->native) || c->reference || c->failure || c->nverts ||
        (c->rgba_default && !c->mask[3]) || c->texture.framebuffer || c->msaa4 || c->blend || c->scissor || c->stencil ||
        (!c->solid && (c->depth_test || (c->w & 7))) || c->offset || write_bits(c) != 65535 || c->range[0] != 0 ||
        c->range[1] != 1 || c->viewport[0] || c->viewport[1] || c->viewport[2] != c->w ||
        c->viewport[3] != c->h || (points ? count > c->vert_max / 6 : count % 3 || count > 65535u) ||
        submitting || (frame_owner && frame_owner != c)) return false;
    if (c->depth_test && (!c->fresh_z || !c->depth_write ||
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
        gl_texobj_t *tex = &c->texture.obj[c->texture.bound[unit]];
        gl_image_t *im = &tex->image[0];
        if (!im->rgba || im->bytes != 4 || tex->min != tex->mag ||
            (tex->min != GL_NEAREST && tex->min != GL_LINEAR)) return false;
        atlas[j] = (cz_v3d_batch_t){
            .pixels = im->rgba, .width = im->w, .height = im->h, .bytes = im->bytes,
            .serial = im->serial, .dirty = tex->dirty, .mode = batch_wrap(tex->wrap_s) | (batch_wrap(tex->wrap_t) << 2) |
                ((tex->min == GL_NEAREST) << 4) | ((tex->mag == GL_NEAREST) << 7)
        };
    }
    unsigned vertex_stride = 32;
    const float *stream = indices || points ? NULL : native_stream(c, b, first, count, &vertex_stride);
    /* Delay a depth-tested VBO until the next barrier so the application
     * can discard tile depth before it is spilled to DRAM. Never merge these
     * draws. Color-only ranges queue only if another triangle fits. */
    if (stream && !c->draining && !textures && !c->rgba_default &&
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
            for (int j = 0; j < b->vs.symbols_n; j++) {
                sg_symbol *s = &b->vs.symbols[j];
                if (s->kind != SG_ATTR) continue;
                float v[4];
                if (!arrays_attrib(s->location, element, v)) return false;
                memcpy(dst + s->result - 1, v, s->type * sizeof(float));
            }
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
    if (!c->force_qpu && vertex_stride == 32 && !points && count == 6 && !textures && !c->depth_test &&
        !c->rgba_default && !c->cull_back && native_solid_rect(c, b, stream)) {
        c->submitted += 2;
        ++c->native.rectangles;
        return true;
    }
    bool keep_depth = c->depth_test && !c->discard_depth;
    if (keep_depth && !storage(c, 0, -1, c->w * c->h)) return true;
    cz_v3d_linked_draw_t d = {
        .program=program, .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
        .vertices=stream, .vertex_stride=vertex_stride, .count=count, .width=c->w, .height=c->h, .out=c->out,
        .clear=c->background, .depth=c->depth_test, .lequal=c->depth_func == GL_LEQUAL,
        .depth_out=keep_depth ? c->z[0] : NULL, .texture=textures ? atlas : NULL,
        .rgba=c->rgba_default, .clear_rgba=c->clear_rgba,
        .texture_count=textures, .faces=faces, .retain=!c->solid
    };
    submitting = c;
    int rc = cz_v3d_submit_linked(&d);
    submitting = NULL;
    cz_waitq_wake_all(&frame_events);
    c->native.error = rc;
    if (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM) return false;
    if (rc < 0) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return true;
    }
    for (unsigned j = 0; j < textures; ++j) {
        gl_texobj_t *tex = &c->texture.obj[c->texture.bound[b->units[j]]];
        if (tex->image[0].serial == atlas[j].serial) tex->dirty.base = 0;
    }
    c->pending_clear = false;
    c->solid = false;
    if (c->depth_test) {
        c->fresh_z = false;
        c->saved_count = 0;
    }
    c->submitted += count / 3;
    unsigned calls = c->draining ? c->batch_calls : 1;
    c->native.draws += calls;
    ++c->native.submits;
    if (stream != (const float *)c->queue) c->native.direct += calls;
    c->native.cs = program->cs.words;
    c->native.vs = program->vs.words;
    c->native.fs = program->fs.words;
    return true;
}
