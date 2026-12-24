/* `v3d vcmtest <n>`: are frames whose tiles reference many vertices drawn
 * right?  ERRSTAT bits 13/14 (VCM errors) appear once a tile's primitives use
 * more than about 60 vertices.  This draws n large triangles, each one flat
 * colour, no depth test (the last one wins), computes on the CPU which
 * triangle covers each pixel centre, and counts the pixels that differ,
 * leaving out the ones within a pixel of an edge (fill rules differ there). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/board.h>
#include <cz/v3d.h>
#include <math.h>
#include <string.h>

#define VT_MAX 120

static u32 vt_rand(u32 *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

/* signed distance in pixels of (px, py) from the edge a -> b */
static float edge(const float *a, const float *b, float px, float py)
{
    const float ex = b[0] - a[0], ey = b[1] - a[1];
    const float len = sqrtf(ex * ex + ey * ey);
    return len > 0.0f ? ((px - a[0]) * ey - (py - a[1]) * ex) / len : 0.0f;
}

int cz_v3d_vcm_test(cz_tty_t *tty, int n)
{
    if (n < 1 || n > VT_MAX)
        n = 40;
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (cz_v3d_init() < 0 || !vb) {
        /* the buffer comes with the first frame: draw one */
        cz_tty_printf(tty, "vcmtest: run `v3d tri` first\n");
        return 1;
    }
    const int W = CZ_LCD_WIDTH, H = CZ_LCD_HEIGHT;
    u16 *out = cz_dma_alloc((size_t)W * H * 2u, 64);
    static float tri[VT_MAX][3][2];
    static u16 col[VT_MAX + 1];
    if (!out)
        return 1;
    u32 seed = 777u;
    for (int i = 0; i < n; i++) {
        /* distinct colours: 5/6/5 steps far apart */
        const u32 r = (u32)(i * 7) % 32u, g = (u32)(i * 13 + 20) % 64u, b = (u32)(i * 11 + 5) % 32u;
        col[i] = (u16)((r << 11) | (g << 5) | b);
        for (int k = 0; k < 3; k++) {
            tri[i][k][0] = (float)(vt_rand(&seed) % 480u) - 80.0f;
            tri[i][k][1] = (float)(vt_rand(&seed) % 330u) - 80.0f;
            cz_v3d_nv_vertex_t *v = &vb[i * 3 + k];
            v->xs = (i16)(tri[i][k][0] * 16.0f);
            v->ys = (i16)(tri[i][k][1] * 16.0f);
            v->zs = 0.5f;
            v->rhw = 1.0f;
            v->r = (float)r / 31.0f;
            v->g = (float)g / 63.0f;
            v->b = (float)b / 31.0f;
        }
    }
    col[n] = 0;                                   /* background */
    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb;
    f.count = (u32)n * 3u;
    f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = W;
    f.h = H;
    f.out_rgb565 = out;
    f.clear_rgb565 = 0;
    cz_v3d_stats_t st;
    const u32 e0 = cz_v3d_hw_read(0xf20u);
    const int rc = cz_v3d_submit_frame(&f, &st);
    if (rc < 0) {
        cz_tty_printf(tty, "vcmtest: frame failed (%d)\n", rc);
        cz_dma_free(out);
        return 1;
    }
    u32 checked = 0, wrong = 0, edges = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const float px = (float)x + 0.5f, py = (float)y + 0.5f;
            int want = n;
            bool near = false;
            for (int i = n - 1; i >= 0; i--) {    /* from the top: the last one wins */
                const float d0 = edge(tri[i][0], tri[i][1], px, py);
                const float d1 = edge(tri[i][1], tri[i][2], px, py);
                const float d2 = edge(tri[i][2], tri[i][0], px, py);
                const bool in = (d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0);
                if (fminf(fabsf(d0), fminf(fabsf(d1), fabsf(d2))) < 1.0f) {
                    near = true;                  /* on an edge: fill rules differ */
                    break;
                }
                if (in) {
                    want = i;
                    break;
                }
            }
            if (near) {
                edges++;
                continue;
            }
            /* nearest colour of the palette (the 565 store may dither) */
            const u16 p = out[y * W + x];
            int best = n, bd = 1 << 30;
            for (int i = 0; i <= n; i++) {
                const int dr = (int)(p >> 11) - (int)(col[i] >> 11);
                const int dg = (int)((p >> 5) & 63) - (int)((col[i] >> 5) & 63);
                const int db = (int)(p & 31) - (int)(col[i] & 31);
                const int d = dr * dr + dg * dg + db * db;
                if (d < bd) { bd = d; best = i; }
            }
            checked++;
            /* wrong when another colour is strictly closer than the expected
             * one (the 64-step palette repeats beyond 64 triangles) */
            const int er = (int)(p >> 11) - (int)(col[want] >> 11);
            const int eg = (int)((p >> 5) & 63) - (int)((col[want] >> 5) & 63);
            const int eb = (int)(p & 31) - (int)(col[want] & 31);
            if (er * er + eg * eg + eb * eb > bd)
                wrong++;
            (void)best;
        }
    cz_tty_printf(tty, "vcmtest %d triangles: ERRSTAT 0x%x -> 0x%x; %u pixels checked, %u wrong "
                  "(%u near an edge skipped)\n", n, e0, cz_v3d_hw_read(0xf20u), checked, wrong, edges);
    cz_dma_free(out);
    return wrong != 0;
}

