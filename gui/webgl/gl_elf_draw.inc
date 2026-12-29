/* EL0 supplies scalar attributes, uniforms and source text. Only the
 * kernel selects executable instructions, buffers and bus addresses.
 * Unsupported state continues through the private CPU implementation. */
extern int cz__gl_elf_submit(u32 *, const char *, const cz_v3d_linked_draw_t *);

static bool native_draw(unsigned first, unsigned count, const u8 *indices, size_t width)
{
    (void)width;
    cz_gl_ctx_t *c = g_ctx;
    sg_binary *b = sg_current();
    if (!b || !b->linked_sources || b->unsupported || indices || c->mode != GL_TRIANGLES ||
        !count || count % 3 || count > 65535 || c->failure || c->nverts || c->rgba_default ||
        (b->fs.stage->layout.derivatives && (c->h & 1)) ||
        b->fs.stage->layout.color_mask > 1 || c->texture.fb[0].draw_xor ||
        c->texture.framebuffer || c->msaa4 || c->blend || c->stencil ||
        c->depth_test || c->offset || write_bits(c) != 65535 || c->range[0] != 0 ||
        c->range[1] != 1 || c->viewport[0] || c->viewport[1] ||
        c->viewport[2] != c->w || c->viewport[3] != c->h || (c->w & 7) ||
        c->w > CZ_LCD_WIDTH || c->h > CZ_LCD_HEIGHT || submitting ||
        (frame_owner && frame_owner != c)) return false;

    unsigned stride;
    const float *stream = native_stream(c, b, first, count, &stride);
    if (!stream || !c->arrays.stream.buffer->shared) return false;
    u8 faces = 3;
    if (c->cull_back) {
        if (c->cull == GL_FRONT_AND_BACK) return true;
        faces = (c->cull == GL_BACK) == (c->front == GL_CCW) ? 1 : 2;
    }
    cz_v3d_linked_draw_t d = {
        .vertex_uniforms = b->values[0], .fragment_uniforms = b->values[1],
        .vertices = stream, .vertex_stride = stride, .count = count,
        .width = c->w, .height = c->h, .out = c->out, .clear = c->background,
        .faces = faces, .retain = !c->solid
    };
    if (c->scissor && !cz_v3d_linked_scissor(&d, c->box)) return true;
    /* A validated shared store stays live until a state/map barrier.
     * A fence can submit this draw on the context worker, while an
     * ordinary end_frame drains it inline. Recheck the span on replay. */
    if (!c->draining) {
        c->batch_first = first;
        c->batch_count = count;
        c->batch_calls = 1;
        return true;
    }
    submitting = c;
    int rc = cz__gl_elf_submit(&b->handle, b->linked_sources, &d);
    submitting = NULL;
    cz_waitq_wake_all(&frame_events);
    if (rc == -CZ_ENOSYS) b->unsupported = true;
    if (rc == -CZ_ENOSYS || rc == -CZ_ENOMEM || rc == -CZ_EBUSY || rc == -CZ_ENODEV)
        return false;
    if (rc) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return true;
    }
    damage_stream(c, b, stream, count, stride);
    c->pending_clear = c->solid = false;
    c->submitted += count / 3;
    return true;
}
