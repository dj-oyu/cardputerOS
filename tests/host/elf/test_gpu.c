/* Host test of what an ELF app can make the V3D do (services/elf/gpu.c): the real
 * checks over a pretended address space and a driver that only takes notes. */
#include "../../../services/elf/gpu.c"
#include <stdio.h>
#include <stdlib.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* ---- the kernel's side ---- */
#define APP 0x100400000ull             /* the app's ordinary memory */
static u8 ram[1 << 20];
static uproc_t P;
static u64 readonly_page;
static size_t dma_free_bytes = 16u << 20;
static int locked, submits, passes, shaders, frees, shown, ended, waited, tex_ids;
static cz_v3d_frame_t last;
static const u64 *last_code;

u8 *uptr(uproc_t *p, u64 va, size_t n, bool w, size_t *avail)
{
    if (w && readonly_page && (va & ~4095ull) == readonly_page) return NULL;
    if (va >= APP && va - APP < sizeof ram) {
        *avail = CZ_MIN(n, 4096 - (size_t)(va & 4095));        /* never more than a page: pieces */
        return ram + (va - APP);
    }
    for (int i = 0; i < p->nr; i++)
        if (va >= p->r[i].va && va - p->r[i].va < p->r[i].size) {
            *avail = CZ_MIN(n, p->r[i].size - (size_t)(va - p->r[i].va));
            return p->r[i].mem + (va - p->r[i].va);
        }
    return NULL;
}
static int copy(uproc_t *p, u8 *k, u64 va, size_t n, bool out)
{
    for (size_t m; n; n -= m, va += m, k += m) {
        u8 *u = uptr(p, va, n, out, &m);
        if (!u) return -CZ_EINVAL;
        memcpy(out ? u : k, out ? k : u, m);
    }
    return 0;
}
int copy_in(uproc_t *p, void *d, u64 va, size_t n) { return copy(p, d, va, n, false); }
int copy_out(uproc_t *p, u64 va, const void *s, size_t n) { return copy(p, (u8 *)(uintptr_t)s, va, n, true); }
int copy_str(uproc_t *p, char *dst, u64 va, size_t max)
{
    for (size_t i = 0; i < max; i++) {
        if (copy_in(p, dst + i, va + i, 1)) return -CZ_EINVAL;
        if (!dst[i]) return (int)i;
    }
    return -CZ_EINVAL;
}
uintptr_t proc_map(uproc_t *p, uintptr_t va, size_t size, int prot, u8 **mem)
{
    if (p->nr == PROC_REGIONS) return 0;
    if (!*mem) {
        CHECK(prot == (CZ_PROT_R | CZ_PROT_W));
        *mem = cz_memalign(CZ_PAGE, size);
        if (!*mem) return 0;
        memset(*mem, 0, size);
    } else CHECK(prot == (CZ_PROT_R | CZ_PROT_W | CZ_PROT_NC));
    va = 0x110000000ull + (u64)p->nr * 0x1000000;
    p->r[p->nr++] = (region_t){ va, size, *mem, prot };
    return va;
}
static int dispatches;
static cz_platform_t platform = CZ_PLATFORM_HW;
cz_platform_t cz_platform(void) { return platform; }
void cz_heap_stats(cz_heap_stats_t *s) { *s = (cz_heap_stats_t){ .free = 64u << 20 }; }
void *cz_memalign(size_t a, size_t n)
{
    void *p;
    return posix_memalign(&p, a, n) ? NULL : p;
}
int cz_vc_dispatch_ssbo(u8 **base, float *dst, const float *a, const float *b,
                        unsigned count, vc_vec_op op, float scale)
{
    CHECK(locked == 1 && op == VC_VEC_ADD && scale == 2.0f);
    CHECK(!(((uintptr_t)a | (uintptr_t)b) & 63u) && dst == a);
    CHECK((uintptr_t)a - (uintptr_t)ram >= sizeof ram && (uintptr_t)b - (uintptr_t)ram >= sizeof ram);
    dispatches++;
    if (platform == CZ_PLATFORM_HW) {
        *base = malloc(128 + count * sizeof(float));
        dst = (void *)(*base + 64);
    }
    for (unsigned i = 0; i < count; ++i) dst[i] = a[i] * scale + b[i];
    return 0;
}
void *cz_malloc(size_t n) { return malloc(n); }
void cz_free(void *p) { free(p); }
void *cz_dma_alloc(size_t n, size_t a) { void *p = NULL; if (n > dma_free_bytes || posix_memalign(&p, a, n)) return NULL; memset(p, 0xaa, n); dma_free_bytes -= n; return p; }
void cz_dma_free(void *p) { free(p); }
void cz_dma_stats(cz_heap_stats_t *s) { memset(s, 0, sizeof *s); s->free = dma_free_bytes; }
void cz_yield(void) {}
void cz_v3d_lock(void) { locked++; }
void cz_v3d_unlock(void) { locked--; }
int cz_v3d_init(void) { return 0; }
cz_v3d_gl_vertex_t *cz_v3d_gl_vertex_buffer(u32 *n) { static cz_v3d_gl_vertex_t v; return &v; }
const cz_v3d_info_t *cz_v3d_get_info(void) { static cz_v3d_info_t i = { .present = true }; return &i; }
int cz_v3d_submit_frame(cz_v3d_frame_t *f, cz_v3d_stats_t *s) { CHECK(locked == 1); last = *f; submits++; return 0; }
int cz_v3d_rt_pass(u32 id, u16 *out, int w, int h, u16 c, const float e[4], const u32 *u, u32 n, cz_v3d_stats_t *s) { submits++; return 0; }
int cz_v3d_user_shader_tex(const u64 *c, u32 n, u32 u, const u8 *t, u32 l) { shaders++; last_code = c; return c[0] == 666 ? -CZ_EINVAL : 0; }
int cz_v3d_user_pass(const cz_v3d_pass_t *q, cz_v3d_stats_t *s) { passes++; return 0; }
int cz_v3d_tex_create(u32 w, u32 h) { return tex_ids < (int)CZ_V3D_TEX_MAX ? ++tex_ids : -CZ_ENOMEM; }
int cz_v3d_target_create(u32 w, u32 h) { return cz_v3d_tex_create(w, h); }
void cz_v3d_tex_free(int t) { frees++; }
void cz_v3d_tex_clear(int t) {}
void cz_v3d_tex_size(int t, u32 l, u32 *w, u32 *h) { *w = *h = 64 >> l; }
u32 cz_v3d_tex_levels(int t) { return 7; }
u32 cz_v3d_tex_pixel(int t, u32 l, u32 x, u32 y) { return 0x12345678; }
void cz_v3d_tex_build_levels(int t) {}
static u32 rows, sum;
int cz_v3d_tex_write(int t, u32 l, u32 x, u32 y, u32 w, u32 h, const u32 *px, u32 stride) { rows++; for (u32 i = 0; i < w; i++) sum += px[i]; return 0; }
int cz_gfx_direct(const u16 *px) { shown++; return 0; }
void cz_gfx_direct_end(void) { ended++; }
void cz_display_wait_idle(void) { waited++; }

