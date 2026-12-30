/* Direct streams stay in their VBO until the synchronous submit completes. */
static void arrays_select(gl_arrays_t *a, u32 name)
{
    a->stream.buffer = NULL;
    a->vao_name = name;
    a->vao = a->vaos[name];
    a->vao->bound = true;
    a->fixed = a->vao->fixed;
    a->attrib = a->vao->attrib;
}

static void arrays_init(cz_gl_ctx_t *c)
{
    memset(&c->arrays, 0, sizeof(c->arrays));
    c->arrays.vaos[0] = &c->arrays.default_vao;
    arrays_select(&c->arrays, 0);
    for (int i = 0; i < ARR_ATTRIBUTES; i++) c->arrays.current[i][3] = 1;
}

static void arrays_release(gl_buffer_t *b)
{
#ifdef CZ_USER_LIB
    if (b->shared) {
        if (!b->quarantined) (cz_dma_free)(b->bytes);
        b->owner->used_bytes -= b->length;
        b->shared = false;
    } else
#endif
    if (b->guarded_base && !b->quarantined) {
        (cz_free)(b->guarded_base);
        b->owner->used_bytes -= b->length;
    } else if (b->bytes && !b->quarantined) {
        cz_free(b->bytes);
    }
    b->guarded_base = b->bytes = NULL;
    b->mapped = b->quarantined = false;
}

static void arrays_destroy(cz_gl_ctx_t *c)
{
#ifndef CZ_USER_LIB
    cz_free(c->runs);
    cz_free(c->batch_indices);
    if (!c->lost) cz_free(c->batch_packed);
    if (!c->lost) cz_free(c->compact);
#endif
    for (unsigned i = 0; i < ARR_BUFFERS; ++i)
        arrays_release(&c->arrays.pool[i]);
    for (unsigned i = 1; i <= ARR_VAOS; ++i) cz_free(c->arrays.vaos[i]);
}

/* Deleting a name detaches it from the current VAO. Inactive VAOs keep
 * ownership of the old storage even when a new buffer reuses its name. */
static void arrays_drop(gl_buffer_t *b)
{
    if (!b) return;
    if (!--b->vao_refs && b->deleted) {
        arrays_release(b);
        *b = (gl_buffer_t){0};
    }
}

static void arrays_capture(gl_buffer_t **slot, gl_buffer_t *b)
{
    if (*slot == b) return;
    arrays_drop(*slot);
    *slot = b;
    if (b) ++b->vao_refs;
}

void glGenVertexArrays(int n, u32 *arrays)
{
    if (!outside()) return;
    if (n < 0 || (n && !arrays)) return gl_error(GL_INVALID_VALUE);
    gl_arrays_t *a = &g_ctx->arrays;
    int available = 0;
    for (unsigned i = 1; i <= ARR_VAOS; ++i) available += !a->vaos[i];
    if (n > available || !gl_objects_available(n)) return gl_error(GL_OUT_OF_MEMORY);
    u32 names[ARR_VAOS];
    int made = 0;
    for (unsigned i = 1; made < n && i <= ARR_VAOS; ++i) {
        if (a->vaos[i]) continue;
        a->vaos[i] = cz_calloc(1, sizeof(gl_vao_t));
        if (!a->vaos[i]) {
            while (made) {
                u32 name = names[--made];
                cz_free(a->vaos[name]);
                a->vaos[name] = NULL;
            }
            return gl_error(GL_OUT_OF_MEMORY);
        }
        names[made++] = i;
    }
    if (n) memcpy(arrays, names, (size_t)n * sizeof(*arrays));
}

void glBindVertexArray(u32 name)
{
    if (!outside()) return;
    gl_arrays_t *a = &g_ctx->arrays;
    if (name > ARR_VAOS || !a->vaos[name]) return gl_error(GL_INVALID_OPERATION);
    arrays_select(a, name);
}

bool glIsVertexArray(u32 name)
{
    if (!outside() || !name || name > ARR_VAOS) return false;
    gl_vao_t *v = g_ctx->arrays.vaos[name];
    return v && v->bound;
}

void glDeleteVertexArrays(int n, const u32 *arrays)
{
    if (!outside()) return;
    if (n < 0 || (n && !arrays)) return gl_error(GL_INVALID_VALUE);
    gl_arrays_t *a = &g_ctx->arrays;
    for (int i = 0; i < n; ++i) {
        u32 name = arrays[i];
        if (!name || name > ARR_VAOS || !a->vaos[name]) continue;
        gl_vao_t *v = a->vaos[name];
        if (v == a->vao) arrays_select(a, 0);
        arrays_drop(v->element);
        for (unsigned j = 0; j < ARR_FIXED_COUNT; ++j) arrays_drop(v->fixed[j].buffer);
        for (unsigned j = 0; j < ARR_ATTRIBUTES; ++j) arrays_drop(v->attrib[j].buffer);
        cz_free(v);
        a->vaos[name] = NULL;
    }
}

static gl_array_source_t *arrays_fixed(int cap)
{
    switch (cap) {
    case GL_VERTEX_ARRAY:        return &g_ctx->arrays.fixed[ARR_POSITION];
    case GL_NORMAL_ARRAY:        return &g_ctx->arrays.fixed[ARR_NORMAL];
    case GL_COLOR_ARRAY:         return &g_ctx->arrays.fixed[ARR_COLOR];
    case GL_TEXTURE_COORD_ARRAY: return &g_ctx->arrays.fixed[ARR_TEX];
    default: return NULL;
    }
}

