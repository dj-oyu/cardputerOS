/* The V3D for ELF apps (CZ_PERM_GPU).
 *
 * The chip has no MMU: whatever address it is given, it reads or writes
 * there, past the page tables that keep an app in.  So an app never gives it one.
 * It names a picture by its own address, a texture by its number and vertices
 * by their place in its buffer; the driver writes the addresses, control lists
 * and shader records itself.
 *
 * Nothing is looked at that cannot turn into an address.  Vertices and pictures
 * are pages that the app and the V3D both see: no copy, and odd coordinates
 * make an odd picture.  A shader program can hold addresses, so the driver goes
 * through it once, when it is new (v3d_user_shader.h).
 *
 * The threads of an app do not run while the kernel looks at a list and
 * hands it over: nothing below waits between the two, apart from the lock and
 * the driver's first start and memory, which come first.  Worker cores (cz/smp.h) have the
 * kernel's address space and never see an app's. */
#include "proc.h"
#include <cz/gfx.h>
#include <cz/board.h>
#include <cz/hal.h>
#include <cz/mem.h>
#include <cz/vc_vadd.h>
#include <string.h>

#define VERT ((u32)sizeof(cz_v3d_gl_vertex_t))

/* ------------------------------------------------------------------ memory -- */
static bool room(const uproc_t *p, size_t size)
{
    cz_heap_stats_t s;
    cz_dma_stats(&s);
    return size <= PROC_GPU_MAX - p->gpu.mem && s.free >= size + PROC_GPU_KEEP;
}

/* kind, bytes: the address.  Pictures: any number, for the life of the app (libcz uses them
 * again); vertices: one buffer, and later calls get that. */
static i64 mem(uproc_t *p, u64 kind, u64 bytes)
{
    if (kind > GPU_MEM_SURFACE || !bytes || bytes > PROC_GPU_MAX)
        return -CZ_EINVAL;
    if (kind == GPU_MEM_VERTS && p->gpu.verts)
        return (i64)p->gpu.verts_va;
    size_t size = CZ_ALIGN_UP((size_t)bytes, (size_t)CZ_PAGE);
    bool cached = kind == GPU_MEM_STREAM || kind == GPU_MEM_SURFACE;
    int prot = CZ_PROT_R | CZ_PROT_W;
    u8 *m = NULL;
    if (cached) {
        /* proc_map allocates zeroed contiguous heap pages with identical
         * cache attributes in both address spaces. No DMA-pool alias. */
        if (size > PROC_GPU_MAX - p->gpu.mem) return -CZ_ENOMEM;
    } else {
        m = room(p, size) ? cz_dma_alloc(size, CZ_PAGE) : NULL;
        if (!m) return -CZ_ENOMEM;
        memset(m, 0, size);
        prot |= CZ_PROT_NC;
    }
    uintptr_t va = proc_map(p, 0, size, prot, &m);
    if (!va) {
        if (!cached) cz_dma_free(m);
        return -CZ_ENOMEM;
    }
    p->gpu.mem += size;
    /* proc_map appends a stable region for the lifetime of the process. */
    p->gpu.kind[p->nr - 1] = (u8)(kind + 1);
    if (kind == GPU_MEM_VERTS) {
        p->gpu.verts = (cz_v3d_gl_vertex_t *)(void *)m;
        p->gpu.verts_va = va;
        p->gpu.nverts = CZ_MIN((u32)(bytes / VERT), 65535u);
    }
    return (i64)va;
}

/* Return the region containing the complete DMA span. Never round a
 * user pointer, cross an allocation, or treat executable pages as data. */
static const region_t *shared_region(const uproc_t *p, u64 va, size_t bytes, unsigned role)
{
    for (int i = p->nr - 1; i >= 0; i--) {
        const region_t *r = &p->r[i];
        if (va < r->va || va - r->va >= r->size)
            continue;
        /* Existing NC pictures can still serve either role. Cached
         * mappings are direction-specific and never raw display buffers. */
        bool picture = p->gpu.kind[i] == GPU_MEM_PICTURE + 1;
        int prot = CZ_PROT_R | CZ_PROT_W | (picture ? CZ_PROT_NC : 0);
        if ((!picture && p->gpu.kind[i] != role + 1) || r->prot != prot ||
            !bytes || bytes > r->size - (size_t)(va - r->va))
            return NULL;
        return r;
    }
    return NULL;
}

