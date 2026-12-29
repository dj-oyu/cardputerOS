/* libcz: the V3D (permission CZ_PERM_GPU; services/elf/gpu.c does the work).
 * Classic hardware frames share vertices with V3D. Programmable GL also
 * checks the app permission on QEMU. Compute requests carry a fixed operation
 * and process-local addresses that the kernel validates before dispatch. */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/v3d.h>
#include <cz/v3d_linked.h>
#include <cz/v3d_tex.h>
#include <cz/vc_vadd.h>
#include <string.h>
#include "ucz.h"
#include "usys.h"

/* This probe works even when a software context has no V3D to open. */
int cz__gl_profile(void) { return (int)US(gpu_allowed); }

/* SSBO addresses stay in this process. A successful call has already
 * published the result to dst, even if the kernel used a QPU. */
int cz_vc_dispatch_ssbo(u8 **base, float *dst, const float *a, const float *b,
                        unsigned count, vc_vec_op op, float scale)
{
    if (!base) return -CZ_EINVAL;
    *base = NULL;
    u32 bits;
    memcpy(&bits, &scale, sizeof bits);
    return (int)US(gpu_ssbo, dst, a, b, count, op, bits);
}

static cz_v3d_info_t info;
static cz_v3d_stats_t last;
static bool have_last;

int cz_v3d_init(void) { return info.present ? 0 : (int)US(gpu_open, &info); }
bool cz_v3d_available(void) { return info.present; }
const cz_v3d_info_t *cz_v3d_get_info(void) { return &info; }

static int done(i64 r, const cz_v3d_stats_t *st, cz_v3d_stats_t *out)
{
    if (r < 0)
        return (int)r;
    last = *st;
    have_last = true;
    if (out)
        *out = last;
    return 0;
}

/* No user shader instructions or physical addresses cross this boundary. */
int cz__gl_elf_submit(u32 *handle, const char *sources, const cz_v3d_linked_draw_t *d, bool grid)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!*handle) {
            i64 id = US(gpu_link, sources, sources + strlen(sources) + 1, grid);
            if (id <= 0) return id ? (int)id : -CZ_ENOSYS;
            *handle = (u32)id;
        }
        us_gpu_linked_t u = {
            .handle = *handle, .vertices = (u64)d->vertices, .out = (u64)d->out,
            .vu = (u64)d->vertex_uniforms, .fu = (u64)d->fragment_uniforms,
            .stride = d->vertex_stride, .count = d->count, .w = d->width, .h = d->height,
            .clip_x = d->clip_x, .clip_y = d->clip_y, .clip_w = d->clip_w, .clip_h = d->clip_h,
            .clear = d->clear, .faces = d->faces, .retain = d->retain
        };
        i64 rc = US(gpu_linked, &u);
        if (rc != -CZ_ENOENT) return done(rc, &u.stats, NULL);
        *handle = 0; /* another context replaced the per-process link */
    }
    return -CZ_EBUSY;
}

bool cz_v3d_last_stats(cz_v3d_stats_t *out)
{
    if (have_last)
        *out = last;
    return have_last;
}

/* ------------------------------------------------------------------ memory -- */
/* Memory that the V3D sees stays the app's until it ends, so what is freed is
 * kept here for the next one of its size. */
typedef struct { void *p; size_t size; unsigned kind; bool used; } block_t;
static block_t blocks[32];

/* Kind determines cache policy and which direction the kernel accepts
 * for linked draws. Never recycle across input, output and NC pools. */
