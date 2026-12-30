/* Preserve a deferred VBO draw before its attribute descriptors change.
 * The packed stream is charged to this context. It must survive even a
 * failed native submit, when the software path reuses the vertex queue. */
static bool pack_vertices(cz_gl_ctx_t *c, sg_binary *b, unsigned offset, unsigned words,
                          unsigned first, unsigned count, const u8 *indices, size_t width)
{
    float *dst = c->batch_packed + offset * words;
    memset(dst, 0, count * words * sizeof(float));
    for (unsigned i = 0; i < count; ++i) {
        unsigned element = indices ? arrays_index(indices, width, i) : first + i;
        if (!stage_inputs(b, dst + i * words, element)) return false;
    }
    return true;
}

static bool pack_pending(cz_gl_ctx_t *c)
{
    if (c->packed_words) return true;
    sg_binary *b = sg_current();
    if (!b || !b->native || b->native->instance_mask || c->batch_count > c->vert_max ||
        (c->msaa4 && !resolve_candidate(c)) || c->stencil) return false;
    unsigned words = CZ_MAX(8u, (unsigned)b->native->attribute_words);
    if (words > 32) return false;
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        const sg_symbol *s = &b->vs.symbols[i];
        if (s->kind == SG_ATTR && (s->result < 1 ||
            (unsigned)(s->result - 1 + sg_width(s->type)) > words)) return false;
    }
    unsigned capacity = c->vert_max * words;
    if (capacity > c->packed_capacity) {
        cz_free(c->batch_packed);
        c->packed_capacity = 0;
        c->batch_packed = cz_malloc(capacity * sizeof(float));
        if (!c->batch_packed) return false;
        c->packed_capacity = capacity;
    }
    if (!pack_vertices(c, b, 0, words, c->batch_first, c->batch_count,
                       c->batch_indexed ? (const u8 *)c->batch_indices : NULL, sizeof(u32)))
        return false;
    c->packed_words = words;
    c->batch_indexed = true;
    return true;
}

/* Resolve the shader layout once per small draw. pack_append has already
 * checked the largest element of every enabled VBO, including its stride
 * and component width. Use the same index snapshot for the actual reads.
 * Converted formats, missing components and matrix inputs use stage_inputs. */
static bool pack_float_batch(cz_gl_ctx_t *c, const sg_binary *b, const unsigned *elements,
                             unsigned count)
{
    unsigned words = c->packed_words;
    float *base = c->batch_packed + c->batch_count * words;
    memset(base, 0, count * words * sizeof(float));
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        const sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR) continue;
        if ((unsigned)s->location >= ARR_ATTRIBUTES || s->type < 1 || s->type > 4 ||
            s->result < 1 || (unsigned)(s->result - 1 + s->type) > words) return false;
        const gl_array_source_t *a = &c->arrays.attrib[s->location];
        const u8 *src;
        size_t stride;
        float current[4];
        if (a->enabled) {
            if (a->type != GL_FLOAT || a->components < s->type) return false;
            src = a->buffer->bytes + a->pointer;
            stride = a->stride;
        } else {
            if (!arrays_attrib(s->location, 0, current)) return false;
            src = (const u8 *)current;
            stride = 0;
        }
        float *field = base + (s->result - 1);
        for (unsigned j = 0; j < count; ++j) {
            float *dst = field + j * words;
            const u8 *p = src + stride * elements[j];
            /* VBO offsets need not be naturally aligned. */
            switch (s->type) {
            case 1: __builtin_memcpy(dst, p, 4); break;
            case 2: __builtin_memcpy(dst, p, 8); break;
            case 3: __builtin_memcpy(dst, p, 12); break;
            case 4: __builtin_memcpy(dst, p, 16); break;
            }
        }
    }
    return true;
}

/* append_indices has checked the remaining capacity and index storage.
 * Publish the draw only after all its attributes have been validated. */
static bool pack_append(cz_gl_ctx_t *c, unsigned first, unsigned count,
                        const u8 *indices, size_t width)
{
    enum { PACK_LOCAL = 36 };
    unsigned elements[PACK_LOCAL];
    unsigned last = first + count - 1;
    if (indices) {
        last = 0;
        for (unsigned i = 0; i < count; ++i) {
            unsigned element = arrays_index(indices, width, i);
            if (count <= PACK_LOCAL) elements[i] = element;
            if (element > last) last = element;
        }
    } else if (count <= PACK_LOCAL) {
        for (unsigned i = 0; i < count; ++i) elements[i] = first + i;
    }
    for (unsigned j = 0; j < ARR_ATTRIBUTES; ++j) {
        const gl_array_source_t *a = &c->arrays.attrib[j];
        if (a->enabled && (!a->buffer || a->divisor || !arrays_element(a, last))) return false;
    }
    sg_binary *b = sg_current();
    bool packed = count <= PACK_LOCAL && pack_float_batch(c, b, elements, count);
    if (!packed && !pack_vertices(c, b, c->batch_count, c->packed_words,
                                  first, count, indices, width)) return false;
    c->batch_count += count;
    ++c->batch_calls;
    return true;
}

static void flush_packed(cz_gl_ctx_t *c, unsigned count)
{
    struct uniform_runs *r = c->runs;
    sg_binary *b = sg_current();
    unsigned words = c->packed_words;
    c->batch_indexed = false;
    if (r && r->n && count > r->vertices)
        r->range[r->n++] = (cz_v3d_linked_range_t){
            .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
            .count=count - r->vertices
        };
    glBegin(GL_TRIANGLES);
    bool done = !c->in_begin || native_draw(0, count, NULL, 0);
    c->packed_words = 0;
    if (!done) {
        /* No live attribute descriptor is needed for replay. */
        u32 *vs = b->values[0], *fs = b->values[1];
        unsigned pos = 0, n = r && r->n ? r->n : 1;
        c->native.scalar_draws += c->batch_calls;
        for (unsigned i = 0; i < n && !c->failure; ++i) {
            unsigned end = count;
            if (r && r->n) {
                b->values[0] = (u32 *)r->range[i].vertex_uniforms;
                b->values[1] = (u32 *)r->range[i].fragment_uniforms;
                end = pos + r->range[i].count;
            }
            for (; pos < end; ++pos)
                if (!shader_input_vertex(b, c->batch_packed + pos * words)) {
                    gl_error(GL_INVALID_OPERATION);
                    goto restore;
                }
        }
restore:
        b->values[0] = vs;
        b->values[1] = fs;
    }
    if (c->in_begin) glEnd();
}