/* The V3D writes blocks of 16 pixels and 4 rows. */
static const region_t *picture_region(const uproc_t *p, u64 va, int w, int h, unsigned role)
{
    if (w <= 0 || h <= 0 || w > CZ_LCD_WIDTH || h > CZ_LCD_HEIGHT || (va & 15))
        return NULL;
    size_t n = (size_t)CZ_ALIGN_UP(w, 16) * (size_t)CZ_ALIGN_UP(h, 4) * 2u;
    return shared_region(p, va, n, role);
}

static u16 *picture(uproc_t *p, u64 va, int w, int h)
{
    const region_t *r = picture_region(p, va, w, h, GPU_MEM_PICTURE);
    return r ? (u16 *)(void *)(r->mem + (va - r->va)) : NULL;
}

static bool own_tex(const uproc_t *p, u64 id)
{
    return id >= 1 && id <= CZ_V3D_TEX_MAX && (p->gpu.tex[(id - 1) / 32] >> ((id - 1) % 32) & 1u);
}

/* Check every region before uploading rows or submitting work whose stats
 * must be copied back. Adjacent user pages can have different permissions. */
static bool gpu_span(uproc_t *p, u64 va, size_t bytes, bool write)
{
    if (bytes && va > ~(u64)0 - (bytes - 1)) return false;
    for (size_t pos = 0, n; pos < bytes; pos += n)
        if (!uptr(p, va + pos, bytes - pos, write, &n)) return false;
    return true;
}

/* ------------------------------------------------------------------ frames -- */
static bool draws_ok(const uproc_t *p, const cz_v3d_gl_draw_t *d, u32 n)
{
    for (u32 i = 0; i < n; i++, d++) {
        /* a bool that is neither 0 nor 1 may be used as an index */
        const u8 *lit = (const u8 *)&d->lit, *z = (const u8 *)&d->depth_test, *cull = (const u8 *)&d->cull_back;
        if (*lit > 1 || *z > 1 || *cull > 1)
            return false;
        if ((d->how & CZ_V3D_HOW_FX) && (d->fx.shader & CZ_V3D_FX_TEX) && !own_tex(p, d->fx.tex))
            return false;
    }
    return true;
}

static i64 draw(uproc_t *p, u64 va)
{
    us_gpu_draw_t u;
    if (!gpu_span(p, va, sizeof u, true)) return -CZ_EINVAL;
    if (copy_in(p, &u, va, sizeof u) < 0)
        return -CZ_EINVAL;
    u16 *out = picture(p, u.out, u.w, u.h);
    if (!out || !p->gpu.verts || !u.num_draws || u.num_draws > CZ_V3D_GL_MAX_DRAWS || (u.draws & 3))
        return -CZ_EINVAL;
    size_t n = u.num_draws * sizeof(cz_v3d_gl_draw_t), k;
    const u8 *list = uptr(p, u.draws, n, false, &k);
    u8 *copy = NULL;
    if (list && k < n) {               /* across two pieces of its heap */
        if (!(copy = cz_malloc(n)))
            return -CZ_ENOMEM;
        list = copy_in(p, copy, u.draws, n) < 0 ? NULL : copy;
    }
    int r = -CZ_EINVAL;
    if (list && draws_ok(p, (const void *)list, u.num_draws)) {
        cz_v3d_frame_t f = {
            .w = u.w, .h = u.h, .out_rgb565 = out, .clear_rgb565 = u.clear, .store_ms = true, .panel_order = u.panel_order != 0,
            .no_dither = u.no_dither != 0, .draws = (const void *)list, .num_draws = u.num_draws,
            .gl_verts = p->gpu.verts, .gl_verts_cap = p->gpu.nverts,
        };
        memset(&u.stats, 0, sizeof u.stats);
        r = cz_v3d_submit_frame(&f, &u.stats);
    }
    cz_free(copy);
    return r < 0 ? r : copy_out(p, va, &u, sizeof u);
}

static i64 rt(uproc_t *p, u64 va)
{
    us_gpu_rt_t u;
    if (!gpu_span(p, va, sizeof u, true)) return -CZ_EINVAL;
    u32 in[CZ_V3D_MAX_UNIFORMS];
    if (copy_in(p, &u, va, sizeof u) < 0 || u.num_uniforms > CZ_V3D_MAX_UNIFORMS ||
        copy_in(p, in, u.uniforms, u.num_uniforms * 4u) < 0)
        return -CZ_EINVAL;
    u16 *out = picture(p, u.out, u.w, u.h);
    if (!out)
        return -CZ_EINVAL;
    memset(&u.stats, 0, sizeof u.stats);
    int r = cz_v3d_rt_pass(u.fs_id, out, u.w, u.h, u.clear, u.edge, in, u.num_uniforms, &u.stats);
    return r < 0 ? r : copy_out(p, va, &u, sizeof u);
}

