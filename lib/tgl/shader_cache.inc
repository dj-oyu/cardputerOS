/* Completed programs only. No SD input can supply executable QPU words.
 * The kernel heap and this LRU are core-0 only. Lookup, copying and
 * insertion never yield. Compilation may yield and runs outside the LRU. */
enum { CACHE_LIMIT = 4 * 1024 * 1024, CACHE_SLOTS = 32 };
typedef struct {
    sl_prog_t *program;
    sl_stage_t *layout;
    size_t bytes, len;
    u64 age;
    char src[];
} sl_entry;

static sl_entry *entries[CACHE_SLOTS];
static size_t retained;
static u64 clock_hand;
static u32 hits, misses;
#if defined(CZ_FOX_BENCH) || defined(SL_CACHE_TEST)
static u64 cache_revision;

u64 sl_cache_revision(void) { return cache_revision; }

const sl_prog_t *sl_cache_get(unsigned i, const char **src, size_t *len, u32 *kind)
{
    for (unsigned j = 0; j < CACHE_SLOTS; ++j) {
        const sl_entry *e = entries[j];
        if (!e || i--) continue;
        *src = e->src;
        *len = e->len;
        *kind = !e->layout ? 0 : e->layout->vertex ? 1 : 2;
        return e->program;
    }
    return NULL;
}
#endif

static void forget(unsigned i)
{
    sl_entry *e = entries[i];
    if (!e) return;
#if defined(CZ_FOX_BENCH) || defined(SL_CACHE_TEST)
    ++cache_revision;
#endif
    retained -= e->bytes;
    sl_free(e->program);
    cz_free(e->layout);
    cz_free(e);
    entries[i] = NULL;
}

#if defined(CZ_FOX_BENCH) || defined(SL_CACHE_TEST)
void sl_cache_reset(void)
{
    for (unsigned i = 0; i < CACHE_SLOTS; ++i) forget(i);
    hits = misses = 0;
}

void sl_cache_stats(u32 *hit, u32 *miss, u32 *bytes)
{
    *hit = hits;
    *miss = misses;
    *bytes = (u32)retained;
}
#endif

/* Independent ownership keeps running contexts valid across eviction.
 * Keep only live words, never the compiler's scratch capacity. */
static sl_prog_t *duplicate_program(const sl_prog_t *p)
{
    sl_prog_t *q = cz_malloc(sizeof(*q));
    if (!q) return NULL;
    *q = *p;
    memset(q->variant, 0, sizeof(q->variant));
    q->ins = q->raw = q->pre = NULL;
    q->code = q->plain = NULL;
    q->k = NULL;
#define COPY_ARRAY(field, count) do { \
    if (p->count) { \
        size_t bytes = (size_t)p->count * sizeof(*p->field); \
        q->field = cz_malloc(bytes); \
        if (!q->field) { sl_free(q); return NULL; } \
        memcpy(q->field, p->field, bytes); \
    } \
} while (0)
    COPY_ARRAY(ins, n);
    COPY_ARRAY(raw, nraw);
    COPY_ARRAY(pre, npre);
    COPY_ARRAY(k, nk);
    COPY_ARRAY(code, words);
    COPY_ARRAY(plain, plain_words);
#undef COPY_ARRAY
    for (u32 i = 0; i < SL_VARIANTS; i++) if (p->variant[i]) {
        q->variant[i] = duplicate_program(p->variant[i]);
        if (!q->variant[i]) { sl_free(q); return NULL; }
    }
    return q;
}

/* NULL layout selects the complete screen-space QPU program. */
static sl_entry *find_shader(const char *src, size_t len, const sl_stage_t *layout)
{
    for (unsigned i = 0; i < CACHE_SLOTS; ++i) {
        sl_entry *e = entries[i];
        if (e && e->len == len && !!e->layout == !!layout &&
            (!layout || e->layout->vertex == layout->vertex) && !memcmp(e->src, src, len))
            return e;
    }
    return NULL;
}

static sl_prog_t *reuse_shader(const char *src, size_t len, sl_stage_t *layout)
{
    sl_entry *e = find_shader(src, len, layout);
    if (e) {
        sl_prog_t *p = duplicate_program(e->program);
        if (p) {
            if (layout) *layout = *e->layout;
            e->age = ++clock_hand;
            ++hits;
            return p;
        }
    }
    ++misses;
    return NULL;
}

static void save_shader(const char *src, size_t len, const sl_stage_t *layout, const sl_prog_t *p)
{
    if (!p || len > CACHE_LIMIT || find_shader(src, len, layout)) return;
    size_t bytes = sizeof(sl_entry) + len + sl_program_bytes(p) +
        (layout ? sizeof(*layout) : 0);
    if (bytes > CACHE_LIMIT) return;
    unsigned slot;
    for (;;) {
        unsigned oldest = CACHE_SLOTS;
        slot = CACHE_SLOTS;
        for (unsigned i = 0; i < CACHE_SLOTS; ++i) {
            if (!entries[i]) slot = i;
            else if (oldest == CACHE_SLOTS || entries[i]->age < entries[oldest]->age) oldest = i;
        }
        if (slot < CACHE_SLOTS && retained + bytes <= CACHE_LIMIT) break;
        forget(oldest);
    }
    sl_entry *e = cz_malloc(sizeof(*e) + len);
    if (!e) return;
    e->layout = layout ? cz_malloc(sizeof(*layout)) : NULL;
    if (layout && !e->layout) { cz_free(e); return; }
    if (layout) *e->layout = *layout;
    e->program = duplicate_program(p);
    if (!e->program) { cz_free(e->layout); cz_free(e); return; }
    memcpy(e->src, src, len);
    e->len = len;
    e->bytes = bytes;
    e->age = ++clock_hand;
    retained += bytes;
    entries[slot] = e;
#if defined(CZ_FOX_BENCH) || defined(SL_CACHE_TEST)
    ++cache_revision;
#endif
}
