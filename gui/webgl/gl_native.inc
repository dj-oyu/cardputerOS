/* Linked draws reuse the original interleaved VBO whenever its layout is
 * exactly the hardware attribute record. Otherwise gather into the unused
 * vertex queue, never into a second GPU allocation. */
const float *cz_webgl_probe_z(cz_gl_ctx_t *c) { return c->z[0]; }

gl_native_stats cz_webgl_probe_native(cz_gl_ctx_t *c, bool reference)
{
    c->reference = reference;
    return c->native;
}

static const float *native_stream(cz_gl_ctx_t *c, sg_binary *b, unsigned first, unsigned count)
{
    gl_buffer_t *buffer = NULL;
    uintptr_t start = 0;
    for (int i = 0; i < b->vs.symbols_n; i++) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        gl_array_source_t *a = &c->arrays.attrib[s->location];
        unsigned off = (s->result - 1) * sizeof(float);
        if (!a->enabled || !a->buffer || a->type != GL_FLOAT || a->components != s->type ||
            a->stride != 32 || a->pointer < off) return NULL;
        if (buffer && (buffer != a->buffer || start != a->pointer - off)) return NULL;
        buffer = a->buffer;
        start = a->pointer - off;
    }
    if (!buffer || (start & 3) || !arrays_address(buffer, start, 32, first + count - 1, 32))
        return NULL;
    return (const float *)arrays_address(buffer, start, 32, first, 32);
}

static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width)
{
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
    if (!b || !b->native || c->reference || c->failure || c->nverts || !c->solid ||
        c->texture.framebuffer || c->msaa4 || c->blend || c->scissor || c->stencil ||
        c->cull_back || c->offset || write_bits(c) != 65535 || c->range[0] != 0 ||
        c->range[1] != 1 || c->viewport[0] || c->viewport[1] || c->viewport[2] != c->w ||
        c->viewport[3] != c->h || count % 3 || count > c->vert_max ||
        submitting || (frame_owner && frame_owner != c)) return false;
    if (c->depth_test && (!c->fresh_z || !c->depth_write ||
        (c->depth_func != GL_LEQUAL && c->depth_func != GL_LESS))) return false;
    if (!stage_inputs(b, NULL, 0)) return false;
    cz_v3d_batch_t atlas = {0};
    if (b->fs.stage->layout.nsampler) {
        unsigned unit = b->units[0];
        gl_texobj_t *tex = &c->texture.obj[c->texture.bound[unit]];
        gl_image_t *im = &tex->image[0];
        if (!im->rgba || im->bytes != 4 || tex->min != tex->mag ||
            (tex->min != GL_NEAREST && tex->min != GL_LINEAR)) return false;
        atlas = (cz_v3d_batch_t){
            .pixels = im->rgba, .width = im->w, .height = im->h, .bytes = im->bytes,
            .serial = im->serial, .mode = batch_wrap(tex->wrap_s) | (batch_wrap(tex->wrap_t) << 2) |
                ((tex->min == GL_NEAREST) << 4) | ((tex->mag == GL_NEAREST) << 7)
        };
    }
    const float *stream = indices ? NULL : native_stream(c, b, first, count);
    if (!stream) {
        float *packed = (float *)c->queue;
        memset(packed, 0, count * 32);
        for (unsigned i = 0; i < count; ++i) {
            unsigned element = indices ? arrays_index(indices, width, i) : first + i;
            for (int j = 0; j < b->vs.symbols_n; j++) {
                sg_symbol *s = &b->vs.symbols[j];
                if (s->kind != SG_ATTR) continue;
                float v[4];
                if (!arrays_attrib(s->location, element, v)) return false;
                memcpy(packed + 8*i + s->result - 1, v, s->type * sizeof(float));
            }
        }
        stream = packed;
    }
    if (c->depth_test && !storage(c, 0, -1, c->w * c->h)) return true;
    cz_v3d_linked_draw_t d = {
        .program=b->native, .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
        .vertices=stream, .count=count, .width=c->w, .height=c->h, .out=c->out,
        .clear=c->background, .depth=c->depth_test, .lequal=c->depth_func == GL_LEQUAL,
        .depth_out=c->depth_test ? c->z[0] : NULL, .texture=atlas.pixels ? &atlas : NULL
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
    c->solid = false;
    if (c->depth_test) {
        c->fresh_z = false;
        c->saved_count = 0;
    }
    c->submitted += count / 3;
    c->native.draws++;
    c->native.direct += stream != (const float *)c->queue;
    c->native.cs = b->native->cs.words;
    c->native.vs = b->native->vs.words;
    c->native.fs = b->native->fs.words;
    return true;
}
