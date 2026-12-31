/* Queue client data with a one-call lifetime, then complete the projection
 * groups in reverse order. Compare each slot with the scalar layer path. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <cz/smp.h>
#include "shader_stage.h"
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

typedef struct { int w, h; bool layer; } cz_gl_ctx_t;
typedef struct { const sl_prog_t *program; sl_stage_t layout; } mock_stage;
typedef struct { struct { mock_stage *stage; } vs; u32 values[1][7]; } sg_binary;
typedef struct { i32 x, y; } layer_point;
#include "../../../gui/webgl/gl_project.inc"

static unsigned dispatches;
void cz_parallel_for(int n, cz_par_fn fn, void *arg)
{
    ++dispatches;
    for (int i = n - 1; i >= 0; --i)
        fn(arg, i, i % CZ_MAX_CORES);
}

static const float color_byte[256] = {[255] = 1.0f};
#include "../../../gui/webgl/gl_project_jobs.inc"

static struct project_queue q;
static struct {
    layer_point xy[3];
    float rgb[3];
    bool keep;
} expected[CZ_ARRAY_SIZE(q.in)];

static void enqueue(unsigned i)
{
    layer_projection t = {.co = 16384, .cx = 160, .cy = 79, .zoom = 4,
                          .ox = (int)(i % 37) - 18, .oy = (int)(i % 11) - 5};
    if (i % 3 == 1) { t.co = 0; t.sn = -16384; }
    if (i % 3 == 2) { t.co = 13085; t.sn = 9860; }
    i16 src[3][3] = {{-120, -20, -6}, {450, -40, 60}, {-88, 720, 8}};
    u16 indices[3] = {i % 3, (i + 1) % 3, (i + 2) % 3};
    float rgb[3] = {(i % 251) / 255.f, .25f, .75f};
    switch (i % 5) {
    case 1: indices[2] = indices[0]; break;
    case 2: t.ox = 8000; break;
    case 3: src[0][0] = -8192; src[1][0] = 8191; break;
    case 4: t.sx = -202; t.sy = 131; break;
    }
    layer_point *v = expected[i].xy;
    unsigned mask = 15;
    for (int j = 0; j < 3; j++) {
        const i16 *a = src[indices[j]];
        v[j] = layer_project_exact(&t, a[0], a[1], a[2]);
        mask &= (v[j].x < 0) | ((v[j].x >= 320) << 1) |
                ((v[j].y < 0) << 2) | ((v[j].y >= 158) << 3);
    }
    expected[i].keep = !mask && memcmp(v, v+1, sizeof *v) &&
        memcmp(v, v+2, sizeof *v) && memcmp(v+1, v+2, sizeof *v);
    memcpy(expected[i].rgb, rgb, sizeof rgb);
    assert(project_push(&q, &t, (const u8 *)src, (const u8 *)indices, rgb, true, 0));
    memset(src, 0, sizeof src);
    memset(indices, 0, sizeof indices);
    memset(rgb, 0, sizeof rgb);
}

static void check(unsigned n)
{
    q.count = dispatches = 0;
    for (unsigned i = 0; i < n; ++i)
        enqueue(i);
    assert(q.count == n);
    float first[3 * PROJECT_GROUP * 5 + 1];
    first[3 * PROJECT_GROUP * 5] = -17.f;
    q.first_stream = first;
    project_run(&q);
    assert((dispatches != 0) == (n >= PROJECT_MIN));
    assert(q.span && q.span <= PROJECT_GROUP);
    assert(first[3 * PROJECT_GROUP * 5] == -17.f);
    q.first_stream = NULL;
    unsigned k = 0;
    for (unsigned i = 0; i < n; ++i) {
        const struct project_block *b = &q.blocks[i / q.span];
        if (expected[i].keep) {
            for (int j = 0; j < 3; ++j) {
                assert(k < b->count && b->indices[k] < b->vertices);
                const float *v = (i < q.span ? first : b->stream) + 5 * b->indices[k++];
                int x = expected[i].xy[j].x - 160, y = expected[i].xy[j].y - 79;
                assert(v[0] == x*16.f + (x < 0 ? -.25f : .25f));
                assert(v[1] == y*16.f + (y < 0 ? -.25f : .25f));
                assert(!memcmp(v+2, expected[i].rgb, 3*sizeof(float)));
            }
        }
        if (i + 1 == n || (i + 1) % q.span == 0) {
            assert(k == b->count);
            k = 0;
        }
    }
}

static void check_fallback(void)
{
    layer_projection t = {.co = 16384, .cx = 160, .cy = 79, .zoom = 4};
    i16 src[3][3] = {{0, 0, 0}, {16, 0, 0}, {0, 16, 0}};
    const u16 ids[] = {0, 1, 2};
    const float rgb[] = {0, 0, 1};
    /* A failed enqueue must leave all earlier draws intact. */
    assert(q.count == PROJECT_LIMIT);
    assert(!project_push(&q, &t, (const u8 *)src, (const u8 *)ids, rgb, true, 0));
    assert(q.count == PROJECT_LIMIT);
    q.count = 0;
    enqueue(0);
    src[2][2] = -8193;
    assert(!project_push(&q, &t, (const u8 *)src, (const u8 *)ids, rgb, true, 0));
    src[2][2] = 8192;
    assert(!project_push(&q, &t, (const u8 *)src, (const u8 *)ids, rgb, true, 0));
    src[2][2] = 0;
    t.oy = 8193;
    assert(!project_push(&q, &t, (const u8 *)src, (const u8 *)ids, rgb, true, 0));
    t.oy = 0;
    t.zoom = 3;
    assert(!project_push(&q, &t, (const u8 *)src, (const u8 *)ids, rgb, true, 0));
    assert(q.count == 1);
    project_run(&q);
    assert(q.blocks[0].count == 3);
}

