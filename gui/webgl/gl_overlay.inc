/* Pixel-space fixed-function layers use the same trusted GLSL compiler,
 * process-local buffers and kernel validation as programmable streams.
 * No synthetic program or VBO names remain visible to the caller. */
static sg_binary *layer_compile(void)
{
    static const char *const src[] = {
        "attribute vec2 pos; attribute vec3 color; varying vec3 rgb;"
        "uniform vec2 scale;"
        "void main(){gl_Position=vec4(pos.x*scale.x,-pos.y*scale.y,0.,1.);rgb=color;}",
        "precision mediump float; varying vec3 rgb;"
        "void main(){gl_FragColor=vec4(rgb,1.);}"
    };
    unsigned id = glCreateProgram();
    if (!id) return NULL;
    for (int i = 0; i < 2; ++i) {
        unsigned s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        if (!s) break;
        glShaderSource(s, 1, &src[i], NULL);
        glCompileShader(s);
        glAttachShader(id, s);
        glDeleteShader(s);
    }
    glBindAttribLocation(id, 0, "pos");
    glBindAttribLocation(id, 1, "color");
    glLinkProgram(id);
    sg_program *p = sg_lookup(id);
    sg_binary *b = p->exe;
    p->exe = NULL;
    glDeleteProgram(id);
    return b;
}

static float *layer_allocate(cz_gl_ctx_t *c, unsigned capacity)
{
    size_t bytes = capacity * LAYER_WORDS * sizeof(float);
    if (c->used_bytes > c->max_bytes || bytes > c->max_bytes - c->used_bytes) return NULL;
#ifdef CZ_USER_LIB
    extern void *cz__gl_elf_stream(size_t);
    float *ptr = cz__gl_elf_stream(bytes);
#else
    float *ptr = cz_memalign(64, bytes);
#endif
    if (ptr) c->used_bytes += bytes;
    return ptr;
}

static float *layer_map(cz_gl_ctx_t *c)
{
    c->layer_capacity = LAYER_CAPACITY;
    return layer_allocate(c, c->layer_capacity);
}

static void layer_free_stream(cz_gl_ctx_t *c)
{
#ifdef CZ_USER_LIB
    cz_dma_free(c->layer_stream);
#else
    cz_free(c->layer_stream);
#endif
    c->used_bytes -= c->layer_capacity * LAYER_WORDS * sizeof(float);
}

/* Grow once on actual overflow. The old stream is already consumed and
 * needs no copy. Charge both allocations during the swap. If either the
 * context budget or the process quota is tight, keep streaming as before. */
static void layer_make_room(cz_gl_ctx_t *c)
{
    layer_flush(c);
    if (c->failure || c->lost || c->layer_growth_tried) return;
    c->layer_growth_tried = true;
    unsigned capacity = 2 * LAYER_CAPACITY;
    float *larger = NULL;
#ifndef CZ_USER_LIB
    /* Projected indexed layers often exhaust both streams. Try a larger
     * slab once, keeping the ordinary growth step for tighter budgets. */
    if (c->compact) {
        larger = layer_allocate(c, 3 * LAYER_CAPACITY);
        if (larger) capacity = 3 * LAYER_CAPACITY;
    }
#endif
    if (!larger) larger = layer_allocate(c, capacity);
    if (!larger) return;
    layer_free_stream(c);
    c->layer_stream = larger;
    c->layer_capacity = capacity;
#ifndef CZ_USER_LIB
    if (c->compact) {
        struct layer_compact *old = c->compact;
        old->vertices = 0;
        c->compact = NULL;
        /* compact_reserve uses GL-charged storage, unlike layer_allocate. */
        if (compact_reserve(c)) gl_release(old, false);
        else c->compact = old;
    }
#endif
}

static void layer_release(cz_gl_ctx_t *c)
{
    sg_free_binary(c->layer_private);
    if (c->layer_stream && !c->lost) layer_free_stream(c);
}

static bool layer_submit(cz_gl_ctx_t *c, const float *stream, unsigned count)
{
    if (!count) return true;
    if (c->failure || submitting || (frame_owner && frame_owner != c)) {
        if (!c->failure) c->failure = -CZ_EBUSY;
        return false;
    }
    sg_binary *b = c->layer_private;
    float scale[] = {2.f/(16*c->w), 2.f/(16*c->h)};
    memcpy(b->values[0], scale, sizeof(scale));
    cz_v3d_linked_draw_t d = {
        .program=b->native, .vertices=stream, .vertex_stride=5*sizeof(float), .count=count,
        .vertex_uniform_count=b->vs.stage->program->uniforms,
        .vertex_uniforms=b->values[0], .fragment_uniforms=b->values[1],
        .width=c->w, .height=c->h, .out=c->out, .clear=c->background,
        .faces=3, .retain=!c->solid
    };
    if (c->scissor && !cz_v3d_linked_scissor(&d, c->box)) return true;
    submitting = c;
#ifdef CZ_USER_LIB
    int rc = cz__gl_elf_submit(&b->handle, b->linked_sources, &d, false);
#else
    int rc = cz_v3d_submit_linked(&d);
#endif
    submitting = NULL;
    cz_waitq_wake_all(&frame_events);
    if (rc) {
        c->failure = rc;
        if (rc == -CZ_ETIMEDOUT || rc == -CZ_EIO) c->lost = true;
        gl_error(GL_INVALID_OPERATION);
        return false;
    }
    damage_stream(c, b, stream, count, d.vertex_stride);
    c->pending_clear = c->solid = false;
    c->submitted += count / 3;
    ++c->native.draws;
    ++c->native.direct;
    ++c->native.submits;
    return true;
}

cz_gl_ctx_t *cz_gl_create_layer(int w, int h)
{
    cz_gl_ctx_t *c = cz_gl_create_cached(w,h);
    if (!c) return NULL;
    if (!cz_is_emulated() && !(w & 7) && w <= CZ_LCD_WIDTH && h <= CZ_LCD_HEIGHT) {
        sg_binary *b = layer_compile();
        c->layer_private = b;
#ifdef CZ_USER_LIB
        c->layer = b && b->linked_sources;
#else
        c->layer = b && b->native;
#endif
        if (!c->layer || !(c->layer_stream = layer_map(c))) {
            cz_gl_destroy(c);
            return NULL;
        }
    }
    return c;
}

bool cz_gl_present_layer(cz_gl_ctx_t *c, int x, int y)
{
    if (!c || c->classic || c->rgba_default || cz_gl_end_frame(c, NULL) < 0)
        return false;
    const u16 *pixels = cz_gl_output(c);
    if (!pixels) return false;
    cz_gfx_blit_key(x, y, c->w, c->h, pixels, CZ_BLACK);
    return true;
}
