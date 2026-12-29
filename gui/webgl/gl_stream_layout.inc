/* Shared by kernel and ELF direct VBO paths. */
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
        if (s->type > 4 || (unsigned)s->location >= ARR_ATTRIBUTES || !s->result) return NULL;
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