static bool arrays_get(int pname, int *out)
{
    gl_arrays_t *a = &g_ctx->arrays;
    gl_buffer_t *b;
    switch (pname) {
    case GL_VERTEX_ARRAY_BINDING: *out = (int)a->vao_name; return true;
    case GL_UNIFORM_BUFFER_BINDING: b = a->uniform; break;
    case GL_TRANSFORM_FEEDBACK_BUFFER_BINDING: b = a->tf_buffer; break;
    case GL_TRANSFORM_FEEDBACK_BINDING: *out = a->tf_name; return true;
    case GL_TRANSFORM_FEEDBACK_ACTIVE: *out = a->feedback[a->tf_name].active; return true;
    case GL_TRANSFORM_FEEDBACK_PAUSED: *out = a->feedback[a->tf_name].paused; return true;
    case GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS: *out = TF_OUTPUTS; return true;
    case GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS: *out = 4; return true;
    case GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS: *out = TF_OUTPUTS*4; return true;
    case GL_MAX_VERTEX_UNIFORM_BLOCKS:
    case GL_MAX_FRAGMENT_UNIFORM_BLOCKS:
    case GL_MAX_COMBINED_UNIFORM_BLOCKS: *out = 8; return true;
    case GL_MAX_UNIFORM_BLOCK_SIZE: *out = 256; return true;
    case GL_MAX_UNIFORM_BUFFER_BINDINGS: *out = ARR_SSBO; return true;
    case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT: *out = 16; return true;
    case GL_ARRAY_BUFFER_BINDING: b = a->vertex; break;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: b = a->vao->element; break;
    case GL_SHADER_STORAGE_BUFFER_BINDING: b = a->storage; break;
    case GL_MAX_VERTEX_ATTRIBS: *out = ARR_ATTRIBUTES; return true;
    case GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS: *out = ARR_SSBO; return true;
    default: {
        gl_array_source_t *s = arrays_fixed(pname);
        if (!s) return false;
        *out = s->enabled;
        return true;
    }
    }
    *out = b ? (int)b->name : 0;
    return true;
}

static gl_buffer_t **arrays_slot(gl_arrays_t *a, int target)
{
    switch (target) {
    case GL_UNIFORM_BUFFER: return &a->uniform;
    case GL_TRANSFORM_FEEDBACK_BUFFER: return &a->tf_buffer;
    case GL_ARRAY_BUFFER: return &a->vertex;
    case GL_ELEMENT_ARRAY_BUFFER: return &a->vao->element;
    case GL_SHADER_STORAGE_BUFFER: return &a->storage;
    default: gl_error(GL_INVALID_ENUM); return NULL;
    }
}

static gl_buffer_t **arrays_binding(int target) { return arrays_slot(&g_ctx->arrays, target); }

static gl_buffer_t *arrays_find(u32 name)
{
    for (unsigned i = 0; i < ARR_BUFFERS; ++i) {
        gl_buffer_t *b = &g_ctx->arrays.pool[i];
        if (!b->deleted && b->name == name) return b;
    }
    return NULL;
}

void glGenBuffers(int n, u32 *buffers)
{
    if (!outside()) return;
    if (n < 0 || (n && !buffers)) { gl_error(GL_INVALID_VALUE); return; }
    int available = 0;
    for (unsigned i = 0; i < ARR_BUFFERS; ++i)
        if (!g_ctx->arrays.pool[i].name) ++available;
    if (available < n || !gl_objects_available(n)) { gl_error(GL_OUT_OF_MEMORY); return; }
    u32 name = 1;
    for (int i = 0; i < n; ++i) {
        while (arrays_find(name)) ++name;
        arrays_find(0)->name = name;
        buffers[i] = name++;
    }
}

void glBindBuffer(int target, u32 name)
{
    /* The array binding only feeds the next pointer setter. Element
     * indices are already copied, so rebinding cannot change a draw. */
#ifndef CZ_USER_LIB
    if ((target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) ||
        !pending_vbo(g_ctx))
#endif
        if (!outside()) return;
    gl_buffer_t **binding = arrays_binding(target);
    if (!binding) return;
    gl_buffer_t *b = name ? arrays_find(name) : NULL;
    if (name && !b) {
        b = arrays_find(0);
        if (!b || !gl_objects_available(1)) { gl_error(GL_OUT_OF_MEMORY); return; }
        b->name = name;
    }
    if (b && !b->bound) {
        b->bound = true;
        b->usage = GL_STATIC_DRAW;
    }
    if (target == GL_ELEMENT_ARRAY_BUFFER) arrays_capture(binding, b);
    else *binding = b;
}

#include "gl_es_buffers.inc"

void glBindBufferBase(int target, u32 index, u32 name)
{
    if (!outside()) return;
    if (target != GL_SHADER_STORAGE_BUFFER)
        return es_indexed_bind(target, index, name, 0, 0);
    if (index >= ARR_SSBO) { gl_error(GL_INVALID_VALUE); return; }
    gl_buffer_t *b = name ? arrays_find(name) : NULL;
    if (name && !b) { gl_error(GL_INVALID_OPERATION); return; }
    if (b && !b->bound) {
        b->bound = true;
        b->usage = GL_STATIC_DRAW;
    }
    g_ctx->arrays.base[index] = g_ctx->arrays.storage = b;
}

static bool arrays_ssbo(unsigned index, void **data, size_t *size)
{
    if (index >= ARR_SSBO) return false;
    gl_buffer_t *b = g_ctx->arrays.base[index];
    if (!b || !b->bytes || b->quarantined || b->mapped) return false;
    *data = b->bytes;
    *size = b->length;
    return true;
}