static void check_reuse(void)
{
    layer_projection t = {.co=16384, .cx=160, .cy=79, .zoom=4};
    const i16 xyz[] = {0,0,0, 32,0,0, 0,32,0};
    u8 bytes[sizeof xyz+1], ids[7] = {0,0,0,1,0,2,0};
    memcpy(bytes+1, xyz, sizeof xyz);
    float green[3] = {0,1,0};
    q.count = 0;
    for (int i=0; i<5; ++i) {
        if (i==3) t.ox=80;
        assert(project_push(&q, &t, bytes+1, ids+1, green, i==0 || i==3,
                            (i<2 || i==4) ? 0xff0000ffu : 0));
    }
    /* The first three draws share one snapshot, regardless of color
     * representation. A changed uniform starts the next dense slot. */
    assert(q.last_transform == 1);
    for (int i=0; i<5; ++i)
        assert((q.in[i].transform & 0x7fff) == (i >= 3));
    project_run(&q);
    const struct project_block *b = q.blocks;
    assert(b->count == 15 && b->vertices == 12);
    for (int i=0;i<3;++i) assert(b->indices[i]==b->indices[3+i]);
    assert(b->stream[2]==1 && b->stream[3]==0);
    assert(b->stream[5*b->indices[6]+3]==1);
    assert(b->stream[5*b->indices[9]]==80.25f);
    /* Restoring the same packed colour after a float draw must decode it
     * again, rather than reusing the intervening green vertex values. */
    assert(b->stream[5*b->indices[12]+2]==1 && b->stream[5*b->indices[12]+3]==0);
    for (int i=-32768;i<=32767;++i) {
        i16 x=i;
        memcpy(bytes+1,&x,2);
        q.count=0;
        bool ok=project_push(&q,&t,bytes+1,ids+1,green,true,0);
        assert(ok==(i>=-8192 && i<8192));
        if (ok) assert(!q.last_transform && !q.in[0].transform);
    }
}

static void check_project_load(void)
{
    struct project_load load = {0};
    /* One heavy draw, or many widely spaced draws, must not request boost. */
    for (unsigned i = 1; i <= 16; ++i)
        assert(!project_busy(&load, 200000u * i, PROJECT_LIMIT));
    for (unsigned i = 1; i < 15; ++i)
        assert(!project_busy(&load, 3200000u + 1000*i, PROJECT_LIMIT));
    assert(project_busy(&load, 3215000, PROJECT_LIMIT));
    for (unsigned i = 1; i <= 16; ++i)
        assert(!project_busy(&load, 3215000u + 1000*i, PROJECT_LIMIT));
    for (unsigned i = 1; i < 8; ++i)
        assert(!project_busy(&load, 3320000u + 1000*i, PROJECT_LIMIT));
    assert(project_busy(&load, 3328000, PROJECT_LIMIT));
    for (unsigned i = 0; i < 8; ++i)
        assert(!project_busy(&load, 4000000u + 1000*i, PROJECT_LIMIT));
}

int main(void)
{
    check_project_load();
    (void)layer_projection_match;
    (void)layer_projection_set;
    for (unsigned i = 1; i <= CZ_ARRAY_SIZE(q.in); ++i) check(i);
    check_fallback();
    check_reuse();
    puts("GL worker projection, client snapshots and reverse completion passed");
    return 0;
}