static void *gpu_block(unsigned kind, size_t size)
{
    if (!size || size > (1u << 30))
        return NULL;
    if (kind == GPU_MEM_PICTURE)
        size += 3 * CZ_LCD_WIDTH * 2; /* a picture ends with 4 rows */
    size = CZ_ALIGN_UP(size, (size_t)4096);
    block_t *e = NULL, *fit = NULL;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(blocks); i++) {
        block_t *b = &blocks[i];
        if (!b->p)
            e = e ? e : b;
        else if (!b->used && b->kind == kind && b->size >= size && (!fit || b->size < fit->size))
            fit = b;
    }
    if (!fit && e) {
        i64 r = US(gpu_mem, kind, size);
        if (r <= 0)
            return NULL;
        *e = (block_t){ .p = (void *)r, .size = size, .kind = kind };
        fit = e;
    }
    if (!fit)
        return NULL;
    fit->used = true;
    return fit->p;
}

void *cz_dma_alloc(size_t size, size_t align)
{
    return align <= 4096 ? gpu_block(GPU_MEM_PICTURE, size) : NULL;
}

void *cz__gl_elf_stream(size_t size)
{
    return gpu_block(GPU_MEM_STREAM, size);
}

void *cz__gl_elf_surface(size_t size)
{
    /* alloc_output includes the complete final 16x4 store block. */
    return gpu_block(GPU_MEM_SURFACE, size);
}

void cz_dma_free(void *p)
{
    for (unsigned i = 0; p && i < CZ_ARRAY_SIZE(blocks); i++)
        if (blocks[i].p == p) {
            blocks[i].used = false;
            return;
        }
}

cz_v3d_gl_vertex_t *cz_v3d_gl_vertex_buffer(u32 *max_count)
{
    static cz_v3d_gl_vertex_t *v;
    static u32 n;
    for (u32 want = 65535u; !v && want >= 4095u; want /= 4u) {      /* less when it is crowded */
        i64 r = US(gpu_mem, GPU_MEM_VERTS, (u64)want * sizeof(*v));
        if (r > 0) {
            v = (cz_v3d_gl_vertex_t *)r;
            n = want;
        } else if (r != -CZ_ENOMEM) {
            break;
        }
    }
    if (max_count)
        *max_count = n;
    return v;
}

/* ------------------------------------------------------------------ frames -- */
/* The raytracers take a rectangle over the whole picture in this buffer; the
 * V3D never sees it: the kernel makes one with the same varyings. */
cz_v3d_nv_vertex_t *cz_v3d_vertex_buffer(u32 *max_count)
{
    static cz_v3d_nv_vertex_t quad[6];
    if (max_count)
        *max_count = CZ_ARRAY_SIZE(quad);
    return quad;
}

int cz_v3d_rt_pass(u32 fs_id, u16 *out, int w, int h, u16 clear, const float edge[4], const u32 *uniforms,
                   u32 num_uniforms, cz_v3d_stats_t *stats)
{
    us_gpu_rt_t u = { .uniforms = (u64)uniforms, .out = (u64)out, .fs_id = fs_id, .num_uniforms = num_uniforms,
                      .w = w, .h = h, .clear = clear };
    memcpy(u.edge, edge, sizeof(u.edge));
    return done(US(gpu_rt, &u), &u.stats, stats);
}

int cz_v3d_submit_frame(cz_v3d_frame_t *f, cz_v3d_stats_t *stats)
{
    if (!f)
        return -CZ_EINVAL;
    if (f->draws) {
        us_gpu_draw_t u = { .draws = (u64)f->draws, .out = (u64)f->out_rgb565, .num_draws = f->num_draws, .w = f->w,
                            .h = f->h, .clear = (u16)f->clear_rgb565, .panel_order = f->panel_order, .no_dither = f->no_dither };
        return done(US(gpu_draw, &u), &u.stats, stats);
    }
    if (f->verts != cz_v3d_vertex_buffer(NULL) || f->count != 6)
        return -CZ_EINVAL;
    const cz_v3d_nv_vertex_t *tl = &f->verts[0], *br = &f->verts[2];
    const float edge[4] = { tl->r, tl->g, br->r, br->g };
    return cz_v3d_rt_pass(f->fs_id, f->out_rgb565, f->w, f->h, (u16)f->clear_rgb565, edge, f->uniforms, f->num_uniforms, stats);
}