void glBufferData(int target, ptrdiff_t size, const void *data, int usage)
{
    if (!outside()) return;
    gl_buffer_t **binding = arrays_binding(target);
    if (!binding) return;
    if (!*binding) { gl_error(GL_INVALID_OPERATION); return; }
    if (size < 0) { gl_error(GL_INVALID_VALUE); return; }
    switch (usage) {
    case GL_STATIC_DRAW: case GL_STATIC_READ: case GL_STATIC_COPY:
    case GL_DYNAMIC_DRAW: case GL_DYNAMIC_READ: case GL_DYNAMIC_COPY:
    case GL_STREAM_DRAW: case GL_STREAM_READ: case GL_STREAM_COPY: break;
    default: gl_error(GL_INVALID_ENUM); return;
    }
    gl_buffer_t *b = *binding;
    cz_gl_ctx_t *c = g_ctx;
    /* Re-specifying an idle streaming store need not temporarily double
     * the memory charge. Keep the same zero-fill policy even on reuse. */
    if (target == GL_ARRAY_BUFFER && usage == GL_STREAM_DRAW && b->usage == usage &&
        size > 0 && b->length == (size_t)size && b->bytes && !b->mapped &&
        !b->quarantined && c->used_bytes <= c->max_bytes && (b->guarded_base || b->shared)) {
        if (data) memmove(b->bytes, data, b->length);
        else memset(b->bytes, 0, b->length);
        return;
    }
    /* Replace storage only after a successful allocation. Zero uninitialised
     * data so a subsequent readback cannot expose old kernel heap contents. */
    u8 *bytes = NULL;
    bool shared = false;
    u8 *aligned = NULL;
#ifdef CZ_USER_LIB
    /* The kernel cleans the submitted span of a cached ELF stream before
     * V3D reads it. Older kernels or allocation pressure may still allow
     * a non-cacheable shared VBO. Charge either to the same GL budget. */
    extern void *cz__gl_elf_stream(size_t);
    if (target == GL_ARRAY_BUFFER && size > 0 && g_ctx->used_bytes <= g_ctx->max_bytes &&
        (size_t)size <= g_ctx->max_bytes - g_ctx->used_bytes && !cz_is_emulated()) {
        bytes = cz__gl_elf_stream((size_t)size);
        if (!bytes) bytes = (cz_dma_alloc)((size_t)size, 64);
        if (bytes) {
            g_ctx->used_bytes += (size_t)size;
            shared = true;
        }
    }
#else
    /* Own the first and last cache lines when the linked V3D path
     * cleans this range. The driver consumes the mapped bytes in situ. */
    if (target == GL_ARRAY_BUFFER && usage == GL_STREAM_DRAW && size > 0 &&
        c->used_bytes <= c->max_bytes && (size_t)size <= c->max_bytes - c->used_bytes) {
        aligned = cz_memalign(64, CZ_ALIGN_UP((size_t)size, 64));
        if (aligned) {
            bytes = aligned;
            c->used_bytes += (size_t)size;
        }
    }
#endif
    if (!bytes && size) bytes = cz_malloc((size_t)size);
    if (size && !bytes) { gl_error(GL_OUT_OF_MEMORY); return; }
    if (bytes && data) memcpy(bytes, data, (size_t)size);
    else if (bytes) memset(bytes, 0, (size_t)size);
    arrays_release(b);
    b->owner = c;
    b->guarded_base = aligned;
    b->shared = shared;
    b->bytes = bytes;
    b->length = (size_t)size;
    b->usage = usage;
}

static u8 *arrays_range(int target, ptrdiff_t offset, ptrdiff_t size, const void *data)
{
    if (!outside()) return NULL;
    gl_buffer_t **binding = arrays_binding(target);
    if (!binding) return NULL;
    gl_buffer_t *b = *binding;
    if (!b || b->quarantined || b->mapped) { gl_error(GL_INVALID_OPERATION); return NULL; }
    if (offset < 0 || size < 0 || (size && !data) || (size_t)offset > b->length ||
        (size_t)size > b->length - (size_t)offset) {
        gl_error(GL_INVALID_VALUE);
        return NULL;
    }
    return size ? b->bytes + offset : NULL;
}

/* A single context lookup also joins the asynchronous context worker.
 * Only a queued stream referencing this store needs draining here.
 * Even an UNSYNCHRONIZED request cannot bypass the lifetime barrier. */
static gl_buffer_t *arrays_map_binding(int target)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!c || c->lost) return NULL;
    if (c->in_begin) { gl_error(GL_INVALID_OPERATION); return NULL; }
    gl_buffer_t **slot = arrays_slot(&c->arrays, target);
    if (!slot) return NULL;
    gl_buffer_t *b = *slot;
    if (!b || b->quarantined) { gl_error(GL_INVALID_OPERATION); return NULL; }
    if (c->batch_count && (c->arrays.stream.buffer == b
#ifndef CZ_USER_LIB
                           || c->batch_indexed
#endif
                           )) {
        flush_stream(c);
        if (c->lost || c->failure) return NULL;
    }
    return b;
}

void *glMapBufferRange(int target, ptrdiff_t offset, ptrdiff_t length, unsigned access)
{
    gl_buffer_t *b = arrays_map_binding(target);
    if (!b) return NULL;
    const unsigned rw = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT;
    const unsigned hints = GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT |
                           GL_MAP_UNSYNCHRONIZED_BIT;
    if (offset < 0 || length < 0 || (size_t)offset > b->length ||
        (size_t)length > b->length - (size_t)offset ||
        (access & ~(rw | hints | GL_MAP_FLUSH_EXPLICIT_BIT))) {
        gl_error(GL_INVALID_VALUE);
        return NULL;
    }
    if (!length || b->mapped || !(access & rw) ||
        ((access & GL_MAP_READ_BIT) && (access & hints)) ||
        ((access & GL_MAP_FLUSH_EXPLICIT_BIT) && !(access & GL_MAP_WRITE_BIT))) {
        gl_error(GL_INVALID_OPERATION);
        return NULL;
    }
    /* Direct store: invalidation never needs a readback or a staging
     * allocation. Bytes outside the mapped subrange stay untouched. */
    b->mapped = true;
    b->map_offset = (u32)offset;
    b->map_length = (u32)length;
    b->map_access = (u8)access;
    return b->bytes + offset;
}