static int linked_submits, linked_error;
static const void *expected_vbo, *expected_image;
int cz_webgl_elf_link(const char *vs, const char *fs, sl_native_t *n, bool grid)
{
    (void)grid;
    if (strcmp(vs, "vertex") || strcmp(fs, "fragment")) return -CZ_ENOSYS;
    n->attribute_words = 5;
    n->vs.count = n->fs.count = 1;
    n->vs.input[0] = GPU_LINK_VALUES - 1;
    n->fs.input[0] = 0;
    return 0;
}
int cz_v3d_submit_linked(const cz_v3d_linked_draw_t *d)
{
    CHECK(d->program && d->program->attribute_words == 5);
    CHECK(d->count == 3 && d->vertex_stride == 20 && d->width == 64 && d->height == 62);
    CHECK(d->vertices == expected_vbo && d->out == expected_image);
    CHECK(!d->texture && !d->texture_count && !d->depth && !d->depth_out && !d->rgba);
    CHECK(d->vertex_uniforms[GPU_LINK_VALUES - 1] == 11 && d->fragment_uniforms[0] == 42);
    CHECK(locked == 1);
    if (linked_submits == 1)
        CHECK(d->clip_x == 7 && d->clip_y == 3 && d->clip_w == 57 && d->clip_h == 59);
    linked_submits++;
    return linked_error;
}
bool cz_v3d_last_stats(cz_v3d_stats_t *s) { *s = (cz_v3d_stats_t){ .tile_count = 4 }; return true; }

