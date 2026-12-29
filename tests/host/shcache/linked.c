/* Include in the same allocator environment as gl_frontend.c. A shared
 * link must outlive the context that populated the cache. */
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#define CZ_FOX_BENCH
#include <cz/v3d_linked.h>
static void *cz_malloc(size_t size) { return malloc(size); }
static void cz_free(void *p) { free(p); }
static int *current;
static void *charge(size_t bytes)
{
    int **owner = malloc(sizeof(*owner) + bytes);
    *owner = current;
    ++*current;
    return owner + 1;
}
static void release(void *p)
{
    int **owner = (int **)p - 1;
    --**owner;
    free(owner);
}
#define cz_malloc(n) charge(n)
#define cz_free(p) release(p)
typedef struct { unsigned volume_mask, array_mask; bool pixel_grid; } mock_layout;
typedef mock_layout sl_stage_t;
static struct { bool layer; } mock_ctx, *g_ctx = &mock_ctx;
typedef struct { void *program; mock_layout layout; } sg_stage;
typedef struct { sg_stage *stage; } ir;
typedef struct { const char *source; bool source_current; ir ir; } sg_shader;
typedef struct { sg_shader *attached[2]; } sg_program;
typedef struct { ir vs, fs; u8 from[32]; } sg_binary;
static unsigned generated;
static bool sl_native_vertex(void *p, mock_layout *layout, sl_native_t *n)
{
    n->vs.words = ++generated;
    return true;
}
static bool sl_native_fragment(void *p, mock_layout *layout, u8 *from, sl_native_t *n)
{
    return !layout->volume_mask && !layout->array_mask;
}
#include "../../../gui/webgl/gl_link_cache.inc"

int main(void)
{
    current = calloc(1, sizeof(*current));
    void *local = cz_malloc(16);
    sg_stage a = {0}, b = {0};
    sg_shader vs = {"vs", true, {&a}}, fs = {"fs", true, {&b}};
    sg_program p = {{&vs, &fs}};
    sg_binary link = {{&a}, {&b}, {0}};
    sl_native_t n = {0};
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 1);
    cz_free(local);
    assert(!*current);
    free(current);
    current = NULL;
    n.vs.words = 0;
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 1);
    link.from[1] = 1;
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 2);
    fs.source_current = false;
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 3);
    fs.source_current = true;
    fs.source = "ff";
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 4);
    u32 h, m, bytes;
    cz__gl_linked_stats(&h, &m, &bytes);
    assert(h == 1 && m == 3 && bytes > 0);
    const void *key;
    size_t len;
    assert(cz__gl_linked_get(0, &key, &len)->vs.words == 4 && len == 48);
    assert(!memcmp((const char *)key + 44, "vsff", 4));
    char big[65537];
    memset(big, 'A', 65536);
    big[65536] = 0;
    vs.source = big;
    for (int i = 0; i < 40; i++) {
        big[0] = 'A' + i;
        assert(sg_build_native(&p, &link, &n));
        cz__gl_linked_stats(&h, &m, &bytes);
        assert(bytes <= LINK_LIMIT && cz__gl_linked_count() <= LINK_SLOTS);
    }
    cz__gl_linked_reset();
    cz__gl_linked_stats(&h, &m, &bytes);
    assert(!h && !m && !bytes && n.vs.words == 44);
    /* A program waiting for draw-time texture dimensions is not a
     * completed cache entry, even if coordinate/vertex code exists. */
    b.layout.volume_mask = 1;
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 45);
    assert(!cz__gl_linked_count());
    b.layout = (mock_layout){.array_mask=1};
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 46);
    assert(!cz__gl_linked_count());
    b.layout = (mock_layout){0};
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 47);
    int live = 0;
    current = &live;
    g_ctx->layer = true;
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 48);
    assert(!live);
    current = NULL;
    g_ctx->layer = false;
    assert(sg_build_native(&p, &link, &n) && n.vs.words == 47);
    cz__gl_linked_reset();
    puts("linked cache owner lifetime and eviction passed");
}