void glFlushMappedBufferRange(int target, ptrdiff_t offset, ptrdiff_t length)
{
    gl_buffer_t *b = arrays_map_binding(target);
    if (!b) return;
    if (!b->mapped || !(b->map_access & GL_MAP_FLUSH_EXPLICIT_BIT))
        return gl_error(GL_INVALID_OPERATION);
    if (offset < 0 || length < 0 || (size_t)offset > b->map_length ||
        (size_t)length > b->map_length - (size_t)offset)
        return gl_error(GL_INVALID_VALUE);
    /* Direct writes are already in the store. Clean once at GPU submission
     * using the actual fetched span, including any later flushed bytes. */
}

bool glUnmapBuffer(int target)
{
    gl_buffer_t *b = arrays_map_binding(target);
    if (!b) return false;
    if (!b->mapped) {
        gl_error(GL_INVALID_OPERATION);
        return false;
    }
    b->mapped = false;
    return true;
}

void glBufferSubData(int target, ptrdiff_t offset, ptrdiff_t size, const void *data)
{
    u8 *dst = arrays_range(target, offset, size, data);
    if (dst) memcpy(dst, data, (size_t)size);
}

void glGetBufferSubData(int target, ptrdiff_t offset, ptrdiff_t size, void *data)
{
    u8 *src = arrays_range(target, offset, size, data);
    if (src) memcpy(data, src, (size_t)size);
}

static void arrays_detach(gl_array_source_t *s, gl_buffer_t *b)
{
    if (s->buffer == b) {
        arrays_capture(&s->buffer, NULL);
        s->pointer = 0; /* A stale VBO offset must never become a CPU address. */
    }
}

void glDeleteBuffers(int n, const u32 *buffers)
{
    if (!outside()) return;
    if (n < 0 || (n && !buffers)) { gl_error(GL_INVALID_VALUE); return; }
    gl_arrays_t *a = &g_ctx->arrays;
    for (int i = 0; i < n; ++i) {
        gl_buffer_t *b = buffers[i] ? arrays_find(buffers[i]) : NULL;
        if (!b) continue;
        if (a->stream.buffer == b) a->stream.buffer = NULL;
        if (a->vertex == b) a->vertex = NULL;
        if (a->vao->element == b) arrays_capture(&a->vao->element, NULL);
        if (a->storage == b) a->storage = NULL;
        if (a->uniform == b) a->uniform = NULL;
        if (a->tf_buffer == b) a->tf_buffer = NULL;
        for (unsigned j = 0; j < ARR_SSBO; ++j)
            if (a->ubo[j].buffer == b) a->ubo[j] = (gl_range_t){0};
        for (unsigned j = 0; j <= ARR_VAOS; ++j)
            for (unsigned k = 0; k < TF_OUTPUTS; ++k)
                if (a->feedback[j].dest[k].buffer == b) a->feedback[j].dest[k] = (gl_range_t){0};
        for (unsigned j = 0; j < ARR_SSBO; ++j)
            if (a->base[j] == b) a->base[j] = NULL;
        for (unsigned j = 0; j < ARR_FIXED_COUNT; ++j) arrays_detach(&a->fixed[j], b);
        for (unsigned j = 0; j < ARR_ATTRIBUTES; ++j) arrays_detach(&a->attrib[j], b);
        if (b->vao_refs) b->deleted = true;
        else {
            arrays_release(b);
            *b = (gl_buffer_t){0};
        }
    }
}

static void arrays_client(int array, bool enabled)
{
    if (!outside_arrays()) return;
    gl_array_source_t *s = arrays_fixed(array);
    if (!s) { gl_error(GL_INVALID_ENUM); return; }
    s->enabled = enabled;
}

void glEnableClientState(int array)  { arrays_client(array, true); }
void glDisableClientState(int array) { arrays_client(array, false); }

static void arrays_enable_attrib(u32 index, bool enabled)
{
#ifndef CZ_USER_LIB
    if (!pending_vbo(g_ctx) || !pack_pending(g_ctx))
#endif
        if (!outside()) return;
    if (index >= ARR_ATTRIBUTES) { gl_error(GL_INVALID_VALUE); return; }
    gl_arrays_t *a = &g_ctx->arrays;
    a->stream.buffer = NULL;
    a->attrib[index].enabled = enabled;
}

void glEnableVertexAttribArray(u32 index)  { arrays_enable_attrib(index, true); }
void glDisableVertexAttribArray(u32 index) { arrays_enable_attrib(index, false); }

void glVertexAttribDivisor(u32 index, u32 divisor)
{
    if (!outside()) return;
    if (index >= ARR_ATTRIBUTES) return gl_error(GL_INVALID_VALUE);
    gl_arrays_t *a = &g_ctx->arrays;
    a->stream.buffer = NULL;
    a->attrib[index].divisor = divisor;
}

static size_t arrays_width(int type)
{
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    default: return 0;
    }
}

static void arrays_pointer(int slot, int size, int type, bool normalized,
                           int stride, const void *pointer)
{
    if (!outside_attributes()) return;
    cz_gl_ctx_t *c = g_ctx;
    if (c->buffers_only && !c->arrays.vertex) return gl_error(GL_INVALID_OPERATION);
    int min_size = slot == ARR_POSITION ? 2 : slot == ARR_COLOR ? 3 : 1;
    if (stride < 0 || size < min_size || size > 4) { gl_error(GL_INVALID_VALUE); return; }
    size_t width = arrays_width(type);
    if (!width || ((slot == ARR_POSITION || slot == ARR_TEX || slot == ARR_NORMAL) &&
        type != GL_FLOAT && type != GL_SHORT && type != GL_INT &&
        !(slot == ARR_NORMAL && type == GL_BYTE))) {
        gl_error(GL_INVALID_ENUM);
        return;
    }
    gl_arrays_t *a = &c->arrays;
    gl_array_source_t *s = slot < ARR_FIXED_COUNT ?
        &a->fixed[slot] : &a->attrib[slot - ARR_FIXED_COUNT];
    if (slot >= ARR_FIXED_COUNT) a->stream.buffer = NULL;
    c->batch_int_xy = NULL;
    c->batch_xyz = false;
    arrays_capture(&s->buffer, a->vertex);
    s->requested_stride = stride;
    s->pointer = (uintptr_t)pointer;
    s->components = size;
    s->type = type;
    s->normalized = normalized;
    s->stride = stride ? (size_t)stride : (size_t)size * width;
}

