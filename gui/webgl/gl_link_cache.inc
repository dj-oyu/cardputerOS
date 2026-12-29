/* Hardware triangle links only. Live executables own their own charged
 * copies, so eviction cannot invalidate a submitted program. Only core 0
 * touches the table and no table operation yields. Parenthesized allocator
 * names bypass gl_frontend's context-local charge macros. A global entry
 * must never retain a pointer to the originating GL context. */
enum { LINK_SLOTS = 16, LINK_LIMIT = 512 * 1024 };
typedef struct {
    u32 vs_len, fs_len;
    u8 from[32];
    u32 pixel_grid;
} sg_link_key;
typedef struct {
    sl_native_t program;
    sg_link_key key;
    char source[];
} sg_link_entry;

static sg_link_entry *sg_links[LINK_SLOTS]; /* most recently used first */
static unsigned sg_link_count;
static u32 sg_link_hits, sg_link_misses, sg_link_bytes;

static void sg_evict_link(void)
{
    sg_link_entry *e = sg_links[--sg_link_count];
    sg_link_bytes -= sizeof(*e) + e->key.vs_len + e->key.fs_len;
    (cz_free)(e);
    sg_links[sg_link_count] = NULL;
}

#ifdef CZ_FOX_BENCH
unsigned cz__gl_linked_count(void) { return sg_link_count; }

const sl_native_t *cz__gl_linked_get(unsigned i, const void **key, size_t *len)
{
    if (i >= sg_link_count) return NULL;
    const sg_link_entry *e = sg_links[i];
    *key = &e->key;
    *len = sizeof(e->key) + e->key.vs_len + e->key.fs_len;
    return &e->program;
}

void cz__gl_linked_reset(void)
{
    while (sg_link_count) sg_evict_link();
    sg_link_hits = sg_link_misses = 0;
}

void cz__gl_linked_stats(u32 *hits, u32 *misses, u32 *bytes)
{
    *hits = sg_link_hits;
    *misses = sg_link_misses;
    *bytes = sg_link_bytes;
}
#endif

static sg_link_entry *sg_find_link(const sg_link_key *key, const char *vs, const char *fs)
{
    for (unsigned i = 0; i < sg_link_count; ++i) {
        sg_link_entry *e = sg_links[i];
        if (memcmp(&e->key, key, sizeof(*key)) ||
            memcmp(e->source, vs, key->vs_len) ||
            memcmp(e->source + key->vs_len, fs, key->fs_len)) continue;
        memmove(sg_links + 1, sg_links, i * sizeof(*sg_links));
        sg_links[0] = e;
        return e;
    }
    return NULL;
}

static bool sg_build_native(sg_program *p, sg_binary *b, sl_native_t *n)
{
    const sg_shader *vs = p->attached[0], *fs = p->attached[1];
    /* glShaderSource can replace the text without recompiling. The old
     * compiled stage remains usable but must not populate a new key. */
    bool cache = vs->source_current && fs->source_current && vs->source && fs->source;
    sg_link_key key = {.pixel_grid = g_ctx->layer};
    if (cache) {
        key.vs_len = strlen(vs->source);
        key.fs_len = strlen(fs->source);
        memcpy(key.from, b->from, sizeof(key.from));
        sg_link_entry *e = sg_find_link(&key, vs->source, fs->source);
        if (e) {
            *n = e->program;
            ++sg_link_hits;
            return true;
        }
        ++sg_link_misses;
    }
    /* Stage cache entries can be shared with non-layer contexts. */
    sl_stage_t *layout = &b->vs.stage->layout;
    if (key.pixel_grid) {
        layout = cz_malloc(sizeof(*layout));
        if (!layout) return false;
        *layout = b->vs.stage->layout;
        layout->pixel_grid = true;
    }
    bool ok = sl_native_vertex(b->vs.stage->program, layout, n);
    if (key.pixel_grid) cz_free(layout);
    if (!ok) return false;
    if (!sl_native_fragment(b->fs.stage->program, &b->fs.stage->layout, b->from, n)) {
        /* Varying layer coordinates need the complete texture shape at draw
         * time. Keep only CS/VS until the direct shader has been built. */
        return n->lod_mask || b->fs.stage->layout.volume_mask || b->fs.stage->layout.array_mask;
    }
    /* The compiler may have yielded while another context linked the
     * same sources. Recheck before inserting a new copy. */
    if (cache && vs->source_current && fs->source_current &&
        vs->ir.stage == b->vs.stage && fs->ir.stage == b->fs.stage &&
        !sg_find_link(&key, vs->source, fs->source)) {
        size_t bytes = sizeof(sg_link_entry) + key.vs_len + key.fs_len;
        if (bytes > LINK_LIMIT) return true;
        while (sg_link_count == LINK_SLOTS || sg_link_bytes + bytes > LINK_LIMIT)
            sg_evict_link();
        sg_link_entry *e = (cz_malloc)(bytes);
        if (!e) return true;
        e->program = *n;
        e->key = key;
        memcpy(e->source, vs->source, key.vs_len);
        memcpy(e->source + key.vs_len, fs->source, key.fs_len);
        memmove(sg_links + 1, sg_links, sg_link_count * sizeof(*sg_links));
        sg_links[0] = e;
        ++sg_link_count;
        sg_link_bytes += bytes;
    }
    return true;
}