/* `v3d panelcheck`: the same NV frame in plain RGB565 and in panel byte order
 * (frame.panel_order), compared pixel by pixel after swapping back.  Flat
 * triangles of the 64 colours i*0x0421 + i*... and a 6-step gradient, so
 * the stores' rounding shows. */
int cz_v3d_panel_check(cz_tty_t *tty)
{
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (cz_v3d_init() < 0 || !vb || cap < 3u * 64u) {
        cz_tty_printf(tty, "panelcheck: run `v3d tri` first\n");
        return 1;
    }
    const int W = CZ_LCD_WIDTH, H = CZ_LCD_HEIGHT;
    const u32 npx = (u32)(W * H);
    u16 *a = cz_dma_alloc(npx * 2u, 64), *b = cz_dma_alloc(npx * 2u, 64);
    if (!a || !b) {
        if (a) cz_dma_free(a);
        if (b) cz_dma_free(b);
        return 1;
    }
    /* 64 vertical stripes, each a quad (two triangles) with a gradient */
    u32 nv = 0;
    for (int i = 0; i < 32; i++) {
        const float x0 = (float)(i * W / 32), x1 = (float)((i + 1) * W / 32);
        const float xy[6][2] = { { x0, 0 }, { x1, 0 }, { x0, (float)H }, { x1, 0 }, { x1, (float)H }, { x0, (float)H } };
        for (int k = 0; k < 6; k++) {
            cz_v3d_nv_vertex_t *v = &vb[nv++];
            v->xs = (i16)(xy[k][0] * 16.0f);
            v->ys = (i16)(xy[k][1] * 16.0f);
            v->zs = 0.5f;
            v->rhw = 1.0f;
            const float t = xy[k][1] / (float)H;
            v->r = (float)i / 31.0f;
            v->g = t;
            v->b = 1.0f - t * (float)(i & 7) / 7.0f;
        }
    }
    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb;
    f.count = nv;
    f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = W;
    f.h = H;
    f.clear_rgb565 = 0x0861u;
    cz_v3d_stats_t st;
    memset(a, 0x55, npx * 2u);
    memset(b, 0x55, npx * 2u);
    f.out_rgb565 = a;
    int rc = cz_v3d_submit_frame(&f, &st);
    f.out_rgb565 = b;
    f.panel_order = true;
    if (rc >= 0)
        rc = cz_v3d_submit_frame(&f, &st);
    if (rc < 0) {
        cz_tty_printf(tty, "panelcheck: frame failed (%d)\n", rc);
        cz_dma_free(a);
        cz_dma_free(b);
        return 1;
    }
    u32 eq = 0, near = 0, shown = 0;
    int dmax[3] = { 0, 0, 0 };
    for (u32 i = 0; i < npx; i++) {
        const u16 p = a[i], q = (u16)((b[i] >> 8) | (b[i] << 8));
        const int d[3] = { (int)(q >> 11) - (int)(p >> 11), (int)((q >> 5) & 63u) - (int)((p >> 5) & 63u),
                           (int)(q & 31u) - (int)(p & 31u) };
        bool n1 = true;
        for (int c = 0; c < 3; c++) {
            const int ad = d[c] < 0 ? -d[c] : d[c];
            if (ad > dmax[c]) dmax[c] = ad;
            if (ad > 1) n1 = false;
        }
        if (p == q) eq++;
        else if (n1) near++;
        if (p != q && shown < 12u && (i % 211u) == 0u) {
            shown++;
            cz_tty_printf(tty, "  px %u: plain %04x, panel %04x (swapped back %04x)\n", i, p, b[i], q);
        }
    }
    cz_tty_printf(tty, "panelcheck: %u equal, %u one step off, %u worse; largest difference "
                  "r %d g %d b %d\n", eq, near, npx - eq - near, dmax[0], dmax[1], dmax[2]);
    cz_dma_free(a);
    cz_dma_free(b);
    return eq + near == npx ? 0 : 1;
}