/* ---- the app's side ---- */
#define CALL(name, ...) sys_gpu(&P, USYS_##name, (const u64[6]){ __VA_ARGS__ })
#define AT(off) ((void *)(ram + (off)))
#define VA(off) (APP + (off))
static i64 draw1(cz_v3d_gl_draw_t d, u64 out, int w, int h)
{
    memcpy(AT(4096 - 24), &d, sizeof d);                        /* lies across two pieces */
    us_gpu_draw_t u = { .draws = VA(4096 - 24), .out = out, .num_draws = 1, .w = w, .h = h };
    memcpy(AT(0), &u, sizeof u);
    return CALL(gpu_draw, VA(0));
}

/* Direct mapped VBO and RGB565 storage. The driver must receive the exact
 * kernel aliases, even when the application draws a suffix of the VBO. */
static i64 submit_linked_request(us_gpu_linked_t u)
{
    memcpy(AT(4080), &u, sizeof u);
    return CALL(gpu_linked, VA(4080));
}

static void test_linked(void)
{
    const i64 data = CALL(gpu_mem, GPU_MEM_PICTURE, 4096);
    const i64 image = CALL(gpu_mem, GPU_MEM_PICTURE, 8192);
    CHECK(data > 0 && image > 0);
    if (data <= 0 || image <= 0) return;
    expected_vbo = P.r[P.nr-2].mem + 4096 - 60;
    expected_image = P.r[P.nr-1].mem;
    /* Vertex source crosses the simulated page boundary. */
    memcpy(AT(8190), "vertex", 7);
    memcpy(AT(8300), "fragment", 9);
    CHECK(CALL(gpu_link, VA(8190), 0) < 0);
    memset(AT(9000), 'a', GPU_LINK_SOURCE);
    CHECK(CALL(gpu_link, VA(9000), VA(8300)) < 0);
    i64 id = CALL(gpu_link, VA(8190), VA(8300));
    CHECK(id > 0 && P.gpu.linked);
    CHECK(P.gpu.vwords == GPU_LINK_VALUES && P.gpu.fwords == 1);
    if (id <= 0 || !P.gpu.linked) return;
    u32 values[GPU_LINK_VALUES] = {0};
    values[GPU_LINK_VALUES - 1] = 11;
    memcpy(AT(16380), values, sizeof values);
    values[0] = 42;
    memcpy(AT(17408), values, sizeof values);
    us_gpu_linked_t ok = { .handle = id, .vertices = data + 4096 - 60, .stride = 20, .count = 3,
        .out = image, .w = 64, .h = 62, .vu = VA(16380), .fu = VA(17408) };
    CHECK(submit_linked_request(ok) == 0 && linked_submits == 1);
    us_gpu_linked_t reply;
    memcpy(&reply, AT(4080), sizeof reply);
    CHECK(reply.stats.tile_count == 4 && reply.stats.vertex_count == 3);
    /* The same request in a second process must never resolve P's maps,
     * even if both own program number one. */
    static uproc_t other;
    u64 req[] = {VA(4080)};
    CHECK(sys_gpu(&other, USYS_gpu_linked, req) < 0);
    u64 sources[6] = {VA(8190), VA(8300)};
    CHECK(sys_gpu(&other, USYS_gpu_link, sources) == id);
    CHECK(other.gpu.linked && other.gpu.linked != P.gpu.linked);
    CHECK(sys_gpu(&other, USYS_gpu_linked, req) < 0);
    gpu_close(&other);
    CHECK(!other.gpu.linked && linked_submits == 1);
    platform = CZ_PLATFORM_EMU;
    CHECK(submit_linked_request(ok) == -CZ_ENOSYS && linked_submits == 1);
    platform = CZ_PLATFORM_HW;
    readonly_page = VA(4096);
    CHECK(submit_linked_request(ok) < 0);
    readonly_page = 0;
    /* Ownership, alignment, padded output height, complete input spans. */
#define REJECT(field, value) do { us_gpu_linked_t u = ok; u.field = (value); CHECK(submit_linked_request(u) < 0); } while (0)
    REJECT(handle, 0);
    REJECT(vertices, VA(4096));
    REJECT(vertices, P.gpu.verts_va);
    REJECT(vertices, data + 1);
    REJECT(vertices, ok.vertices + 4);
    REJECT(vertices, image);
    REJECT(out, VA(4096));
    REJECT(out, image + 16);
    REJECT(out, P.gpu.verts_va);
    REJECT(count, 4);
    REJECT(count, ~0u);
    REJECT(stride, 16);
    REJECT(stride, 21);
    REJECT(stride, 256);
    REJECT(w, 63);
    REJECT(h, 0);
    REJECT(w, ~0u);
    REJECT(vu, VA(sizeof ram - sizeof values + 4));
    REJECT(fu, 0);
    REJECT(clear, 65536);
    REJECT(faces, 4);
    REJECT(retain, 2);
    REJECT(clip_x, 1);
    REJECT(clip_h, 1);
    REJECT(clip_w, 1);
    us_gpu_linked_t over = ok;
    over.clip_w = over.clip_h = 1;
    over.clip_x = 64;
    CHECK(submit_linked_request(over) == -CZ_EINVAL);
    over.clip_x = 0;
    over.clip_y = 62;
    CHECK(submit_linked_request(over) == -CZ_EINVAL);
#undef REJECT
    us_gpu_linked_t alias = ok;
    alias.w = alias.h = 16;
    alias.out = data;
    CHECK(submit_linked_request(alias) < 0);
    CHECK(CALL(gpu_link, VA(8300), VA(8190)) < 0);
    us_gpu_linked_t clipped = ok;
    clipped.clip_x = 7;
    clipped.clip_y = 3;
    clipped.clip_w = 57;
    clipped.clip_h = 59;
    CHECK(submit_linked_request(clipped) == 0 && linked_submits == 2);
    i64 replacement = CALL(gpu_link, VA(8190), VA(8300));
    CHECK(replacement > 0 && replacement != id);
    CHECK(submit_linked_request(ok) < 0);
    ok.handle = replacement;
    CHECK(submit_linked_request(ok) == 0 && linked_submits == 3 && !locked);
    /* Cached streams and surfaces share the GPU quota but never the
     * DMA pool. Old clients can migrate their two buffers independently. */
    size_t charge = P.gpu.mem, pool = dma_free_bytes;
    i64 stream = CALL(gpu_mem, GPU_MEM_STREAM, 4095);
    i64 surface = CALL(gpu_mem, GPU_MEM_SURFACE, 8192);
    CHECK(stream > 0 && surface > 0 && P.gpu.mem == charge + 12288 && pool == dma_free_bytes);
    if (stream <= 0 || surface <= 0) return;
    CHECK(!picture(&P, stream, 16, 16) && !picture(&P, surface, 16, 16));
    us_gpu_linked_t bad = ok;
    bad.vertices = surface;
    CHECK(submit_linked_request(bad) < 0);
    bad = ok;
    bad.w = bad.h = 16;
    bad.out = stream;
    CHECK(submit_linked_request(bad) < 0);
    bad = ok;
    bad.vertices = stream + 4096 - 56;
    CHECK(submit_linked_request(bad) < 0);
    bad = ok;
    bad.out = surface + 16;
    CHECK(submit_linked_request(bad) < 0);
    const void *old_vbo = expected_vbo;
    ok.vertices = stream + 4096 - 60;
    expected_vbo = P.r[P.nr-2].mem + 4096 - 60;
    CHECK(submit_linked_request(ok) == 0);
    bad = ok;
    ok.out = surface;
    expected_image = P.r[P.nr-1].mem;
    CHECK(submit_linked_request(ok) == 0);
    bad.out = surface;
    bad.vertices = data + 4096 - 60;
    expected_vbo = old_vbo;
    CHECK(submit_linked_request(bad) == 0 && linked_submits == 6);
    expected_vbo = P.r[P.nr-2].mem + 4096 - 60;
    /* Simulate a driver timeout in the separate address space. Borrow
     * the mock regions for the duration of the simulated DMA only. */
    CHECK(sys_gpu(&other, USYS_gpu_link, sources) > 0);
    other.nr = 2;
    other.r[0] = P.r[P.nr-2];
    other.r[1] = P.r[P.nr-1];
    other.gpu.kind[0] = GPU_MEM_STREAM + 1;
    other.gpu.kind[1] = GPU_MEM_SURFACE + 1;
    ok.handle = other.gpu.link_id;
    memcpy(AT(4080), &ok, sizeof ok);
    linked_error = -CZ_ETIMEDOUT;
    sl_native_t *quarantined = other.gpu.linked;
    CHECK(sys_gpu(&other, USYS_gpu_linked, req) == -CZ_ETIMEDOUT);
    CHECK(other.gpu.link_fault && other.gpu.link_input == &other.r[0] && other.gpu.link_output == &other.r[1]);
    CHECK(sys_gpu(&other, USYS_gpu_link, sources) == -CZ_EIO);
    CHECK(sys_gpu(&other, USYS_gpu_linked, req) == -CZ_EIO && linked_submits == 7);
    gpu_close(&other);
    CHECK(quarantined && quarantined->attribute_words == 5 && !other.gpu.linked);
    cz_free(quarantined);   /* the mock driver is now known to be idle */
    linked_error = 0;
    ok.handle = replacement;
    CHECK(submit_linked_request(ok) == 0 && linked_submits == 8 && !locked);
}