/* code, words, inputs, units, lookups */
static i64 shader(uproc_t *p, const u64 *a)
{
    if (!a[1] || a[1] > CZ_V3D_USER_MAX_WORDS || a[2] > CZ_V3D_MAX_UNIFORMS || a[4] > CZ_V3D_USER_MAX_LOOKUPS)
        return -CZ_EINVAL;
    u8 units[CZ_V3D_USER_MAX_LOOKUPS] = { 0 };
    u64 *code = cz_malloc(a[1] * 8);
    if (!code)
        return -CZ_ENOMEM;
    int r = -CZ_EINVAL;
    if (copy_in(p, code, a[0], a[1] * 8) == 0 && copy_in(p, units, a[3], a[4]) == 0)
        r = cz_v3d_user_shader_tex(code, (u32)a[1], (u32)a[2], units, (u32)a[4]);
    if (r < 0) {                       /* the one before stays */
        cz_free(code);
        return r;
    }
    cz_free(p->gpu.code);
    p->gpu.code = code;
    p->gpu.words = (u32)a[1];
    p->gpu.inputs = (u32)a[2];
    p->gpu.lookups = (u32)a[4];
    memcpy(p->gpu.units, units, sizeof units);
    return 0;
}

static i64 pass(uproc_t *p, u64 va)
{
    us_gpu_pass_t u;
    if (!gpu_span(p, va, sizeof u, true)) return -CZ_EINVAL;
    u32 in[CZ_V3D_MAX_UNIFORMS];
    if (copy_in(p, &u, va, sizeof u) < 0 || !p->gpu.code || u.num_uniforms > CZ_V3D_MAX_UNIFORMS ||
        copy_in(p, in, u.uniforms, u.num_uniforms * 4u) < 0)
        return -CZ_EINVAL;
    cz_v3d_pass_t q = { .target = u.target, .w = u.w, .h = u.h, .uniforms = in, .num_uniforms = u.num_uniforms };
    if (u.target ? !own_tex(p, (u64)(i64)u.target) : !(q.out_rgb565 = picture(p, u.out, u.w, u.h)))
        return -CZ_EINVAL;
    for (u32 i = 0; i < CZ_V3D_USER_UNITS; i++) {
        if (u.tex[i] && !own_tex(p, (u64)(i64)u.tex[i]))
            return -CZ_EINVAL;
        q.tex[i] = u.tex[i];
        q.linear[i] = u.linear[i] != 0;
    }
    /* another app's program may have run since: the driver knows this one again */
    int r = cz_v3d_user_shader_tex(p->gpu.code, p->gpu.words, p->gpu.inputs, p->gpu.units, p->gpu.lookups);
    memset(&u.stats, 0, sizeof u.stats);
    if (r == 0)
        r = cz_v3d_user_pass(&q, &u.stats);
    return r < 0 ? r : copy_out(p, va, &u, sizeof u);
}

/* ---------------------------------------------------------------- textures -- */
static size_t tex_bytes(u64 w, u64 h)  /* at most: whole tiles, powers of two for the levels */
{
    size_t pw = 32, ph = 32;
    while (pw < w)
        pw <<= 1;
    while (ph < h)
        ph <<= 1;
    return pw * ph * 4 / 3 * 4 + 3 * CZ_PAGE;
}

static void tex_drop(uproc_t *p, u32 id)
{
    u32 w, h;
    cz_v3d_tex_size((int)id, 0, &w, &h);
    p->gpu.mem -= tex_bytes(w, h);
    p->gpu.tex[(id - 1) / 32] &= ~(1u << ((id - 1) % 32));
    cz_v3d_tex_free((int)id);
}

