/* Only dynamic frontend payloads count against the caller's budget.
 * Keep a separate owner for destruction of a non-current context. */
enum { GL_PAYLOAD_LIMIT = 8 * 1024 * 1024 };
void cz_gl_set_limits(cz_gl_ctx_t *c, size_t bytes, u32 objects)
{
    if (!c || c->worker) return;
    size_t ceiling = GL_PAYLOAD_LIMIT;
#ifndef CZ_USER_LIB
    /* Reserve extensions at configuration time. Lowering a limit cannot
     * release a reservation still occupied by live objects. */
    ceiling = 64u * 1024 * 1024;
    for (cz_gl_ctx_t *p = contexts; p; p = p->next) {
        if (p == c) continue;
        size_t n = CZ_MAX(p->used_bytes, p->max_bytes);
        if (n > GL_PAYLOAD_LIMIT)
            ceiling -= CZ_MIN(n - GL_PAYLOAD_LIMIT, ceiling - GL_PAYLOAD_LIMIT);
    }
#endif
    c->max_bytes = CZ_MIN(bytes, ceiling);
    c->max_objects = objects;
}

static bool gl_objects_available_for(cz_gl_ctx_t *c, unsigned n)
{
    if (c->max_objects == ~0u) return true;
    unsigned live = 0;
    for (int i = 1; i <= TEX_COUNT; i++) live += !!c->texture.samplers[i];
    for (int i = 1; i <= ARR_VAOS; i++) live += c->arrays.feedback[i].live;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(c->markers); ++i) live += !!c->markers[i].name;
    for (int i = 1; i <= ARR_VAOS; i++) live += !!c->arrays.vaos[i];
    for (int i = 0; i < ARR_BUFFERS; i++) live += !!c->arrays.pool[i].name;
    for (int i = 0; i < SG_SHADERS; i++) live += !!c->shader.objects[i];
    for (int i = 0; i < SG_PROGRAMS; i++) live += !!c->shader.programs[i];
    for (int i = 1; i <= TEX_COUNT; i++) live += c->texture.textures[i];
    for (int i = 1; i <= RBO_COUNT; i++) live += c->texture.rbos[i];
    for (int i = 1; i <= FBO_COUNT; i++) live += c->texture.fbos[i];
    return !n || (live <= c->max_objects && n <= c->max_objects - live);
}

static bool gl_objects_available(unsigned n) { return gl_objects_available_for(g_ctx, n); }

typedef struct { cz_gl_ctx_t *owner; size_t bytes; } gl_charge;
static void *gl_payload(size_t n, size_t width, bool zero, bool dma)
{
    cz_gl_ctx_t *c = g_ctx;
#ifdef CZ_USER_LIB
    dma = false; /* private texture and coverage storage never goes to DMA */
#endif
    size_t prefix = dma ? 64 : sizeof(gl_charge);
    if (!width || n > ((size_t)-1 - prefix) / width) return NULL;
    size_t bytes = n * width;
    if (c->used_bytes > c->max_bytes || bytes > c->max_bytes - c->used_bytes) return NULL;
    u8 *base = dma ? cz_dma_alloc(prefix + bytes, 64) : cz_malloc(prefix + bytes);
    if (!base) return NULL;
    *(gl_charge *)base = (gl_charge){c, bytes};
    c->used_bytes += bytes;
    if (zero) memset(base + prefix, 0, bytes);
    return base + prefix;
}
/* A direct TMU request loads a complete little-endian word. The final
 * R8, RG8, R16F or RGB16F texel can end inside it. Charge the padding
 * only to texture storage and never expose bytes from an adjacent object. */
static void *gl_image_payload(size_t n, size_t width, bool zero)
{
#ifdef CZ_USER_LIB
    return gl_payload(n,width,zero,false);
#else
    if (!width || n > ((size_t)-1 - 3)/width) return NULL;
    size_t bytes = n*width, padded = (bytes + 3) & ~(size_t)3;
    u8 *data = gl_payload(padded,1,zero,false);
    if (data && !zero && padded > bytes) memset(data+bytes,0,padded-bytes);
    return data;
#endif
}

/* Depth doubles as a cached Z/S DMA target. Own entire cache lines even
 * when the allocator puts another live object immediately next to us. */
static float *gl_depth_plane(size_t n)
{
    cz_gl_ctx_t *c = g_ctx;
    size_t bytes = (n * sizeof(float) + 63u) & ~(size_t)63u;
    if (c->used_bytes > c->max_bytes || bytes > c->max_bytes - c->used_bytes) return NULL;
    u8 *base = cz_memalign(64, 64 + bytes);
    if (!base) return NULL;
    *(gl_charge *)base = (gl_charge){c, bytes};
    c->used_bytes += bytes;
    return (float *)(base + 64);
}
static void gl_depth_release(float *depth)
{
    gl_charge *charge = (gl_charge *)((u8 *)depth - 64);
    charge->owner->used_bytes -= charge->bytes;
    cz_free(charge);
}
static void gl_release(void *p, bool dma)
{
    if (!p) return;
#ifdef CZ_USER_LIB
    dma = false;
#endif
    gl_charge *meta = (gl_charge *)((u8 *)p - (dma ? 64 : sizeof(gl_charge)));
    meta->owner->used_bytes -= meta->bytes;
    if (dma) cz_dma_free(meta);
    else cz_free(meta);
}