/* `v3d storetest`: how the tile store turns 8-bit channels into 565.  For a
 * grey level X, a full-screen flat frame; prints the lowest and highest 5/6/5
 * value seen anywhere in the frame, with the dithered and the plain store. */
int cz_v3d_store_test(cz_tty_t *tty)
{
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (cz_v3d_init() < 0 || !vb) {
        cz_tty_printf(tty, "storetest: run `v3d tri` first\n");
        return 1;
    }
    const int W = CZ_LCD_WIDTH, H = CZ_LCD_HEIGHT;
    const u32 npx = (u32)(W * H);
    u16 *a = cz_dma_alloc(npx * 2u, 64);
    if (!a)
        return 1;
    static const u8 xs[] = { 0, 2, 4, 6, 8, 12, 16, 24, 28, 100, 128, 224, 226, 248, 252, 255 };
    for (u32 k = 0; k < sizeof(xs); k++) {
        const float c = (float)xs[k] / 255.0f;
        const float xy[6][2] = { { 0, 0 }, { (float)W, 0 }, { 0, (float)H },
                                 { (float)W, 0 }, { (float)W, (float)H }, { 0, (float)H } };
        for (int i = 0; i < 6; i++) {
            vb[i].xs = (i16)(xy[i][0] * 16.0f);
            vb[i].ys = (i16)(xy[i][1] * 16.0f);
            vb[i].zs = 0.5f;
            vb[i].rhw = 1.0f;
            vb[i].r = vb[i].g = vb[i].b = c;
        }
        cz_tty_printf(tty, "X=%3u:", xs[k]);
        for (int nd = 0; nd < 2; nd++) {
            cz_v3d_frame_t f;
            memset(&f, 0, sizeof(f));
            f.verts = vb;
            f.count = 6;
            f.mode = CZ_V3D_PRIM_TRIANGLES;
            f.w = W;
            f.h = H;
            f.out_rgb565 = a;
            f.no_dither = nd != 0;
            cz_v3d_stats_t st;
            if (cz_v3d_submit_frame(&f, &st) < 0) {
                cz_dma_free(a);
                return 1;
            }
            u32 lo[3] = { 99, 99, 99 }, hi[3] = { 0, 0, 0 };
            for (u32 i = 0; i < npx; i++) {
                const u32 v[3] = { (u32)a[i] >> 11, ((u32)a[i] >> 5) & 63u, (u32)a[i] & 31u };
                for (int c3 = 0; c3 < 3; c3++) {
                    if (v[c3] < lo[c3]) lo[c3] = v[c3];
                    if (v[c3] > hi[c3]) hi[c3] = v[c3];
                }
            }
            cz_tty_printf(tty, "  %s r %u..%u g %u..%u b %u..%u", nd ? "plain" : "dither",
                          lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]);
        }
        cz_tty_printf(tty, "\n");
    }
    cz_dma_free(a);
    return 0;
}

/* `v3d earlyz test`: the same frames without and with early-Z must be equal in
 * every pixel.  Full-screen layers front to back (what early-Z is for) and
 * back to front (nothing to drop), triangles that cut through each other, and
 * the same triangles twice in other colours: there the second one lies at the
 * same depth and must win.  Prints the render time (best of 5) and how many
 * quads the V3D dropped before shading. */
#define EZ_LAYERS 40
#define EZ_TRIS   60