void glVertexPointer(int size, int type, int stride, const void *pointer)
{
    arrays_pointer(ARR_POSITION, size, type, false, stride, pointer);
}

void glNormalPointer(int type, int stride, const void *pointer)
{
    arrays_pointer(ARR_NORMAL, 3, type, true, stride, pointer);
}

void glColorPointer(int size, int type, int stride, const void *pointer)
{
    arrays_pointer(ARR_COLOR, size, type, true, stride, pointer);
}

void glTexCoordPointer(int size, int type, int stride, const void *pointer)
{
    arrays_pointer(ARR_TEX, size, type, false, stride, pointer);
}

static __attribute__((noinline)) void attrib_pointer_general(
    u32 index, int size, int type, bool normalized, int stride, const void *pointer)
{
    if (index >= ARR_ATTRIBUTES) {
        if (outside()) gl_error(GL_INVALID_VALUE);
        return;
    }
    arrays_pointer(ARR_FIXED_COUNT + (int)index, size, type, normalized, stride, pointer);
}

/* Already gathered vertices do not refer to the previous client array.
 * Keep buffer reference changes and argument errors on the general path. */
#ifndef CZ_USER_LIB
/* A valid client projection holds the same layout for setters and draws.
 * Always check the calling thread separately, even between adjacent calls. */
static inline bool projected_ready(const cz_gl_ctx_t *c)
{
#if defined(__AARCH64EL__)
    /* failure, buffers_only, lost and draining are all zero. */
    _Static_assert(__builtin_offsetof(cz_gl_ctx_t, batch_xyz) ==
                   __builtin_offsetof(cz_gl_ctx_t, failure) + 7, "layer flags");
    u64 flags;
    __builtin_memcpy(&flags, &c->failure, sizeof flags);
    return flags == (1ull << 56) && !c->in_begin;
#else
    return c->batch_xyz && !c->failure && !c->buffers_only &&
           !c->lost && !c->draining && !c->in_begin;
#endif
}
#endif

/* Resolve the current value on observation, including queries following
 * a rejected triangle. A later setter can replace it without conversion. */
static inline void resolve_rgb(cz_gl_ctx_t *c)
{
#ifndef CZ_USER_LIB
    u32 rgb = c->pending_rgb;
    if (!rgb) return;
    float *v = c->arrays.current[1];
    v[0] = color_byte[rgb & 255];
    v[1] = color_byte[(rgb >> 8) & 255];
    v[2] = color_byte[(rgb >> 16) & 255];
    v[3] = 1.f;
    c->pending_rgb = 0;
#else
    (void)c;
#endif
}

static inline void replace_rgb(cz_gl_ctx_t *c, unsigned index)
{
#ifndef CZ_USER_LIB
    if (index == 1) c->pending_rgb = 0;
#else
    (void)c; (void)index;
#endif
}

static inline bool attrib_snapshot(const cz_gl_ctx_t *c)
{
    return c && c->batch_stride && c->batch_count && !c->in_begin &&
           !c->lost && !c->failure && !c->draining;
}

void glVertexAttribPointer(u32 index, int size, int type, bool normalized,
                           int stride, const void *pointer)
{
    cz_gl_ctx_t *c = gl_hot_context();
    int packed = size == 2 && (type == GL_INT || type == GL_FLOAT) ? 8 :
                 size == 3 && type == GL_SHORT ? 6 : 0;
    if (index < ARR_ATTRIBUTES && packed &&
        (stride == packed || !stride) && attrib_snapshot(c) && !c->buffers_only &&
        !c->arrays.vertex && !c->arrays.attrib[index].buffer) {
        gl_array_source_t *s = &c->arrays.attrib[index];
        c->arrays.stream.buffer = NULL;
        c->batch_int_xy = NULL;
        /* The packed short case above proves size 3 and stride 6. Keep
         * the layout only when replacing its base with a checked range.
         * append_projected still reloads all six bytes of each point. */
        c->batch_xyz = c->batch_xyz && index == 0 && type == GL_SHORT &&
            !normalized && pointer && (uintptr_t)pointer <= (uintptr_t)-1 - 65536u * 6u;
        s->pointer = (uintptr_t)pointer;
        s->components = size;
        s->type = type;
        s->requested_stride = stride;
        s->stride = packed;
        s->normalized = normalized;
        return;
    }
    attrib_pointer_general(index, size, type, normalized, stride, pointer);
}

/* Prove the entire interval fits before computing an address. For raw
 * pointers there is no allocation length in the GL API, only wrap checks. */
static const u8 *arrays_address(const gl_buffer_t *b, uintptr_t start, size_t stride,
                                unsigned element, size_t width)
{
    if (!stride || (!b && (!start || g_ctx->buffers_only)) || (b && (b->quarantined || b->mapped))) return NULL;
    size_t limit = b ? b->length : (size_t)-1;
    if (start > limit || width > limit - start ||
        element > (limit - start - width) / stride) return NULL;
    size_t offset = start + stride * element;
    return b ? b->bytes + offset : (const u8 *)offset;
}

static const u8 *arrays_element(const gl_array_source_t *s, unsigned element)
{
    return arrays_address(s->buffer, s->pointer, s->stride, element,
                          arrays_width(s->type) * (size_t)s->components);
}

