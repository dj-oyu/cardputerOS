/* Base bindings follow storage replacement. A range keeps its requested
 * extent and is revalidated before each use, even after glBufferData. */
static void es_indexed_bind(int target, unsigned index, unsigned name, size_t offset, size_t size)
{
    gl_arrays_t *a = &g_ctx->arrays;
    bool uniform = target == GL_UNIFORM_BUFFER;
    if (!uniform && target != GL_TRANSFORM_FEEDBACK_BUFFER) return gl_error(GL_INVALID_ENUM);
    if (index >= (uniform ? ARR_SSBO : TF_OUTPUTS) || offset % (uniform ? 16 : 4) ||
        (!uniform && size % 4)) return gl_error(GL_INVALID_VALUE);
    if (!uniform && a->feedback[a->tf_name].active) return gl_error(GL_INVALID_OPERATION);
    gl_buffer_t *b = name ? arrays_find(name) : NULL;
    if (name && !b) return gl_error(GL_INVALID_OPERATION);
    if (b && !b->bound) {
        b->bound = true;
        b->usage = GL_STATIC_DRAW;
    }
    *arrays_binding(target) = b;
    gl_range_t *range = uniform ? &a->ubo[index] : &a->feedback[a->tf_name].dest[index];
    *range = (gl_range_t){b, offset, size};
}

void glBindBufferRange(int target, unsigned index, unsigned name, ptrdiff_t offset, ptrdiff_t size)
{
    if (!outside()) return;
    if (name && (offset < 0 || size <= 0)) return gl_error(GL_INVALID_VALUE);
    es_indexed_bind(target, index, name, name ? offset : 0, name ? size : 0);
}

void glGetIntegeri_v(int target, unsigned index, int *value)
{
    if (!outside()) return;
    if (!value) return gl_error(GL_INVALID_VALUE);
    gl_arrays_t *a = &g_ctx->arrays;
    gl_range_t *r;
    switch (target) {
    case GL_UNIFORM_BUFFER_BINDING:
    case GL_UNIFORM_BUFFER_START:
    case GL_UNIFORM_BUFFER_SIZE:
        if (index >= ARR_SSBO) return gl_error(GL_INVALID_VALUE);
        r = &a->ubo[index];
        break;
    case GL_TRANSFORM_FEEDBACK_BUFFER_BINDING:
    case GL_TRANSFORM_FEEDBACK_BUFFER_START:
    case GL_TRANSFORM_FEEDBACK_BUFFER_SIZE:
        if (index >= TF_OUTPUTS) return gl_error(GL_INVALID_VALUE);
        r = &a->feedback[a->tf_name].dest[index];
        break;
    case GL_SHADER_STORAGE_BUFFER_BINDING:
        if (index >= ARR_SSBO) return gl_error(GL_INVALID_VALUE);
        *value = a->base[index] ? (int)a->base[index]->name : 0;
        return;
    default: return gl_error(GL_INVALID_ENUM);
    }
    if (!r->buffer) *value = 0;
    else if (target == GL_UNIFORM_BUFFER_START || target == GL_TRANSFORM_FEEDBACK_BUFFER_START)
        *value = (int)r->offset;
    else if (target == GL_UNIFORM_BUFFER_SIZE || target == GL_TRANSFORM_FEEDBACK_BUFFER_SIZE)
        *value = (int)r->size;
    else *value = (int)r->buffer->name;
}

static bool es_range(const gl_range_t *r, void **data, size_t *size)
{
    gl_buffer_t *b = r->buffer;
    if (!b || !b->bytes || b->quarantined || b->mapped ||
        r->offset >= b->length || r->size > b->length-r->offset) return false;
    *data = b->bytes + r->offset;
    *size = r->size ? r->size : b->length-r->offset;
    return true;
}

static bool arrays_ubo(unsigned index, void **data, size_t *size)
{
    return index < ARR_SSBO && es_range(&g_ctx->arrays.ubo[index], data, size);
}

static bool tf_preflight(u64 vertices);

void glGenTransformFeedbacks(int n, unsigned *names)
{
    if (!outside() || !tex_names_valid(n, names)) return;
    gl_arrays_t *a = &g_ctx->arrays;
    int count = 0;
    for (int i = 1; i <= ARR_VAOS; ++i) count += !a->feedback[i].live;
    if (n > count || !gl_objects_available(n)) return gl_error(GL_OUT_OF_MEMORY);
    for (unsigned i = 1; n && i <= ARR_VAOS; ++i) {
        if (a->feedback[i].live) continue;
        a->feedback[i].live = true;
        *names++ = i;
        --n;
    }
}

void glDeleteTransformFeedbacks(int n, const unsigned *names)
{
    if (!outside() || !tex_names_valid(n, names)) return;
    gl_arrays_t *a = &g_ctx->arrays;
    for (int i = 0; i < n; ++i) {
        unsigned id = names[i];
        if (!id || id > ARR_VAOS) continue;
        if (a->feedback[id].active) return gl_error(GL_INVALID_OPERATION);
        if (id == a->tf_name) {
            a->tf_name = 0;
        }
        a->feedback[id] = (gl_feedback_t){0};
    }
}

bool glIsTransformFeedback(unsigned name)
{
    return outside() && name && name <= ARR_VAOS && g_ctx->arrays.feedback[name].bound;
}

void glBindTransformFeedback(int target, unsigned id)
{
    if (!outside()) return;
    gl_arrays_t *a = &g_ctx->arrays;
    if (target != GL_TRANSFORM_FEEDBACK) return gl_error(GL_INVALID_ENUM);
    if ((a->feedback[a->tf_name].active && !a->feedback[a->tf_name].paused) || id > ARR_VAOS || (id && !a->feedback[id].live))
        return gl_error(GL_INVALID_OPERATION);
    a->tf_name = id;
    a->feedback[id].bound = true;
}

void glEndTransformFeedback(void)
{
    if (!outside()) return;
    gl_arrays_t *a = &g_ctx->arrays;
    if (!a->feedback[a->tf_name].active) return gl_error(GL_INVALID_OPERATION);
    a->feedback[a->tf_name].active = a->feedback[a->tf_name].paused = false;
}

void glPauseTransformFeedback(void)
{
    if (!outside()) return;
    gl_arrays_t *a = &g_ctx->arrays;
    if (!a->feedback[a->tf_name].active || a->feedback[a->tf_name].paused) return gl_error(GL_INVALID_OPERATION);
    a->feedback[a->tf_name].paused = true;
}

void glResumeTransformFeedback(void)
{
    if (!outside()) return;
    gl_arrays_t *a = &g_ctx->arrays;
    if (!a->feedback[a->tf_name].paused || a->feedback[a->tf_name].program != g_ctx->shader.current) return gl_error(GL_INVALID_OPERATION);
    a->feedback[a->tf_name].paused = false;
}
