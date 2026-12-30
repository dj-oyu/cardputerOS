/* Only take a snapshot when a setter would overwrite values needed by
 * queued vertices. A sequence of setters between draws costs one copy.
 * Reserve one descriptor for the trailing range, which can use live data. */
struct uniform_runs {
    unsigned n, vertices, words;
    cz_v3d_linked_range_t range[CZ_V3D_LINKED_MAX_RANGES];
    unsigned capacity;
    u32 pool[];
};

static bool save_uniform_run(cz_gl_ctx_t *c, sg_binary *b)
{
    /* Even an empty range can have a cached projection after culling. */
    c->projection_dirty = true;
    /* Projected XY already incorporates all per-draw uniforms. */
    if (c->batch_count && c->batch_projected) return true;
    /* Gathered attributes are already independent of the client's VAO.
     * A snapped pixel stream, however, depends on a single factored MVP. */
    if (!c->batch_count || (c->batch_stride && (!c->layer || c->batch_pixels)) ||
        c->draining ||
        (c->msaa4 && !resolve_candidate(c)) || c->stencil || c->lost || c->failure || c->nverts ||
        !b->native || b->nblock || b->native->instance_mask) return false;
    for (unsigned i = 0; i < b->fs.stage->layout.nsampler; ++i)
        if (b->native->lod_selector[i] || b->native->layer_selector[i]) return false;
    if (!c->runs) {
        unsigned capacity = c->msaa4 ? 131072 : 32768;
        c->runs = cz_calloc(1, sizeof(*c->runs) + capacity * sizeof(u32));
        if (!c->runs) return false;
        c->runs->capacity = capacity;
    }
    struct uniform_runs *r = c->runs;
    if (c->batch_count == r->vertices) return true;
    unsigned vs = b->vs.stage->program->uniforms;
    unsigned fs = b->fs.stage->program->uniforms;
    if (vs > SL_NATIVE_VERTEX_WORDS || fs > SL_MAX_UNIFORMS ||
        r->n + 1 >= cz_v3d_linked_range_limit(b->native) ||
        vs + fs > r->capacity - r->words) return false;
    u32 *dst = r->pool + r->words;
    memcpy(dst, b->values[0], vs * sizeof(u32));
    memcpy(dst + vs, b->values[1], fs * sizeof(u32));
    r->range[r->n++] = (cz_v3d_linked_range_t){
        .vertex_uniforms=dst, .fragment_uniforms=dst + vs,
        .count=c->batch_count - r->vertices
    };
    r->vertices = c->batch_count;
    r->words += vs + fs;
    return true;
}