/* Byte-copy each component so interleaved, unaligned input is legal. */
static float arrays_component(const u8 *p, int type, bool normalized)
{
    float value, scale;
    switch (type) {
    case GL_FLOAT: memcpy(&value, p, 4); return value;
    case GL_BYTE: { i8 v; memcpy(&v, p, 1); value = v; scale = 127; break; }
    case GL_UNSIGNED_BYTE: value = *p; scale = 255; break;
    case GL_SHORT: { i16 v; memcpy(&v, p, 2); value = v; scale = 32767; break; }
    case GL_UNSIGNED_SHORT: { u16 v; memcpy(&v, p, 2); value = v; scale = 65535; break; }
    case GL_INT: { i32 v; memcpy(&v, p, 4); value = (float)v; scale = 2147483647.0f; break; }
    default: { u32 v; memcpy(&v, p, 4); value = (float)v; scale = 4294967295.0f; break; }
    }
    if (!normalized) return value;
    return value < -scale ? -1.0f : value / scale;
}

static bool arrays_read(const gl_array_source_t *s, unsigned element, float out[4])
{
    if (!s->enabled) return false;
    const u8 *p = arrays_element(s, element);
    if (!p) return false;
    out[0] = out[1] = out[2] = 0;
    out[3] = 1;
    size_t width = arrays_width(s->type);
    for (int i = 0; i < s->components; ++i)
        out[i] = arrays_component(p + width * (size_t)i, s->type, s->normalized);
    return true;
}

static bool arrays_attrib(unsigned index, unsigned element, float out[4])
{
    if (index >= ARR_ATTRIBUTES) return false;
    gl_array_source_t *s = &g_ctx->arrays.attrib[index];
    if (s->enabled)
        return arrays_read(s, s->divisor ? g_ctx->arrays.instance / s->divisor : element, out);
    if (index == 1) resolve_rgb(g_ctx);
    memcpy(out, g_ctx->arrays.current[index], 4 * sizeof(float));
    return true;
}

static __attribute__((noinline)) void attrib_general(unsigned index, float x, float y, float z, float w)
{
    if (!outside_attributes()) return;
    if (index >= ARR_ATTRIBUTES) return gl_error(GL_INVALID_VALUE);
    replace_rgb(g_ctx, index);
    memcpy(g_ctx->arrays.current[index], (float[]){x, y, z, w}, 4 * sizeof(float));
}

static inline void attrib_set(unsigned index, float x, float y, float z, float w)
{
    cz_gl_ctx_t *c = gl_hot_context();
    if (index < ARR_ATTRIBUTES && c && !c->lost && !c->failure && (c->batch_int_xy || attrib_snapshot(c))) {
        replace_rgb(c, index);
        float *v = c->arrays.current[index];
        v[0] = x;
        v[1] = y;
        v[2] = z;
        v[3] = w;
        return;
    }
    attrib_general(index, x, y, z, w);
}

void glVertexAttrib4f(unsigned index, float x, float y, float z, float w)
{
    attrib_set(index, x, y, z, w);
}

static void arrays_vertex(unsigned element)
{
    gl_array_source_t *s = g_ctx->arrays.fixed;
    float v[4];
    if (arrays_read(&s[ARR_COLOR], element, v)) glColor4f(v[0], v[1], v[2], v[3]);
    if (arrays_read(&s[ARR_NORMAL], element, v)) glNormal3f(v[0], v[1], v[2]);
    if (arrays_read(&s[ARR_TEX], element, v)) glTexCoord4f(v[0], v[1], v[2], v[3]);
    if (arrays_read(&s[ARR_POSITION], element, v)) glVertex4f(v[0], v[1], v[2], v[3]);
}

static unsigned arrays_index(const u8 *indices, size_t width, unsigned i)
{
    const u8 *p = indices + width * i;
    if (width == 1) return *p;
    if (width == 2) { u16 v; memcpy(&v, p, 2); return v; }
    u32 v;
    memcpy(&v, p, 4);
    return v;
}

#ifndef CZ_USER_LIB
/* Keep the original VBOs live until the next barrier. Indices, unlike
 * attributes, may be client memory and must be consumed at call time.
 * Preflight each appended draw before publishing any of its indices. */
static bool append_indices(cz_gl_ctx_t *c, unsigned first, unsigned count,
                           const u8 *indices, size_t width)
{
    if (c->batch_count >= c->vert_max || count > c->vert_max - c->batch_count) return false;
    if (c->packed_words) return pack_append(c, first, count, indices, width);
    /* stage_inputs can fetch declared inputs even if optimized away.
     * Do not defer any client array past the call that supplied it. */
    if (!c->batch_indexed) {
        for (unsigned j = 0; j < ARR_ATTRIBUTES; ++j) {
            const gl_array_source_t *a = &c->arrays.attrib[j];
            if (a->enabled && (!a->buffer || a->divisor)) return false;
        }
    }
    if (!c->batch_indices) {
        c->batch_indices = cz_malloc(c->vert_max * sizeof(u32));
        if (!c->batch_indices) return false;
    }
    u32 *dst = c->batch_indices + c->batch_count;
    unsigned last = 0;
    for (unsigned j = 0; j < count; ++j) {
        dst[j] = indices ? arrays_index(indices, width, j) : first + j;
        if (dst[j] > last) last = dst[j];
    }
    for (unsigned j = 0; j < ARR_ATTRIBUTES; ++j) {
        const gl_array_source_t *a = &c->arrays.attrib[j];
        if (a->enabled && !arrays_element(a, last)) return false;
    }
    if (!c->batch_count) c->batch_calls = 0;
    ++c->batch_calls;
    c->batch_count += count;
    c->batch_indexed = true;
    return true;
}
#endif

