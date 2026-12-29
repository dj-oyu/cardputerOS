/* The linked layout stores scalar offsets into the vertex evaluator output.
 * Negative offsets denote built-in outputs. */
static sg_binary *sg_current(void);

void glTransformFeedbackVaryings(unsigned program, int count, const char *const *names, int mode)
{
    if (!outside()) return;
    sg_program *p = sg_prog(program);
    if (!p) return;
    if (count < 0 || count > TF_OUTPUTS || (count && !names)) return gl_error(GL_INVALID_VALUE);
    if (mode != GL_INTERLEAVED_ATTRIBS && mode != GL_SEPARATE_ATTRIBS) return gl_error(GL_INVALID_ENUM);
    gl_tf_request_t req = {.count=count, .mode=mode};
    for (int i = 0; i < count; ++i) {
        if (!names[i] || strlen(names[i]) >= sizeof(req.name[i])) return gl_error(GL_INVALID_VALUE);
        memcpy(req.name[i], names[i], strlen(names[i])+1);
    }
    p->tf = req;
}

static bool tf_link(sg_program *p, sg_binary *b)
{
    gl_tf_layout_t *tf = &b->tf;
    tf->count = p->tf.count;
    tf->mode = p->tf.mode;
    for (int i = 0; i < tf->count; ++i) {
        const char *name = p->tf.name[i];
        for (int j = 0; j < i; ++j)
            if (!strcmp(name, p->tf.name[j])) return false;
        if (!strcmp(name, "gl_Position")) {
            tf->offset[i] = -1;
            tf->width[i] = 4;
        } else if (!strcmp(name, "gl_PointSize")) {
            tf->offset[i] = -2;
            tf->width[i] = 1;
        } else {
            int j = sg_find(b->vs.symbols, b->vs.symbols_n, name);
            if (j < 0) return false;
            sg_symbol *s = &b->vs.symbols[j];
            if (s->kind != SG_VARY || s->result <= 0 || s->type < 1 ||
                s->type > 4 || s->result-1 > 32-s->type) return false;
            tf->offset[i] = s->result-1;
            tf->width[i] = s->type;
        }
    }
    return true;
}

void glGetTransformFeedbackVarying(unsigned program, unsigned index, int size, int *length,
                                   int *count, unsigned *type, char *name)
{
    if (!outside()) return;
    sg_program *p = sg_prog(program);
    if (!p) return;
    if (!p->linked || index >= (unsigned)p->exe->tf.count || size < 0 || (size && !name))
        return gl_error(GL_INVALID_VALUE);
    sg_binary *b = p->exe;
    int offset = b->tf.offset[index], width = b->tf.width[index];
    const char *s = offset == -1 ? "gl_Position" : "gl_PointSize";
    if (offset >= 0) {
        for (int i = 0; i < b->vs.symbols_n; ++i) {
            sg_symbol *v = &b->vs.symbols[i];
            if (v->kind == SG_VARY && v->result == offset+1) { s = v->name; break; }
        }
    }
    int n = size > 0 ? CZ_MIN(size-1, (int)strlen(s)) : 0;
    if (size) { memcpy(name, s, n); name[n] = 0; }
    if (length) *length = n;
    if (count) *count = 1;
    if (type) *type = width == 1 ? GL_FLOAT : GL_FLOAT_VEC2+width-2;
}

static bool tf_preflight(u64 vertices)
{
    sg_binary *b = sg_current();
    if (!b || !b->tf.count) return false;
    gl_arrays_t *a = &g_ctx->arrays;
    gl_range_t *dest = a->feedback[a->tf_name].dest;
    size_t stride[TF_OUTPUTS] = {0};
    for (int i = 0; i < b->tf.count; ++i)
        stride[b->tf.mode == GL_SEPARATE_ATTRIBS ? i : 0] += b->tf.width[i]*sizeof(float);
    for (int i = 0; i < b->tf.count && stride[i]; ++i) {
        size_t size;
        void *data;
        size_t written = a->tf_active ? a->tf_written[i] : 0;
        if (!es_range(&dest[i], &data, &size) || written > size ||
            vertices > (size-written)/stride[i]) return false;
        for (int k = 0; k < ARR_ATTRIBUTES; ++k)
            if (a->attrib[k].enabled && a->attrib[k].buffer == dest[i].buffer) return false;
    }
    return true;
}

void glBeginTransformFeedback(int mode)
{
    if (!outside()) return;
    gl_arrays_t *a = &g_ctx->arrays;
    if (mode != GL_POINTS && mode != GL_LINES && mode != GL_TRIANGLES) return gl_error(GL_INVALID_ENUM);
    if (a->tf_active || !tf_preflight(0)) return gl_error(GL_INVALID_OPERATION);
    a->tf_active = true;
    a->tf_program = g_ctx->shader.current;
    a->tf_mode = mode;
    memset(a->tf_written, 0, sizeof(a->tf_written));
}

static void tf_capture(sg_binary *b, const float *coords, const float *output, float point_size)
{
    gl_arrays_t *a = &g_ctx->arrays;
    if (!a->tf_active || a->tf_paused) return;
    gl_range_t *dest = a->feedback[a->tf_name].dest;
    for (int i = 0; i < b->tf.count; ++i) {
        int j = b->tf.mode == GL_SEPARATE_ATTRIBS ? i : 0;
        int offset = b->tf.offset[i];
        const float *src = offset == -1 ? coords : offset == -2 ? &point_size : output+offset;
        size_t n = b->tf.width[i]*sizeof(float);
        memcpy(dest[j].buffer->bytes + dest[j].offset + a->tf_written[j], src, n);
        a->tf_written[j] += n;
    }
}