static u32 ez_scene(cz_v3d_nv_vertex_t *vb, int scene)
{
    u32 nv = 0, seed = 4711u;
    if (scene < 2) {
        for (int i = 0; i < EZ_LAYERS; i++) {
            const int depth = scene == 0 ? i : EZ_LAYERS - 1 - i;
            for (int k = 0; k < 6; k++) {
                const bool right = k == 1 || k == 3 || k == 4, low = k == 2 || k >= 4;
                vb[nv++] = (cz_v3d_nv_vertex_t){
                    .xs = (i16)(right ? CZ_LCD_WIDTH * 16 : 0), .ys = (i16)(low ? CZ_LCD_HEIGHT * 16 : 0),
                    .zs = (float)(depth + 1) / (float)(EZ_LAYERS + 2), .rhw = 1.0f,
                    .r = (float)(i % 8) / 7.0f, .g = right ? 1.0f : 0.0f, .b = low ? 1.0f : 0.0f };
            }
        }
        return nv;
    }
    for (int i = 0; i < EZ_TRIS * 3; i++) {
        cz_v3d_nv_vertex_t *v = &vb[nv++];
        v->xs = (i16)(((int)(vt_rand(&seed) % 480u) - 80) * 16);
        v->ys = (i16)(((int)(vt_rand(&seed) % 330u) - 80) * 16);
        v->zs = (float)(vt_rand(&seed) % 1000u) / 1000.0f;
        v->rhw = 1.0f;
        v->r = (float)(vt_rand(&seed) % 256u) / 255.0f;
        v->g = (float)(vt_rand(&seed) % 256u) / 255.0f;
        v->b = (float)(vt_rand(&seed) % 256u) / 255.0f;
    }
    if (scene == 3)
        for (u32 i = 0; i < EZ_TRIS * 3u; i++) {
            vb[nv] = vb[i];
            vb[nv].r = 1.0f - vb[i].r;
            vb[nv].g = 1.0f - vb[i].g;
            nv++;
        }
    return nv;
}

static u32 ez_count(u32 event)
{
    u32 ev[CZ_V3D_PERF_MAX], n[CZ_V3D_PERF_MAX];
    const int k = cz_v3d_perf_read(ev, n);
    for (int i = 0; i < k; i++)
        if (ev[i] == event)
            return n[i];
    return 0;
}

int cz_v3d_early_z_test(cz_tty_t *tty)
{
    static const char *const names[] = { "front to back", "back to front", "crossing", "same depth" };
    u32 cap = 0;
    const bool present = cz_v3d_init() == 0;
    cz_v3d_nv_vertex_t *vb = present ? cz_v3d_vertex_buffer(&cap) : NULL;
    if (!vb || cap < EZ_TRIS * 6u) {
        cz_tty_printf(tty, "earlyz test: no V3D here\n");
        return 1;
    }
    const u32 npx = (u32)CZ_LCD_WIDTH * CZ_LCD_HEIGHT;
    u16 *out[2] = { cz_dma_alloc(npx * 2u, 64), cz_dma_alloc(npx * 2u, 64) };
    const bool was = cz_v3d_early_z();
    int rc = out[0] && out[1] ? 0 : -CZ_ENOMEM;
    u32 total = 0;
    cz_v3d_perf_enable(true);
    for (int scene = 0; scene < 4 && !rc; scene++) {
        cz_v3d_frame_t f = { .verts = vb, .count = ez_scene(vb, scene), .mode = CZ_V3D_PRIM_TRIANGLES,
                             .w = CZ_LCD_WIDTH, .h = CZ_LCD_HEIGHT, .clear_rgb565 = 0x0861u, .depth_test = true };
        u32 best[2] = { ~0u, ~0u }, clipped[2] = { 0 }, cycles[2] = { 0 };
        for (int on = 0; on < 2 && !rc; on++) {
            cz_v3d_set_early_z(on != 0);
            f.out_rgb565 = out[on];
            memset(out[on], on ? 0xaa : 0x55, npx * 2u);
            for (int i = 0; i < 5 && !rc; i++) {
                cz_v3d_stats_t st;
                rc = cz_v3d_submit_frame(&f, &st);
                if (!rc && st.render_us < best[on])
                    best[on] = st.render_us;
            }
            clipped[on] = ez_count(2);
            cycles[on] = ez_count(15);
        }
        if (rc)
            break;
        u32 wrong = 0;
        for (u32 i = 0; i < npx; i++)
            wrong += out[0][i] != out[1][i];
        total += wrong;
        cz_tty_printf(tty, "earlyz %-13s: render %u -> %u us, fragment cycles %u -> %u, quads clipped %u -> %u, %u wrong\n",
                      names[scene], best[0], best[1], cycles[0], cycles[1], clipped[0], clipped[1], wrong);
    }
    cz_v3d_perf_enable(false);
    cz_v3d_set_early_z(was);
    for (int i = 0; i < 2; i++)
        if (out[i])
            cz_dma_free(out[i]);
    if (rc) {
        cz_tty_printf(tty, "earlyz test: failed (%d)\n", rc);
        return 1;
    }
    cz_tty_printf(tty, "earlyz test: %u wrong in all\n", total);
    return total != 0;
}