static void arrays_draw(int mode, unsigned first, unsigned count,
                        const u8 *indices, size_t width, unsigned instances)
{
    if (!count || !instances) return;
    cz_gl_ctx_t *c = g_ctx;
    gl_arrays_t *a = &c->arrays;
    bool shader = shader_active();
    if (a->feedback[a->tf_name].active && !a->feedback[a->tf_name].paused) {
        if (!shader || indices || mode != a->feedback[a->tf_name].mode || a->feedback[a->tf_name].program != c->shader.current)
            return gl_error(GL_INVALID_OPERATION);
        unsigned primitive = mode == GL_POINTS ? 1 : mode == GL_LINES ? 2 : 3;
        count -= count % primitive;
        if (!count) return;
        if (!tf_preflight((u64)count * instances)) return gl_error(GL_INVALID_OPERATION);
    }
    if (!shader && !a->fixed[ARR_POSITION].enabled) return;
    /* Preflight all sources before glBegin, including a bad final index. */
    unsigned last = first + count - 1;
    if (indices) {
        last = 0;
        for (unsigned i = 0; i < count; ++i) {
            unsigned index = arrays_index(indices, width, i);
            if (index > last) last = index;
        }
    }
    const gl_array_source_t *src = shader ? a->attrib : a->fixed;
    /* A direct record covers every enabled shader input with divisor
     * zero. Always validate the current store and the new last element. */
    const gl_stream_layout_t *layout = &a->stream;
    if (!shader || !layout->buffer || layout->program != c->shader.current ||
        !arrays_address(layout->buffer, layout->start, layout->stride, last, layout->bytes)) {
        unsigned n = shader ? ARR_ATTRIBUTES : ARR_FIXED_COUNT;
        unsigned active = shader ? shader_attrib_mask() : ~0u;
        for (unsigned i = 0; i < n; ++i) {
            if (!(active & (1u << i))) continue;
            unsigned end = src[i].divisor ? (instances - 1) / src[i].divisor : last;
            if (src[i].enabled && !arrays_element(&src[i], end)) {
                gl_error(GL_INVALID_OPERATION);
                return;
            }
        }
    }
    /* Each instance starts a fresh strip, fan or loop. No expanded vertex
     * buffer is allocated, and preflight covers the whole draw. */
    u64 next_yield = instances >= 32 ? cz_time_us() + 5000 : 0;
    for (a->instance = 0; a->instance < instances; ++a->instance) {
        glBegin(mode);
        if (!gl_inside()) break;
        bool ok = true;
        bool capture = a->feedback[a->tf_name].active && !a->feedback[a->tf_name].paused;
        bool triangles = mode == GL_TRIANGLES || mode == GL_TRIANGLE_STRIP ||
                         mode == GL_TRIANGLE_FAN || mode == GL_QUADS;
        bool raster = triangles || mode == GL_POINTS;
        /* Validate the framebuffer in glBegin even for side-effect-free draws. */
        bool done = shader && !capture && (a->discard ||
                    (!tex_draw_mask(&c->texture) && !c->depth_test && !c->stencil));
#ifndef CZ_USER_LIB
        raster |= mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP;
#endif
        if (!done && shader && !capture && c->layer && mode == GL_TRIANGLES)
            done = layer_gather(c, first, count, indices, width);
        if (!done && shader && !capture && raster)
            done = native_draw(first, count, indices, width);
#ifndef CZ_USER_LIB
        if (shader && capture && (a->discard || raster))
            done = native_feedback(first, count, !a->discard);
#endif
        if (!done) {
#ifndef CZ_USER_LIB
            if (shader && !c->reference) ++c->native.scalar_draws;
#endif
            for (unsigned i = 0; i < count; ++i) {
                unsigned element = indices ? arrays_index(indices, width, i) : first + i;
                if (shader) {
                    if (!shader_array_vertex(element)) {
                        gl_error(GL_INVALID_OPERATION);
                        ok = false;
                        break;
                    }
                } else arrays_vertex(element);
            }
        }
        glEnd();
        if (!ok || g_ctx->failure) break;
        if ((a->instance & 31) == 31 && cz_time_us() >= next_yield) {
            cz_yield();
            next_yield = cz_time_us() + 5000;
        }
    }
    a->instance = 0;
}

void glDrawArraysInstanced(int mode, int first, int count, int instances)
{
#ifndef CZ_USER_LIB
    cz_gl_ctx_t *c = g_ctx;
    if (c && c->batch_count && !c->batch_stride && mode == GL_TRIANGLES && instances == 1 &&
        first >= 0 && count > 0 && count % 3 == 0 &&
        (c->batch_indexed ? append_indices(c, first, count, NULL, 0) : extend_stream(c, first, count)))
        return;
#endif
    if (!outside()) return;
    if (!gl_valid_mode(mode)) { gl_error(GL_INVALID_ENUM); return; }
    if (first < 0 || count < 0 || instances < 0) return gl_error(GL_INVALID_VALUE);
    arrays_draw(mode, (unsigned)first, (unsigned)count, NULL, 0, (unsigned)instances);
}

void glDrawArrays(int mode, int first, int count)
{
    glDrawArraysInstanced(mode, first, count, 1);
}

void glDrawElementsInstanced(int mode, int count, int type, const void *indices, int instances)
{
#ifndef CZ_USER_LIB
    cz_gl_ctx_t *c = g_ctx;
    if (c && c->batch_indexed && mode == GL_TRIANGLES && instances == 1 &&
        count > 0 && count % 3 == 0 && (unsigned)count <= c->vert_max - c->batch_count &&
        (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT)) {
        size_t step = arrays_width(type);
        gl_buffer_t *ebo = c->arrays.vao->element;
        const u8 *last = arrays_address(ebo, (uintptr_t)indices, step, count - 1, step);
        if (last && append_indices(c, 0, count, last - (count - 1) * step, step)) return;
    }
#endif
    if (!outside()) return;
    if (!gl_valid_mode(mode) ||
        (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)) {
        gl_error(GL_INVALID_ENUM);
        return;
    }
    if (count < 0 || instances < 0) return gl_error(GL_INVALID_VALUE);
    if (!count || !instances) return;
    size_t width = arrays_width(type);
    gl_buffer_t *b = g_ctx->arrays.vao->element;
    if (!arrays_address(b, (uintptr_t)indices, width, (unsigned)count - 1, width)) {
        gl_error(GL_INVALID_OPERATION);
        return;
    }
    arrays_draw(mode, 0, (unsigned)count, arrays_address(b, (uintptr_t)indices, width, 0, width),
                width, (unsigned)instances);
}