static void test_ssbo(void)
{
    /* Both dispatch paths must handle an alias crossing a heap boundary. */
    const u64 x = VA(4092), y = VA(8192), scale = 0x40000000;
    float data[257], out[257];
    for (int i = 0; i < 257; i++) data[i] = (float)i;
    for (int round = 0; round < 2; ++round) {
        platform = round ? CZ_PLATFORM_HW : CZ_PLATFORM_EMU;
        memcpy(AT(4092), data, sizeof data);
        memcpy(AT(8192), data, sizeof data);
        CHECK(CALL(gpu_ssbo, x, x, y, 257, VC_VEC_ADD, scale) == 0);
        memcpy(out, AT(4092), sizeof out);
        for (int i = 0; i < 257; i++) CHECK(out[i] == 3 * data[i]);
    }
    CHECK(CALL(gpu_ssbo, x, x, y, 0, VC_VEC_ADD, scale) == -CZ_EINVAL);
    CHECK(CALL(gpu_ssbo, x, x, y, 65537, VC_VEC_ADD, scale) == -CZ_EINVAL);
    CHECK(CALL(gpu_ssbo, x, x, y, 257, VC_VEC_COUNT, scale) == -CZ_EINVAL);
    CHECK(CALL(gpu_ssbo, x, x, y, 257, VC_VEC_MUL, scale) == -CZ_EINVAL);
    CHECK(CALL(gpu_ssbo, x, 0, y, 257, VC_VEC_ADD, scale) == -CZ_EINVAL);
    CHECK(CALL(gpu_ssbo, VA(sizeof ram - 4), x, y, 257, VC_VEC_ADD, scale) == -CZ_EINVAL);
    P.gpu.mem = PROC_GPU_MAX;
    CHECK(CALL(gpu_ssbo, x, x, y, 257, VC_VEC_ADD, scale) == -CZ_ENOMEM);
    P.gpu.mem = 0;
    CHECK(dispatches == 2 && !locked);
}