/* GPU_TEX_*, then width and height or the texture (level, x, y) */
static i64 tex(uproc_t *p, const u64 *a)
{
    if (a[0] == GPU_TEX_NEW || a[0] == GPU_TEX_TARGET) {
        if (!a[1] || !a[2] || a[1] > CZ_V3D_TEX_MAX_SIZE || a[2] > CZ_V3D_TEX_MAX_SIZE)
            return -CZ_EINVAL;
        size_t n = tex_bytes(a[1], a[2]);
        if (n > PROC_GPU_MAX || !room(p, n))
            return -CZ_ENOMEM;
        int id = a[0] == GPU_TEX_NEW ? cz_v3d_tex_create((u32)a[1], (u32)a[2]) : cz_v3d_target_create((u32)a[1], (u32)a[2]);
        if (id < 0)
            return id;
        if (a[0] == GPU_TEX_NEW)       /* the drivers' buffers were here */
            cz_v3d_tex_clear(id);
        p->gpu.mem += n;
        p->gpu.tex[(id - 1) / 32] |= 1u << ((id - 1) % 32);
        return id;
    }
    if (!own_tex(p, a[1]))
        return -CZ_EINVAL;
    int id = (int)a[1];
    u32 w, h;
    switch (a[0]) {
    case GPU_TEX_FREE: tex_drop(p, (u32)id); return 0;
    case GPU_TEX_LEVELS: return cz_v3d_tex_levels(id);
    case GPU_TEX_BUILD: cz_v3d_tex_build_levels(id); return 0;
    case GPU_TEX_PIXEL:
        if (a[2] >= cz_v3d_tex_levels(id))
            return -CZ_EINVAL;
        cz_v3d_tex_size(id, (u32)a[2], &w, &h);
        return a[3] < w && a[4] < h ? (i64)cz_v3d_tex_pixel(id, (u32)a[2], (u32)a[3], (u32)a[4]) : -CZ_EINVAL;
    }
    return -CZ_EINVAL;
}

static i64 tex_write(uproc_t *p, u64 va)
{
    us_gpu_tex_t u;
    if (copy_in(p, &u, va, sizeof u) < 0 || !own_tex(p, (u64)(i64)u.tex) || (u.px & 3) || u.w > CZ_V3D_TEX_MAX_SIZE ||
        u.h > CZ_V3D_TEX_MAX_SIZE)
        return -CZ_EINVAL;
    if (u.level >= cz_v3d_tex_levels(u.tex)) return -CZ_EINVAL;
    u32 width, height;
    cz_v3d_tex_size(u.tex, u.level, &width, &height);
    if (u.x > width || u.y > height || u.w > width - u.x || u.h > height - u.y)
        return -CZ_EINVAL;
    if (!u.w || !u.h) return 0;

    /* Check multi-row uploads before changing the first row. Only source
     * pixels need to be readable, not the padding between rows. */
    size_t n = u.w * sizeof(u32);
    u64 pitch = (u64)u.stride * sizeof(u32);
    if (u.px > ~(u64)0 - pitch * (u.h - 1)) return -CZ_EINVAL;
    if (u.h > 1) {
        if (pitch == n) {
            if (!gpu_span(p, u.px, n * u.h, false)) return -CZ_EINVAL;
        } else {
            for (u32 j = 0; j < u.h; j++)
                if (!gpu_span(p, u.px + j * pitch, n, false)) return -CZ_EINVAL;
        }
    }
    u32 row[CZ_V3D_TEX_MAX_SIZE];
    for (u32 j = 0; j < u.h; j++) {
        u64 from = u.px + j * pitch;
        size_t k = 0;
        const u8 *s = uptr(p, from, n, false, &k);
        if (s && k < n)                /* across two pieces of its heap */
            s = copy_in(p, row, from, n) < 0 ? NULL : (const u8 *)row;
        if (!s)
            return -CZ_EINVAL;
        int r = cz_v3d_tex_write(u.tex, u.level, u.x, u.y + j, u.w, 1, (const void *)s, u.w);
        if (r < 0)
            return r;
        if (j % 32 == 31)
            cz_yield();
    }
    return 0;
}

/* ----------------------------------------------------------------- display -- */
static i64 show(uproc_t *p, u64 va)
{
    const u16 *px = picture(p, va, CZ_LCD_WIDTH, CZ_LCD_HEIGHT);
    if (!px)
        return -CZ_EINVAL;
    int r = cz_gfx_direct(px);
    if (r == 0)
        p->gpu.shown = true;
    return r;
}

void gpu_picture_end(uproc_t *p)
{
    if (!p->gpu.shown)
        return;
    cz_gfx_direct_end();
    p->gpu.shown = false;
}