static inline bool layer_triangle(int mode, int count, int type, const void *indices)
{
    return mode == GL_TRIANGLES && count == 3 && type == GL_UNSIGNED_SHORT &&
        indices && (uintptr_t)indices <= (uintptr_t)-1 - 3 * sizeof(u16);
}

static __attribute__((noinline)) void elements_general(int mode, int count, int type, const void *indices)
{
    /* Growth may block. Keep it out of the small-draw leaf routine. */
    if (mode == GL_TRIANGLES && type == GL_UNSIGNED_SHORT && (count == 3 || count == 6)) {
        cz_gl_ctx_t *c = gl_hot_context();
        if (attrib_snapshot(c) && c->batch_first &&
            (c->batch_count + (unsigned)count) * c->batch_stride >
                c->layer_capacity * LAYER_WORDS * sizeof(float)) {
            flush_stream(c);
            if (!c->failure && !c->nverts) layer_make_room(c);
        }
    }
    /* Consecutive flat-colour client triangles can share a layer submission.
     * Prove pointer arithmetic for every possible u16 index without reading
     * the indices twice. Buffer-backed sources use normal range checks. */
    if (layer_triangle(mode, count, type, indices)) {
        cz_gl_ctx_t *c = cz__gl_bound();
        if (c && !c->classic && c->layer && !c->in_begin && !c->lost && !c->buffers_only &&
            !c->batch_count && !c->nverts) {
            /* Reuse layout validation only. The caller can change both
             * positions and indices between draws, so read them every time. */
            const gl_array_source_t *s = c->arrays.fixed, *p = &s[ARR_POSITION];
            if (!c->arrays.vao->element && p->enabled && !p->buffer && p->type == GL_INT && p->components == 2 &&
                p->stride == 8 && p->pointer && p->pointer <= (uintptr_t)-1 - 65536u * 8 &&
                !s[ARR_COLOR].enabled && !s[ARR_NORMAL].enabled && !s[ARR_TEX].enabled &&
                layer_ortho(c)) {
                if (c->layer_count == c->layer_capacity) layer_make_room(c);
                c->layer_client = (const void *)p->pointer;
                layer_indexed(c, c->layer_client, indices);
                return;
            }
        }
    }
    glDrawElementsInstanced(mode, count, type, indices, 1);
}

#ifndef CZ_USER_LIB
static bool append_projected(cz_gl_ctx_t *c, const u8 *indices);
#endif

/* Keep first draws, XY quads and the other layout checks out of the
 * repeated triangle path. Only count and indices vary at this point. */
static __attribute__((noinline)) void elements_small(cz_gl_ctx_t *c, int count,
                                                      const void *indices)
{
    /* Both small-draw paths use the same checked binding. A failed
     * append does not block or change context ownership. */
    if (c && !c->lost) {
        if (!c->failure &&
            (c->batch_int_xy || (c->batch_stride == 20 && c->batch_count &&
             !c->in_begin && !c->draining && c->mode == GL_TRIANGLES &&
             !c->buffers_only && !c->arrays.vao->element)) &&
            elf_append_xy(c, indices, count)) return;
        if (c->batch_stride == 24 && attrib_snapshot(c) && c->mode == GL_TRIANGLES &&
            !c->buffers_only && !c->arrays.vao->element &&
            elf_append_xyz(c, indices, count)) return;
        /* Client-state changes, glBegin and buffers-only transitions
         * all revoke layer_client before accepting more commands. */
        if (count == 3 && c->layer_client && c->layer_ready &&
            c->layer_count < c->layer_capacity)
            return layer_indexed(c, c->layer_client, indices);
    }
    elements_general(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, indices);
}

void glDrawElements(int mode, int count, int type, const void *indices)
{
#ifndef CZ_USER_LIB
    /* Test the fixed-size range before looking up the owner. Once the
     * signature is known, only the index pointer must survive the call.
     * Layout changes and drains revoke the XYZ layout proof. */
    if (layer_triangle(mode, count, type, indices)) {
        cz_gl_ctx_t *c = gl_hot_context();
        if (c && projected_ready(c)) {
            if (!append_projected(c, indices))
                elements_general(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
            return;
        }
        return elements_small(c, 3, indices);
    }
    if (count == 6 &&
#else
    if ((count == 3 || count == 6) &&
#endif
        mode == GL_TRIANGLES && type == GL_UNSIGNED_SHORT && indices &&
        (uintptr_t)indices <= (uintptr_t)-1 - (unsigned)count * sizeof(u16))
        return elements_small(gl_hot_context(), count, indices);
    elements_general(mode, count, type, indices);
}

/* Consecutive indexed draws share the current attributes. Do not keep
 * client pointers or a checked context across a potentially blocking call. */
void glMultiDrawElements(int mode, const int *counts, int type,
                         const void *const *indices, int drawcount)
{
    if (drawcount < 0 || (drawcount && (!counts || !indices)))
        return gl_error(GL_INVALID_VALUE);
    if (!gl_valid_mode(mode) ||
        (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT))
        return gl_error(GL_INVALID_ENUM);
    for (int i = 0; i < drawcount; ++i)
        if (counts[i] < 0) return gl_error(GL_INVALID_VALUE);
#ifndef CZ_USER_LIB
    cz_gl_ctx_t *c = gl_hot_context();
#endif
    for (int i = 0; i < drawcount; ++i) {
        if (!counts[i]) continue;
#ifndef CZ_USER_LIB
        if (c && projected_ready(c) && layer_triangle(mode, counts[i], type, indices[i]) &&
            append_projected(c, indices[i])) continue;
#endif
        glDrawElements(mode, counts[i], type, indices[i]);
#ifndef CZ_USER_LIB
        c = gl_hot_context();
#endif
    }
}