int main(void)
{
    const cz_v3d_gl_draw_t ok = { .count = 3 };
    P.next_va = 1;
    test_ssbo();
    CHECK(CALL(gpu_open, VA(0)) == 0 && CALL(gpu_open, 0x80000) < 0);
    CHECK(draw1(ok, VA(0), 320, 170) == -CZ_EINVAL);            /* no vertices, no picture */
    const u64 pic = (u64)CALL(gpu_mem, GPU_MEM_PICTURE, 320 * 172 * 2), vb = (u64)CALL(gpu_mem, GPU_MEM_VERTS, 9000 * sizeof(cz_v3d_gl_vertex_t));
    CHECK((i64)pic > 0 && (i64)vb > 0 && P.r[0].mem[5] == 0);
    CHECK((u64)CALL(gpu_mem, GPU_MEM_VERTS, 1 << 20) == vb);    /* one buffer */
    const size_t size = P.r[0].size;
    CHECK(draw1(ok, pic, 320, 170) == 0 && submits == 1);
    CHECK((u8 *)last.out_rgb565 == P.r[0].mem && last.gl_verts == P.gpu.verts && last.gl_verts_cap == 9000);
    submits = 0;
    /* pictures: only all of one, in its own GPU memory */
    const u64 to[] = { 0, 8, 0x80000, 0x3f200000, VA(0), ~0ull & ~15ull, pic - 16, pic + 8, pic + 4096, pic + size, vb };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(to); i++) {
        CHECK(draw1(ok, to[i], 320, 170) == -CZ_EINVAL);
        us_gpu_rt_t t = { .uniforms = VA(8192), .out = to[i], .num_uniforms = 4, .w = 320, .h = 170 };
        memcpy(AT(0), &t, sizeof t);
        CHECK(CALL(gpu_rt, VA(0)) == -CZ_EINVAL);
        CHECK(CALL(gpu_show, to[i]) == -CZ_EINVAL);
    }
    static const int dim[][2] = { { 0, 170 }, { 320, 0 }, { -16, 170 }, { 320, -1 }, { 336, 170 }, { 320, 171 }, { 0x7fffffff, 0x7fffffff } };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(dim); i++) CHECK(draw1(ok, pic, dim[i][0], dim[i][1]) == -CZ_EINVAL);
    /* draws: numbers of textures that are not its own, bools that are none */
    cz_v3d_gl_draw_t d = ok;
    d.how = CZ_V3D_HOW_FX; d.fx.shader = CZ_V3D_FX_TEX;
    for (int i = -1; i < 200; i++) { memcpy(&d.fx.tex, &i, 4); CHECK(draw1(d, pic, 320, 170) == -CZ_EINVAL); }
    for (int i = 0; i < 3; i++) {
        d = ok;
        u8 *b = i == 0 ? (u8 *)&d.lit : i == 1 ? (u8 *)&d.depth_test : (u8 *)&d.cull_back;
        *b = 2;
        CHECK(draw1(d, pic, 320, 170) == -CZ_EINVAL);
    }
    us_gpu_draw_t many = { .draws = VA(8192), .out = pic, .num_draws = CZ_V3D_GL_MAX_DRAWS + 1, .w = 320, .h = 170 };
    memcpy(AT(0), &many, sizeof many); CHECK(CALL(gpu_draw, VA(0)) == -CZ_EINVAL);
    many.num_draws = 1; many.draws = APP + sizeof ram - 4; memcpy(AT(0), &many, sizeof many); CHECK(CALL(gpu_draw, VA(0)) == -CZ_EINVAL);
    many.draws = 0x200000; memcpy(AT(0), &many, sizeof many); CHECK(CALL(gpu_draw, VA(0)) == -CZ_EINVAL);
    CHECK(submits == 0);
    /* Readable request with a read-only tail must not submit before failing. */
    us_gpu_draw_t split = { .draws = VA(8192), .out = pic, .num_draws = 1, .w = 320, .h = 170 };
    memcpy(AT(8192), &ok, sizeof ok);
    memcpy(AT(4096 - 16), &split, sizeof split);
    readonly_page = VA(4096);
    CHECK(CALL(gpu_draw, VA(4096 - 16)) == -CZ_EINVAL && submits == 0);
    readonly_page = 0;
    /* programs: the kernel's copy runs, the last good one stays */
    us_gpu_pass_t q = { .uniforms = VA(8192), .out = pic, .w = 320, .h = 170 };
    memcpy(AT(0), &q, sizeof q);
    CHECK(CALL(gpu_pass, VA(0)) == -CZ_EINVAL);                 /* none yet */
    u64 code[4] = { 1, 2, 3, 4 };
    memcpy(AT(12000), code, sizeof code);
    CHECK(CALL(gpu_shader, VA(12000), 4, 0, 0, 0) == 0);
    code[0] = 666; memcpy(AT(12000), code, sizeof code);        /* changed afterwards: no matter */
    CHECK(CALL(gpu_shader, VA(12000), 4, 0, 0, 0) == -CZ_EINVAL);
    CHECK(CALL(gpu_pass, VA(0)) == 0 && passes == 1 && last_code[0] == 1);
    CHECK(CALL(gpu_shader, VA(12000), CZ_V3D_USER_MAX_WORDS + 1, 0, 0, 0) == -CZ_EINVAL && CALL(gpu_shader, 0x80000, 4, 0, 0, 0) == -CZ_EINVAL);
    CHECK(CALL(gpu_shader, VA(12000), 4, 0, 0x80000, 1) == -CZ_EINVAL && CALL(gpu_shader, VA(12000), 4, 0, VA(0), ~0ull) == -CZ_EINVAL);
    /* textures */
    tex_ids = 40;                                               /* 1..40 belong to others */
    const i64 id = CALL(gpu_tex, GPU_TEX_NEW, 64, 64);
    CHECK(id == 41);
    for (u64 i = 0; i < 200; i++) {
        CHECK((CALL(gpu_tex, GPU_TEX_LEVELS, i) >= 0) == (i == 41));
        if (i != 41) CHECK(CALL(gpu_tex, GPU_TEX_FREE, i) == -CZ_EINVAL);
        q.target = (int)i; q.tex[0] = 0; memcpy(AT(0), &q, sizeof q);
        if (i) CHECK((CALL(gpu_pass, VA(0)) == 0) == (i == 41));
        q.target = 0; q.tex[1] = (int)i; memcpy(AT(0), &q, sizeof q);
        if (i) CHECK((CALL(gpu_pass, VA(0)) == 0) == (i == 41));
        q.tex[1] = 0;
    }
    CHECK(CALL(gpu_tex, GPU_TEX_LEVELS, (1ull << 32) + 41) < 0);
    CHECK(CALL(gpu_tex, GPU_TEX_PIXEL, 41, 0, 63, 63) == 0x12345678 && CALL(gpu_tex, GPU_TEX_PIXEL, 41, 0, 64, 0) < 0 && CALL(gpu_tex, GPU_TEX_PIXEL, 41, 7, 0, 0) < 0);
    for (int i = 0; i < 64 * 64; i++) ((u32 *)AT(16384 - 40))[i] = 1;
    us_gpu_tex_t x = { .px = VA(16384 - 40), .tex = 41, .w = 64, .h = 64, .stride = 64 };
    memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == 0 && rows == 64 && sum == 4096);
    x.px = APP + sizeof ram - 400; memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == -CZ_EINVAL);
    x.px = 0x80000; memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == -CZ_EINVAL);
    x.px = VA(0); x.stride = ~0u; memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == -CZ_EINVAL);
    /* Invalid final row, pitch or mip must leave the entire image intact. */
    x.px = VA(16384); x.stride = 64; x.y = 1;
    memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == -CZ_EINVAL);
    x.y = 0; x.level = 1;
    memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == -CZ_EINVAL);
    x.level = 7;
    memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == -CZ_EINVAL);
    CHECK(rows == 64 && sum == 4096);
    x.level = 1; x.w = x.h = 2; x.x = x.y = 30;
    memcpy(AT(0), &x, sizeof x); CHECK(CALL(gpu_tex_write, VA(0)) == 0 && rows == 66 && sum == 4100);
    CHECK(CALL(gpu_tex, GPU_TEX_NEW, ~0ull, 1) < 0 && CALL(gpu_tex, GPU_TEX_NEW, 0, 0) < 0 && CALL(gpu_tex, 99, 41) < 0);
    /* freed once, and counted back */
    const size_t before = P.gpu.mem;
    CHECK(CALL(gpu_tex, GPU_TEX_FREE, 41) == 0 && CALL(gpu_tex, GPU_TEX_FREE, 41) < 0 && frees == 1 && P.gpu.mem < before);
    CHECK(CALL(gpu_tex, GPU_TEX_NEW, 64, 64) == 42);
    test_linked();
    /* not all of the pool */
    CHECK(CALL(gpu_mem, 7, 4096) < 0 && CALL(gpu_mem, 0, 0) < 0 && CALL(gpu_mem, 0, ~0ull) < 0 && CALL(gpu_mem, 0, 9 << 20) < 0);
    int n = 0;
    while (CALL(gpu_mem, 0, 1 << 20) > 0 && n < 100) n++;
    CHECK(n < 9 && P.gpu.mem <= PROC_GPU_MAX);
    P.gpu.mem = 0; dma_free_bytes = PROC_GPU_KEEP;
    CHECK(CALL(gpu_mem, 0, 4096) == -CZ_ENOMEM);
    /* the end: the display first, then its textures; its memory is proc_free()'s */
    P.gpu.mem = 8u << 20;
    CHECK(CALL(gpu_mem, GPU_MEM_STREAM, 1) == -CZ_ENOMEM);
    CHECK(CALL(gpu_mem, GPU_MEM_SURFACE, 1) == -CZ_ENOMEM);
    CHECK(CALL(gpu_show, pic) == 0 && shown == 1 && P.gpu.shown);
    gpu_picture_end(&P); gpu_picture_end(&P);
    CHECK(ended == 1 && !P.gpu.shown);
    CHECK(CALL(gpu_show, pic) == 0);
    gpu_close(&P);
    CHECK(ended == 2 && waited == 1 && frees == 2 && !P.gpu.code && !P.gpu.linked && locked == 0);
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