/* The last thread is gone, so no frame is under way with anything of p. */
void gpu_close(uproc_t *p)
{
    if (p->gpu.shown) {                /* the display may be reading it still */
        gpu_picture_end(p);
        cz_display_wait_idle();
    }
    for (u32 id = 1; id <= CZ_V3D_TEX_MAX; id++)
        if (own_tex(p, id))
            tex_drop(p, id);
    cz_free(p->gpu.code);
    p->gpu.code = NULL;
    /* The chip fetched the linked code directly from its kernel allocation. */
    if (!p->gpu.link_fault) cz_free(p->gpu.linked);
    p->gpu.linked = NULL;
}

/* dst, left, right, float count, operation, scale bits. Only a fixed driver
 * program sees the chip. Copy the two inputs once, including fragmented or
 * aliased regions. A blocked syscall can let another app thread write its
 * heap, and an in-flight DMA must survive even the app's exit on timeout. */
static int ssbo(uproc_t *p, const u64 *a, bool hardware)
{
    if (!a[3] || a[3] > 65536 || a[4] >= VC_VEC_COUNT || a[5] > 0xffffffffu)
        return -CZ_EINVAL;
    u32 bits = (u32)a[5];
    float scale;
    memcpy(&scale, &bits, sizeof scale);
    if (a[4] != VC_VEC_ADD && scale != 1.0f) return -CZ_EINVAL;

    size_t bytes = a[3] * sizeof(float), stride = CZ_ALIGN_UP(bytes, (size_t)64);
    /* Check the complete destination before launching or publishing a prefix. */
    if (!gpu_span(p, a[0], bytes, true)) return -CZ_EINVAL;

    /* One launch at a time under the V3D lock. Two worker programs fit
     * in 96 KiB of DMA, and scaled batches take up to 32 KiB on the heap. */
    if (hardware && a[3] >= 256 && !room(p, 96u << 10)) return -CZ_ENOMEM;
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    if (heap.free < PROC_RESERVE + 3 * stride + (34u << 10)) return -CZ_ENOMEM;
    u8 *storage = cz_memalign(64, 2 * stride);
    if (!storage) return -CZ_ENOMEM;
    float *left = (void *)storage, *right = (void *)(storage + stride);
    int rc = -CZ_EINVAL;
    if (!copy_in(p, left, a[1], bytes) && !copy_in(p, right, a[2], bytes)) {
        u8 *result = NULL;
        /* The CPU fallback can replace its left operand in place. */
        rc = cz_vc_dispatch_ssbo(&result, left, left, right, (unsigned)a[3], (vc_vec_op)a[4], scale);
        if (rc == -CZ_EIO) return rc;  /* DMA may still read storage. */
        if (!rc) rc = copy_out(p, a[0], result ? result + 64 : storage, bytes);
        cz_free(result);
    }
    cz_free(storage);
    return rc;
}

#include "gpu_linked.inc"

i64 sys_gpu(uproc_t *p, int nr, const u64 *a)
{
    if (nr == USYS_gpu_link)
        return link_program(p, a[0], a[1], a[2] == 1);
    if (nr == USYS_gpu_show)           /* does not need the V3D, nor wait for it */
        return show(p, a[0]);
    cz_v3d_lock();
    if (nr == USYS_gpu_linked) {
        i64 rc = linked_draw(p, a[0]);
        cz_v3d_unlock();
        return rc;
    }
    if (nr == USYS_gpu_ssbo) {
        bool hardware = !cz_is_emulated();
        i64 rc = hardware ? cz_v3d_init() : 0;
        if (!rc) rc = ssbo(p, a, hardware);
        cz_v3d_unlock();
        return rc;
    }
    i64 r = cz_v3d_init();
    if (r == 0 && !cz_v3d_gl_vertex_buffer(NULL))
        r = -CZ_ENOMEM;                /* the driver's own memory, before an app takes any */
    if (r == 0)
        switch (nr) {
        case USYS_gpu_open: r = copy_out(p, a[0], cz_v3d_get_info(), sizeof(cz_v3d_info_t)); break;
        case USYS_gpu_mem: r = mem(p, a[0], a[1]); break;
        case USYS_gpu_draw: r = draw(p, a[0]); break;
        case USYS_gpu_rt: r = rt(p, a[0]); break;
        case USYS_gpu_shader: r = shader(p, a); break;
        case USYS_gpu_pass: r = pass(p, a[0]); break;
        case USYS_gpu_tex: r = tex(p, a); break;
        case USYS_gpu_tex_write: r = tex_write(p, a[0]); break;
        default: r = -CZ_ENOSYS;
        }
    cz_v3d_unlock();
    return r;
}