int cz_v3d_user_shader(const u64 *code, u32 words, u32 uniforms) { return cz_v3d_user_shader_tex(code, words, uniforms, NULL, 0); }
int cz_v3d_user_shader_tex(const u64 *code, u32 words, u32 uniforms, const u8 *units, u32 lookups)
{
    return (int)US(gpu_shader, code, words, uniforms, units, lookups);
}

int cz_v3d_user_pass(const cz_v3d_pass_t *p, cz_v3d_stats_t *stats)
{
    us_gpu_pass_t u = { .uniforms = (u64)p->uniforms, .out = (u64)p->out_rgb565, .num_uniforms = p->num_uniforms,
                        .target = p->target, .w = p->w, .h = p->h };
    for (unsigned i = 0; i < CZ_V3D_USER_UNITS; i++) {
        u.tex[i] = p->tex[i];
        u.linear[i] = p->linear[i];
    }
    return done(US(gpu_pass, &u), &u.stats, stats);
}

u32 cz_v3d_count_pixels(const u16 *fb, int w, int h, u16 bg)
{
    u32 n = 0;
    for (int i = 0; i < w * h; i++)
        n += fb[i] != bg;
    return n;
}

/* ---------------------------------------------------------------- textures -- */
static struct { u16 w, h; } sizes[CZ_V3D_TEX_MAX];
static int made(i64 id, u32 w, u32 h)
{
    if (id > 0) {
        sizes[id - 1].w = (u16)w;
        sizes[id - 1].h = (u16)h;
    }
    return (int)id;
}
int  cz_v3d_tex_create(u32 w, u32 h) { return made(US(gpu_tex, GPU_TEX_NEW, w, h), w, h); }
int  cz_v3d_target_create(u32 w, u32 h) { return made(US(gpu_tex, GPU_TEX_TARGET, w, h), w, h); }
void cz_v3d_tex_free(int tex) { if (US(gpu_tex, GPU_TEX_FREE, tex) == 0) sizes[tex - 1].w = 0; }
u32  cz_v3d_tex_levels(int tex) { return (u32)CZ_MAX(US(gpu_tex, GPU_TEX_LEVELS, tex), 0); }
void cz_v3d_tex_build_levels(int tex) { US(gpu_tex, GPU_TEX_BUILD, tex); }
u32  cz_v3d_tex_pixel(int tex, u32 level, u32 x, u32 y) { return (u32)CZ_MAX(US(gpu_tex, GPU_TEX_PIXEL, tex, level, x, y), 0); }
static u32 pot(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }
void cz_v3d_tex_size(int tex, u32 level, u32 *w, u32 *h)
{
    *w = *h = 0;
    if (tex < 1 || tex > (int)CZ_V3D_TEX_MAX || !sizes[tex - 1].w || level > 31)
        return;
    *w = level ? CZ_MAX(pot(sizes[tex - 1].w) >> level, 1u) : sizes[tex - 1].w;
    *h = level ? CZ_MAX(pot(sizes[tex - 1].h) >> level, 1u) : sizes[tex - 1].h;
}
int cz_v3d_tex_write(int tex, u32 level, u32 x, u32 y, u32 w, u32 h, const u32 *px, u32 stride)
{
    us_gpu_tex_t u = { .px = (u64)px, .tex = tex, .level = level, .x = x, .y = y, .w = w, .h = h, .stride = stride };
    return (int)US(gpu_tex_write, &u);
}

/* ----------------------------------------------------------------- display -- */
static const u16 *direct;
int cz_gfx_direct(const u16 *px)
{
    int r = (int)US(gpu_show, px);
    if (r == 0)
        direct = px;
    return r;
}
bool cz_gfx_direct_active(void) { return direct != NULL; }
void cz_gfx_direct_end(void)
{
    const u16 *px = direct;
    direct = NULL;
    if (px)                            /* the app goes on drawing over it */
        cz_gfx_blit(0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT, px);
}
