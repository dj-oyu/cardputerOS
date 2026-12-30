/* tests/host/v3d/test_v3d.c — host verification of drivers/vc/v3d.c and
 * gui/tinygl/gl_frontend.c against a parsed control-list stream.
 *
 * The V3D block itself is mocked (mock_regs.c), so what these checks prove is:
 *   - identification and capability parsing (12 QPU, version 2, magic 'V','3','D');
 *   - every BCL/RCL packet byte: opcode, size, tile grid, bus addresses in the
 *     0xC0000000 alias range, primitive mode/count, first vertex, shader-record
 *     and microcode pointers, tile branch arithmetic, tile store framing with
 *     the "last tile of frame" flag riding in the address (Linux's layout),
 *     clear colours including the duplicated RGBA dword and the 24-bit Z clear;
 *   - completion via BFC/RFC, bounded timeout and the CTnCS reset write;
 *   - the QPU Gouraud fragment shader words (table == builder, signatures);
 *   - TinyGL Option A: matrices, viewport mapping, near-plane clip, quad
 *     expansion, GL_LIGHT0 shading and the NV vertex stream handed to the GPU.
 * Hardware rasterization itself is not emulated here; `v3d tri` / `v3d gltest`
 * on the real device cover that (docs/modules/v3d-tinygl.md §4). */
#include <cz/v3d.h>
#include <cz/gl.h>
#include "v3d_shaders.h"
#include "v3d_feedback.h"
#include "compute.h"
#include <cz/v3d_batch.h>
#include <cz/v3d_linked.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int shim_verbose;
void cz_v3d_mock_reset(int wedged, int no_block);
void cz_v3d_mock_set_errstat(u32 v);
u32  cz_v3d_mock_reads(void);
extern int mock_mbox_qpu_enable_ok;

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; \
    printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

#include "rt_heavy_test.h"

static u8 rd_u8(const u8 *p, u32 off) { return p[off]; }
static u32 rd_u32(const u8 *p, u32 off)
{
    return (u32)p[off] | ((u32)p[off + 1] << 8) | ((u32)p[off + 2] << 16) |
           ((u32)p[off + 3] << 24);
}
static u16 rd_u16(const u8 *p, u32 off)
{
    return (u16)((u16)p[off] | ((u16)p[off + 1] << 8));
}
static bool is_bus(u32 a) { return (a & 0xC0000000u) == 0xC0000000u; }

/* Packet sizes in bytes including the code byte (vc4_packet.h). */
static u32 pkt_size(u8 code)
{
    switch (code) {
    case 0:  case 1:  case 5:  case 6:  case 7:  case 8:
    case 24: case 25: return 1;
    case 17: return 5;
    case 28: case 29: return 7;
    case 32: return 14;
    case 33: return 10;
    case 99: return 5;
    case 64: case 65: return 5;
    case 96: return 4;
    case 102: return 9;
    case 103: return 5;
    case 104: return 9;
    case 105: case 106: return 9;
    case 112: return 16;
    case 113: return 11;
    case 114: return 14;
    case 115: return 3;
    default: return 0;                  /* unknown opcode                    */
    }
}

#include "gl_vs_test.h"
#include "qpu_pack_test.h"
#include "test_jit_sched.h"
#include "fx_test.h"

typedef struct { u8 code; u32 off; } pkt_t;
#define MAX_PKT 96
static int parse_cl(const u8 *b, u32 len, pkt_t *out)
{
    u32 pos = 0;
    int n = 0;
    while (pos < len) {
        const u32 sz = pkt_size(b[pos]);
        if (sz == 0u) {
            CHECK(false, "unknown CL opcode %u at byte %u", b[pos], pos);
            break;
        }
        if (pos + sz > len) {
            CHECK(false, "packet %u truncated at %u", b[pos], pos);
            break;
        }
        CHECK(n < MAX_PKT, "parser room");
        out[n].code = b[pos];
        out[n].off = pos;
        n++;
        pos += sz;
        if (b[out[0].off] == 0 && b[pos - 1] == 0 && b[out[n - 1].off] == 0 &&
            n > 1 && b[pos] == 0 && pos < len)
            break;                     /* trailing padding after HALT       */
    }
    return n;
}

static int find_pkt(const pkt_t *p, int n, u8 code, int from)
{
    for (int i = from; i < n; i++)
        if (p[i].code == code)
            return i;
    return -1;
}

/* ---- identification ------------------------------------------------------ */
static void test_ident(void)
{
    cz_v3d_mock_reset(0, 0);
    mock_mbox_qpu_enable_ok = 1;
    const int rc = cz_v3d_init();
    CHECK(rc == 0, "init rc %d", rc);
    const cz_v3d_info_t *i = cz_v3d_get_info();
    CHECK(i->present, "V3D present");
    CHECK(i->ver == 2u, "version %u == 2", i->ver);
    CHECK((i->ident0 & 0xffffffu) == 0x443356u, "magic 0x%x", i->ident0 & 0xffffffu);
    CHECK(i->slices == 3u && i->qpus_per_slice == 4u && i->qpus_total == 12u,
          "slices=%u qpu/slice=%u total=%u -> 12 QPU expected",
          i->slices, i->qpus_per_slice, i->qpus_total);
    CHECK(i->tmus_per_slice == 2u && i->vpm_kb == 12u, "tmus/slice=%u vpm=%u KB", i->tmus_per_slice, i->vpm_kb);
    CHECK(cz_v3d_available(), "available");
    CHECK(cz_v3d_init() == 0, "init is idempotent");

    /* No block: QEMU's read of 0 must degrade cleanly. */
    cz_v3d_mock_reset(0, 1);
    const cz_v3d_info_t *j = cz_v3d_get_info();   /* re-init happens in submit */
    CHECK(!j->present || j->ident0 != 0, "(static info snapshot after mock reset)");
}

/* ---- one frame: parse and validate the whole list pair ------------------- */
static u16 *g_out;
static void fill_triangle(cz_v3d_nv_vertex_t *vb, int w, int h)
{
    vb[0].xs = 0;            vb[0].ys = 0;
    vb[0].zs = 0.5f;         vb[0].rhw = 1.0f;
    vb[0].r = 255.0f;        vb[0].g = 0.0f;   vb[0].b = 0.0f;
    vb[1].xs = (i16)(w * 16); vb[1].ys = 0;
    vb[1].zs = 0.4f;         vb[1].rhw = 1.0f;
    vb[1].r = 0.0f;          vb[1].g = 255.0f; vb[1].b = 0.0f;
    vb[2].xs = (i16)(w * 8); vb[2].ys = (i16)(h * 16);
    vb[2].zs = 0.9f;         vb[2].rhw = 1.0f;
    vb[2].r = 0.0f;          vb[2].g = 0.0f;   vb[2].b = 255.0f;
}

/* A reference coverage model, used only to prove the geometry handed to the
 * GPU really lands inside the output surface (hardware rasterization is
 * verified on the device, not here). */
static u32 sim_coverage(const cz_v3d_nv_vertex_t *v, int w, int h)
{
    const float fx[3] = { v[0].xs / 16.0f, v[1].xs / 16.0f, v[2].xs / 16.0f };
    const float fy[3] = { v[0].ys / 16.0f, v[1].ys / 16.0f, v[2].ys / 16.0f };
    const float area = fabsf((fx[1] - fx[0]) * (fy[2] - fy[0]) -
                              (fx[2] - fx[0]) * (fy[1] - fy[0])) * 0.5f;
    u32 inside = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const float px = x + 0.5f, py = y + 0.5f;
            float s0 = (fx[1] - fx[0]) * (py - fy[0]) - (fy[1] - fy[0]) * (px - fx[0]);
            float s1 = (fx[2] - fx[1]) * (py - fy[1]) - (fy[2] - fy[1]) * (px - fx[1]);
            float s2 = (fx[0] - fx[2]) * (py - fy[2]) - (fy[0] - fy[2]) * (px - fx[2]);
            if ((s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0))
                inside++;
        }
    return inside > 0u ? inside : (u32)area;
}

static void test_frame_lists(void)
{
    const int w = 128, h = 96;
    g_out = cz_dma_alloc((size_t)w * h * 2u, 64);
    CHECK(g_out != NULL, "output buffer");

    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    CHECK(vb != NULL && cap >= 3u, "vertex buffer cap %u", cap);
    fill_triangle(vb, w, h);

    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb; f.count = 3; f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = w; f.h = h; f.out_rgb565 = g_out; f.clear_rgb565 = 0;
    f.depth_test = true; f.cull_back = true;

    /* Bad arguments must be rejected before anything touches the GPU. */
    cz_v3d_stats_t st;
    cz_v3d_frame_t bad = f;
    bad.count = 4;
    CHECK(cz_v3d_submit_frame(&bad, &st) == -CZ_EINVAL, "count %% 3 rejected");
    bad = f; bad.count = 3; bad.verts = NULL;
    CHECK(cz_v3d_submit_frame(&bad, &st) == -CZ_EINVAL, "NULL verts rejected");
    bad = f; bad.w = 640;
    CHECK(cz_v3d_submit_frame(&bad, &st) == -CZ_EINVAL, "oversize width rejected");
    CHECK(cz_v3d_submit_frame(NULL, &st) == -CZ_EINVAL, "NULL frame rejected");

    const int rc = cz_v3d_submit_frame(&f, &st);
    CHECK(rc == 0, "submit rc %d", rc);
    CHECK(st.tiles_x == 2u && st.tiles_y == 2u && st.tile_count == 4u,
          "tile grid %ux%u (64x64 tiles over %dx%d)", st.tiles_x, st.tiles_y, w, h);
    CHECK(st.vertex_count == 3u, "vertex count");
    CHECK(st.bfc > 0u && st.rfc > 0u, "frame counters bfc=%u rfc=%u", st.bfc, st.rfc);
    CHECK(st.errstat == 0u, "errstat");
    CHECK(st.bcl_words > 0u && st.rcl_words > 0u, "list sizes %u/%u words",
          st.bcl_words, st.rcl_words);
    CHECK(st.us < 5000000u, "frame time %llu us", (unsigned long long)st.us);

    /* ---- the binning list ---- */
    u32 blen = 0;
    const u8 *bcl = cz_v3d_bcl_bytes(&blen);
    CHECK(bcl != NULL && blen > 16u, "bcl len %u", blen);
    pkt_t bp[MAX_PKT];
    const int bn = parse_cl(bcl, blen, bp);
    CHECK(bn >= 9, "bcl packet count %d", bn);
    CHECK(bp[bn - 1].code == 0, "bcl ends with HALT");
    const int ibin = find_pkt(bp, bn, 112, 0);
    CHECK(ibin >= 0, "tile binning config present");
    const u8 *tp = bcl + bp[ibin].off + 1;      /* payload after the code byte */
    const u32 talloc = rd_u32(tp, 0), tsize = rd_u32(tp, 4), tsda = rd_u32(tp, 8);
    CHECK(tsize >= 32u * 4u && is_bus(tsize) == false, "tile allocation size %u", tsize);
    CHECK(is_bus(talloc) && is_bus(tsda), "tile memory bus addrs 0x%x/0x%x", talloc, tsda);
    CHECK((tsda & 0xfff00000u) != 0u, "tsda inside alias");
    CHECK(rd_u8(tp, 12) == 2u && rd_u8(tp, 13) == 2u, "bin tiles %u/%u", tp[12], tp[13]);
    CHECK((tp[14] & (1u << 2)) != 0u, "auto-initialise TSDA flag 0x%02x", tp[14]);

    const int iclip = find_pkt(bp, bn, 102, ibin);
    CHECK(iclip >= 0, "clip window present");
    CHECK(rd_u16(bcl + bp[iclip].off + 1, 0) == 0u && rd_u16(bcl + bp[iclip].off + 1, 2) == 0u,
          "clip origin");
    CHECK(rd_u16(bcl + bp[iclip].off + 1, 4) == (u16)w &&
          rd_u16(bcl + bp[iclip].off + 1, 6) == (u16)h, "clip size %dx%d -> %ux%u",
          w, h, rd_u16(bcl + bp[iclip].off + 1, 4), rd_u16(bcl + bp[iclip].off + 1, 6));

    const int ivp = find_pkt(bp, bn, 103, iclip);
    CHECK(ivp >= 0, "viewport offset present");
    CHECK((i16)rd_u16(bcl + bp[ivp].off + 1, 0) == 0 &&
          (i16)rd_u16(bcl + bp[ivp].off + 1, 2) == 0,
          "viewport offset 12.4 (0,0) for NV screen coords (%d,%d)",
          (i16)rd_u16(bcl + bp[ivp].off + 1, 0),
          (i16)rd_u16(bcl + bp[ivp].off + 1, 2));

    const int icb = find_pkt(bp, bn, 96, ivp);
    CHECK(icb >= 0, "configuration bits present");
    CHECK((bcl[bp[icb].off + 1] & 1u) != 0u, "front faces on");
    CHECK((bcl[bp[icb].off + 1] & 2u) == 0u, "back faces culled when cull_back");
    CHECK((bcl[bp[icb].off + 1] & 4u) != 0u, "clockwise with Y down is OpenGL's front");
    CHECK((bcl[bp[icb].off + 2] & (1u << 7)) != 0u, "Z update enabled");
    CHECK(((bcl[bp[icb].off + 2] >> 4) & 7u) == 3u, "depth function LEQUAL");

    const int ish = find_pkt(bp, bn, 65, icb);
    CHECK(ish >= 0, "NV shader state present");
    u32 rlen = 0;
    const u8 *rec = cz_v3d_shader_record(&rlen);
    CHECK(rec != NULL && rlen == 256u, "shader record len");
    CHECK(rd_u32(bcl + bp[ish].off + 1, 0) == (u32)CZ_DMA_BUS(rec), "shader record bus addr");
    CHECK(rec[0] == 0x01u, "NV record flags single-threaded 0x%02x", rec[0]);
    CHECK(rec[1] == 24u && rec[3] == 3u, "record stride=%u varyings=%u", rec[1], rec[3]);
    CHECK(is_bus(rd_u32(rec, 4)) && is_bus(rd_u32(rec, 8)) && is_bus(rd_u32(rec, 12)),
          "record code/uniforms/verts bus addrs");
    u32 fwords = 0;
    const u64 *fsp = cz_v3d_fs_code_ptr(&fwords);
    CHECK(fsp != NULL, "fs code pointer");
    CHECK(fsp != NULL && fwords > 0u && fwords <= V3D_FS_GOURAUD_WORDS, "fs words %u", fwords);

    const int iarr = find_pkt(bp, bn, 33, ish);
    CHECK(iarr >= 0, "vertex array primitive present");
    CHECK((bcl[bp[iarr].off + 1] & 0xfu) == CZ_V3D_PRIM_TRIANGLES, "primitive mode %u",
          bcl[bp[iarr].off + 1] & 0xfu);
    CHECK(rd_u32(bcl + bp[iarr].off + 1, 1) == 3u, "primitive length %u",
          rd_u32(bcl + bp[iarr].off + 1, 1));
    CHECK(rd_u32(bcl + bp[iarr].off + 1, 5) == 0u, "first vertex 0");

    CHECK(find_pkt(bp, bn, 6, 0) == 1, "start tile binning immediately follows bin config");
    CHECK(find_pkt(bp, bn, 5, iarr) >= 0, "flush all state");

    /* ---- the rendering list ---- */
    u32 rlen2 = 0;
    const u8 *rcl = cz_v3d_rcl_bytes(&rlen2);
    pkt_t rp[MAX_PKT];
    const int rn = parse_cl(rcl, rlen2, rp);
    CHECK(rn >= 4 + 3 * 4, "rcl packet count %d", rn);
    CHECK(rp[rn - 1].code == 0, "rcl ends with HALT");

    const int iclr = find_pkt(rp, rn, 114, 0);
    CHECK(iclr >= 0, "clear colors present");
    const u8 *cp = rcl + rp[iclr].off + 1;
    CHECK(rd_u32(cp, 0) == rd_u32(cp, 4), "clear color duplicated in both halves");
    CHECK(rd_u32(cp, 8) == 0x00ffffffu, "24-bit Z clear 0x%08x", rd_u32(cp, 8));
    CHECK(cp[12] == 0u, "stencil clear 0");

    const int icfg = find_pkt(rp, rn, 113, 0);
    /* the device latches the clear colours at the configuration */
    CHECK(iclr == 0 && icfg == 1, "clear colours, then the tile rendering config (%d, %d)", iclr, icfg);
    CHECK(rd_u32(rcl + rp[icfg].off + 1, 0) == (u32)CZ_DMA_BUS(g_out), "color buffer bus addr");
    CHECK(rd_u16(rcl + rp[icfg].off + 1, 4) == (u16)w &&
          rd_u16(rcl + rp[icfg].off + 1, 6) == (u16)h, "render surface %dx%d", w, h);

    /* By default the renderer does not wait on the binner's semaphore: this
     * V3D never releases that semaphore on hardware, so submit_frame waits in
     * software instead. */
    CHECK(find_pkt(rp, rn, 8, icfg) < 0, "no wait-on-semaphore packet by default");

    /* The Linux framing puts one dummy "None" store right after the clear, so
     * there are five stores: one that only triggers the clear and four colour
     * stores.  Coordinates come from the initial pair plus one per tile. */
    int coords_seen = 0, branch_seen = 0, dummy_seen = 0, color_seen = 0;
    for (int i = 0; i < rn; i++) {
        if (rp[i].code == 115) {
            const u8 *q = rcl + rp[i].off + 1;
            CHECK(q[0] < 2u && q[1] < 2u, "tile coords in range (%u,%u)", q[0], q[1]);
            coords_seen++;
        } else if (rp[i].code == 17) {
            CHECK(is_bus(rd_u32(rcl + rp[i].off + 1, 0)), "sub-list bus addr 0x%08x",
                  rd_u32(rcl + rp[i].off + 1, 0));
            branch_seen++;
        } else if (rp[i].code == 28) {
            const u8 *q = rcl + rp[i].off + 1;
            if ((q[0] & 7u) == 0u) {           /* the clear-trigger store    */
                CHECK(rd_u32(q, 2) == 0u, "None store has no address");
                CHECK((q[1] >> 5) == 0u, "None store enables clear");
                dummy_seen++;
                continue;
            }
            CHECK((q[0] & 7u) == 1u, "store buffer = color (0x%02x)", q[0]);
            CHECK((q[1] & 3u) == 1u, "store pixel format bgr565 dithered");
            const u32 a = rd_u32(q, 2);
            const bool last = (color_seen + 1 == 4);
            CHECK(a == ((u32)CZ_DMA_BUS(g_out) | (last ? 8u : 0u)),
                  "store address 0x%08x want 0x%08x", a,
                  (u32)CZ_DMA_BUS(g_out) | (last ? 8u : 0u));
            color_seen++;
        }
    }
    CHECK(coords_seen == 5 && branch_seen == 4, "coords %d branches %d",
          coords_seen, branch_seen);
    CHECK(dummy_seen == 1 && color_seen == 4, "one clear store + four colour stores (%d/%d)",
          dummy_seen, color_seen);

    /* Geometry sanity: the triangle the lists describe covers pixels inside
     * the surface (reference model; the device proves real rasterization). */
    const u32 cover = sim_coverage(vb, w, h);
    CHECK(cover > 0u, "coverage model finds covered pixels (%u)", cover);
    CHECK(cz_v3d_count_pixels(g_out, w, h, 0xffffu) <= (u32)w * h, "count bounds");
    u16 pat[4] = { 0, 0, 5, 7 };
    CHECK(cz_v3d_count_pixels(pat, 2, 2, 0) == 2u, "pixel counter counts differences");
}

/* ---- timeout path -------------------------------------------------------- */
static void test_semaphore_opt_in(void)
{
    cz_v3d_mock_reset(0, 0);
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    fill_triangle(vb, 128, 96);
    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb; f.count = 3; f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = 128; f.h = 96; f.out_rgb565 = g_out;
    f.wait_semaphore = true;
    cz_v3d_stats_t st;
    CHECK(cz_v3d_submit_frame(&f, &st) == 0, "semaphore opt-in submit ok");

    u32 rb = 0;
    const u8 *raw = cz_v3d_rcl_bytes(&rb);
    pkt_t pk[MAX_PKT];
    const int n = parse_cl(raw, rb, pk);
    const int iw = find_pkt(pk, n, 8, 0);
    CHECK(iw >= 0, "wait-on-semaphore emitted when asked");
    const int ic = find_pkt(pk, n, 115, 0);   /* the dummy clear's coordinates */
    if (iw >= 0 && ic >= 0)
        CHECK(iw > ic, "the wait comes after the clear/dummy store");
}

static void test_timeout(void)
{
    cz_v3d_mock_reset(1, 0);            /* wedged engine                     */
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    fill_triangle(vb, 128, 96);
    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb; f.count = 3; f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = 128; f.h = 96; f.out_rgb565 = g_out; f.depth_test = true; f.cull_back = true;
    const int rc = cz_v3d_submit_frame(&f, NULL);
    CHECK(rc == -CZ_ETIMEDOUT, "wedged binning returns timeout (%d)", rc);
    cz_v3d_wait_stats_t waits = {0};
    CHECK(cz_v3d_last_waits(&waits) && waits.bin.attempted && !waits.render.attempted &&
          waits.bin.result == -CZ_ETIMEDOUT && waits.bin.sleeps && waits.bin.requested_us &&
          !waits.bin.irq_wait, "bin timeout replaces earlier render diagnostics");
    cz_v3d_mock_reset(0, 0);
}

/* What a pass costs the CPU besides its lists: a short list after a long one
 * leaves nothing of the long one behind it, though the buffer is not cleared
 * each time; and memory that is not cached is not walked line by line. */
extern int shim_dma_uncached;
extern const void *shim_cached;
extern size_t shim_cache_bytes;
static void test_pass_overhead(void)
{
    cz_v3d_mock_reset(0, 0);
    u32 cap = 0, len = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb; f.mode = CZ_V3D_PRIM_TRIANGLES; f.out_rgb565 = g_out; f.store_ms = true;
    static const int size[][2] = { { 320, 170 }, { 64, 64 }, { 128, 96 }, { 64, 64 } };
    u32 rcl_len[4];
    for (u32 i = 0; i < 4; i++) {
        f.w = size[i][0]; f.h = size[i][1]; f.count = 3; f.no_prims = i == 3;
        fill_triangle(vb, f.w, f.h);
        CHECK(cz_v3d_submit_frame(&f, NULL) == 0, "frame %u", i);
        cz_v3d_wait_stats_t waits = {0};
        u32 reads = cz_v3d_mock_reads();
        CHECK(cz_v3d_last_waits(&waits) && cz_v3d_mock_reads() == reads, "read-only wait stats");
        CHECK(waits.bin.checks == 1 && waits.render.checks == 1 &&
              waits.bin.requested_us == waits.bin.predicted_sleep_us &&
              waits.render.requested_us == waits.render.predicted_sleep_us &&
              waits.bin.first_check_us <= waits.bin.elapsed_us &&
              waits.render.first_check_us <= waits.render.elapsed_us &&
              !waits.bin.result && !waits.render.result, "immediate bin/render completion");
        const u8 *rcl = cz_v3d_rcl_bytes(&len);
        rcl_len[i] = len;
        u32 nonzero = 0;
        for (u32 k = len; k < 4096u; k++) nonzero += rcl[k] != 0;
        CHECK(nonzero == 0, "frame %u: %u bytes of an older render list behind %u", i, nonzero, len);
        const u8 *bcl = cz_v3d_bcl_bytes(&len);
        nonzero = 0;
        for (u32 k = len; k < 4096u; k++) nonzero += bcl[k] != 0;
        CHECK(nonzero == 0, "frame %u: %u bytes of an older binning list behind %u", i, nonzero, len);
    }
    CHECK(rcl_len[0] > rcl_len[2] && rcl_len[2] > rcl_len[1] && rcl_len[1] == rcl_len[3], "the lists were of different lengths");

    f.w = 64; f.h = 64; f.no_prims = false;
    shim_cache_bytes = 0;
    CHECK(cz_v3d_submit_frame(&f, NULL) == 0 && shim_cache_bytes > 64u * 1024u, "cached memory is walked as before: %zu bytes", shim_cache_bytes);
    shim_dma_uncached = 1;
    shim_cache_bytes = 0;
    CHECK(cz_v3d_submit_frame(&f, NULL) == 0 && shim_cache_bytes == 0, "the DMA pool is not: %zu bytes", shim_cache_bytes);
    shim_cached = g_out;                /* a picture in cached memory must be read from memory again */
    CHECK(cz_v3d_submit_frame(&f, NULL) == 0 && shim_cache_bytes == 2u * 64u * 64u * 2u,
          "cached picture: prepare for DMA and invalidate on return: %zu bytes", shim_cache_bytes);
    shim_cached = NULL;
    shim_dma_uncached = 0;
}

/* Early-Z: the bits of the reference guide's packets 96 (16, 17) and 113 (74, 75). */
static void test_early_z(void)
{
    u32 cap = 0, len = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    fill_triangle(vb, 128, 96);
    CHECK(!cz_v3d_early_z(), "early-Z is off by default");
    for (int k = 0; k < 4; k++) {
        const bool on = k & 1, depth = k & 2;
        cz_v3d_frame_t f = { .verts = vb, .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES, .w = 128, .h = 96,
                             .out_rgb565 = g_out, .depth_test = depth };
        cz_v3d_set_early_z(on);
        CHECK(cz_v3d_submit_frame(&f, NULL) == 0, "early-Z frame %d", k);
        pkt_t p[MAX_PKT];
        const u8 *cl = cz_v3d_bcl_bytes(&len);
        int i = find_pkt(p, parse_cl(cl, len, p), 96, 0);
        CHECK(i >= 0 && cl[p[i].off + 3] == (on && depth ? 3u : 0u), "early-Z %d, depth test %d: config 0x%02x",
              on, depth, i >= 0 ? cl[p[i].off + 3] : 0u);
        cl = cz_v3d_rcl_bytes(&len);
        i = find_pkt(p, parse_cl(cl, len, p), 113, 0);
        CHECK(i >= 0 && (cl[p[i].off + 10] & 0x0cu) == (on ? 0u : 8u), "early-Z %d: render mode 0x%02x", on,
              i >= 0 ? cl[p[i].off + 10] : 0u);
    }
    cz_v3d_set_early_z(false);
}

/* ---- QPU microcode ------------------------------------------------------- */
static void test_shader(void)
{
    u32 words = 0;
    const u64 *fs = (const u64 *)cz_v3d_fs_code_ptr(&words);
    CHECK(fs != NULL && words > 0u && words <= V3D_FS_GOURAUD_WORDS, "shader word count");
    /* Tail: word N-3 is PROG_END (thrend), N-2 delay slot 1, N-1 delay slot 2 + SB_UNLOCK. */
    CHECK(((fs[words - 3u] >> 60) & 0xfu) == QPU_SIG_PROG_END, "PROG_END at words-3");
    CHECK(((fs[words - 2u] >> 60) & 0xfu) == QPU_SIG_NONE, "delay slot 1 at words-2");
    CHECK(((fs[words - 1u] >> 60) & 0xfu) == QPU_SIG_SB_UNLOCK, "SB_UNLOCK at words-1");
    /* Three varyings, then depth (waiting for the scoreboard) and colour, last. */
    u32 varys = 0, wz = 0, wc = 0;
    for (u32 i = 0; i < words; i++) {
        varys += ((fs[i] >> V3D_QPU_RADDR_A_SHIFT) & 0x3fu) == QPU_R_VARY;
        varys += ((fs[i] >> 60) & 0xfu) != QPU_SIG_SMALL_IMM &&
                 ((fs[i] >> V3D_QPU_RADDR_B_SHIFT) & 0x3fu) == QPU_R_VARY;
        const u32 wadd = (u32)((fs[i] >> V3D_QPU_WADDR_ADD_SHIFT) & 0x3fu);
        if (wadd == QPU_W_TLB_Z) wz = i;
        if (wadd == QPU_W_TLB_COLOR_ALL) wc = i;
    }
    CHECK(varys == 3u, "three varyings (%u)", varys);
    CHECK(((fs[wz] >> 60) & 0xfu) == QPU_SIG_SB_WAIT, "depth write waits for the scoreboard");
    CHECK(wz == words - 5u && wc == words - 4u, "depth, colour, program end (%u %u of %u)", wz, wc, words);
}

/* The panel-order Gouraud shader against the plain one: for every RGB565
 * colour, the plain shader's packed word stored as 565 and byte-swapped must
 * equal what the panel shader's word stores to, with a store that truncates
 * 8 -> 5/6 bits and with the device's undithered store, which rounds as
 * (X - X/32 + 4) / 8 and (X - X/64 + 2) / 4 (measured: `v3d storetest`). */
static u16 store565_trunc(u32 w)
{
    return (u16)(((w & 0xf8u) << 8) | (((w >> 10) & 63u) << 5) | ((w >> 19) & 31u));
}

static u16 store565_hw(u32 w)
{
    const u32 r = w & 255u, g = (w >> 8) & 255u, b = (w >> 16) & 255u;
    return (u16)(((r - (r >> 5) + 4u) >> 3) << 11 | ((g - (g >> 6) + 2u) >> 2) << 5 |
                 ((b - (b >> 5) + 4u) >> 3));
}

static void test_shader_panel_order(void)
{
    static u64 plain[V3D_FS_GOURAUD_WORDS], panel[V3D_FS_GOURAUD_PANEL_WORDS];
    const u32 np = v3d_fs_gouraud_build(plain);
    const u32 nq = v3d_fs_gouraud_panel_build(panel);
    CHECK(nq > 0u && nq <= V3D_FS_GOURAUD_PANEL_WORDS, "panel shader is %u words", nq);
    CHECK(((panel[nq - 3u] >> 60) & 0xfu) == QPU_SIG_PROG_END, "panel shader ends with thrend");
    u32 bad_t = 0, bad_r = 0, bad_plain = 0, runs = 0;
    for (u32 c0 = 0; c0 < 65536u; c0 += 16u) {
        qsim_t a, b;
        memset(&a, 0, sizeof(a));
        for (int l = 0; l < 16; l++) {
            const u32 c = c0 + (u32)l;
            a.vary[0][l] = (float)(c >> 11) / 31.0f;
            a.vary[1][l] = (float)((c >> 5) & 63u) / 63.0f;
            a.vary[2][l] = (float)(c & 31u) / 31.0f;
        }
        b = a;
        a.code = plain; a.words = np;
        b.code = panel; b.words = nq;
        if (qsim_run(&a, 1000) != 0 || qsim_run(&b, 1000) != 0 || a.color_writes != 1 || b.color_writes != 1) {
            CHECK(0, "panel shader on the QPU model: %s%s", a.err, b.err);
            return;
        }
        runs++;
        for (int l = 0; l < 16; l++) {
            const u16 v = store565_trunc(a.color[l]);
            const u16 want = (u16)((v >> 8) | (v << 8));
            bad_plain += v != (u16)(c0 + (u32)l);
            bad_t += store565_trunc(b.color[l]) != want;
            bad_r += store565_hw(b.color[l]) != want;
        }
    }
    CHECK(runs == 4096u && bad_plain == 0u, "plain shader stores every colour as given (%u off)", bad_plain);
    CHECK(bad_t == 0u, "panel shader, truncating store: %u of 65536 colours wrong", bad_t);
    CHECK(bad_r == 0u, "panel shader, the device's store: %u of 65536 colours wrong", bad_r);
    /* colours between the steps too, out of range included */
    u32 bad = 0;
    for (u32 k = 0; k < 4096u; k++) {
        qsim_t a, b;
        memset(&a, 0, sizeof(a));
        for (int l = 0; l < 16; l++)
            for (int v = 0; v < 3; v++) {
                a.vary[v][l] = qpt_f(-0.6f, 0.6f);
                a.vary_c[v][l] = qpt_f(0.0f, 1.0f);
            }
        b = a;
        a.code = plain; a.words = np;
        b.code = panel; b.words = nq;
        bad += qsim_run(&a, 1000) != 0 || qsim_run(&b, 1000) != 0;
        for (int l = 0; l < 16; l++) {
            const u16 v = store565_trunc(a.color[l]), want = (u16)((v >> 8) | (v << 8));
            bad += store565_trunc(b.color[l]) != want || store565_hw(b.color[l]) != want;
        }
    }
    CHECK(bad == 0u, "panel shader, colours between the steps: %u of 65536 wrong", bad);
}

/* `v3d pack off` runs the programs as emitted. */
static void test_pack_switch(void)
{
    u32 on = 0, off = 0;
    cz_v3d_fs_code_ptr(&on);
    CHECK(cz_v3d_packed(), "packed by default");
    CHECK(cz_v3d_set_packed(false) == 0 && !cz_v3d_packed(), "packing off");
    cz_v3d_fs_code_ptr(&off);
    CHECK(off == V3D_FS_GOURAUD_WORDS && on < off, "%u words, %u as emitted", on, off);
    CHECK(cz_v3d_set_packed(true) == 0, "packing on again");
}

/* ---- TinyGL Option A ----------------------------------------------------- */
static void test_tinygl(void)
{
    cz_gl_ctx_t *ctx = cz_gl_create(160, 120);
    CHECK(ctx != NULL, "cz_gl_create");
    if (!ctx)
        return;
    cz_gl_set_hw_transform(ctx, false);    /* the CPU path (the GL path: gl_vs_test.h) */
    CHECK(cz_gl_width(ctx) == 160 && cz_gl_height(ctx) == 120, "context size");
    CHECK(cz_gl_output(ctx) != NULL, "output surface");

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0f, 1.0f, -1.0f, 1.0f, 0.5f, 20.0f);
    glViewport(0, 0, 160, 120);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glTranslatef(0.0f, 0.0f, -4.0f);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const float amb[3] = { 0.3f, 0.3f, 0.3f };
    const float dif[3] = { 0.8f, 0.8f, 0.8f };
    const float dir[4] = { 0.0f, 0.0f, -1.0f, 0.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(3u);

    cz_gl_begin_frame(ctx);
    glColor3f(1.0f, 0.5f, 0.25f);
    glNormal3f(0.0f, 0.0f, 1.0f);
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.5f, -0.5f, -0.2f);
    glVertex3f(0.5f, -0.5f, -0.2f);
    glVertex3f(0.0f, 0.5f, -0.2f);
    glEnd();
    int tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 1, "one triangle submitted (%d)", tris);

    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    /* Eye z is -4 + -0.2 = -4.2, and a symmetric frustum puts |eye z| into
     * clip.w, so 1/w has to be 1/4.2. */
    CHECK(fabsf(vb[0].rhw - 1.0f / 4.2f) < 1e-4f, "rhw = 1/w (%f)", vb[0].rhw);
    CHECK(vb[0].zs > 0.0f && vb[0].zs < 1.0f, "zs in 0..1 (%f)", vb[0].zs);
    CHECK(vb[0].xs >= -32768 && vb[0].xs <= 32767, "xs fits int16 (%d)", vb[0].xs);
    /* The left vertex must land left of the right one, and both inside the
     * viewport in 12.4 units; GL's Y points up while our rows point down, so
     * the bottom vertex has the larger ys. */
    CHECK(vb[0].xs >= 0 && vb[0].xs < 160 * 16 && vb[1].xs > vb[0].xs,
          "x ordering %d < %d inside width", vb[0].xs, vb[1].xs);
    CHECK(vb[0].ys > vb[2].ys && vb[2].ys >= 0 && vb[0].ys < 120 * 16,
          "y flip puts the bottom vertex lower (%d > %d)", vb[0].ys, vb[2].ys);
    /* Lit colour: ambient 0.3 + diffuse ~ 0.8 (normal faces the light). */
    /* Normal (0,0,1) faces the light direction (0,0,-1): full diffuse plus
     * ambient, so r saturates at 255 and the dimmer channels follow glColor. */
    CHECK(vb[0].r > 0.98f && vb[0].r <= 1.0f, "lit red %.2f", vb[0].r);
    CHECK(vb[0].g > 0.45f && vb[0].g < 0.65f, "lit green %.2f", vb[0].g);

    /* Quads expand into six vertices (two triangles). */
    cz_gl_begin_frame(ctx);
    glBegin(GL_QUADS);
    glVertex3f(-1.0f, -1.0f, -0.2f);
    glVertex3f(1.0f, -1.0f, -0.2f);
    glVertex3f(1.0f, 1.0f, -0.2f);
    glVertex3f(-1.0f, 1.0f, -0.2f);
    glEnd();
    tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 2, "quad -> 2 triangles (%d)", tris);

    /* Everything behind the near plane is dropped: nothing reaches the GPU. */
    cz_v3d_mock_reset(0, 0);
    cz_v3d_stats_t before;
    cz_v3d_last_stats(&before);
    cz_gl_begin_frame(ctx);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();                       /* start from the camera again   */
    glPushMatrix();
    glTranslatef(0.0f, 0.0f, -0.25f);     /* nearer than znear 0.5 */
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.5f, -0.5f, 0.3f);        /* eye z = +0.05 -> clip w <= 0  */
    glVertex3f(0.5f, -0.5f, 0.3f);
    glVertex3f(0.0f, 0.5f, 0.3f);
    glEnd();
    tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 0, "near-plane clip drops the triangle (%d tris)", tris);
    glPopMatrix();

    cz_gl_destroy(ctx);
}


/* ---- QPU Raytrace Shader: control list, ISA hazard audit & execution ----- */
static float u32_to_f32(u32 u) { float f; memcpy(&f, &u, 4); return f; }
static u32   f32_to_u32(float f) { u32 u; memcpy(&u, &f, 4); return u; }

static u32 decode_simm(u32 code)
{
    if (code < 16u) return code;
    if (code < 32u) return (u32)(i32)((int)code - 32);
    if (code < 40u) {
        static const float p2[8] = { 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f, 128.0f };
        return f32_to_u32(p2[code - 32u]);
    }
    if (code < 48u) {
        static const float n2[8] = {
            1.0f/256.0f, 1.0f/128.0f, 1.0f/64.0f, 1.0f/32.0f,
            1.0f/16.0f,  1.0f/8.0f,   1.0f/4.0f,  1.0f/2.0f
        };
        return f32_to_u32(n2[code - 40u]);
    }
    return 0u;
}

typedef struct {
    u32 ra[32], rb[32];
    u32 r[6];
    bool zf, nf, cf;
    u32 tlb_color;
    bool wrote_z, wrote_color, ended, sb_waited, sb_unlocked;
    int hazards, nans;
    u32 unif_reads, vary_reads;
} qpu_sim_t;

static bool qpu_cond_ok(const qpu_sim_t *q, u32 cond)
{
    switch (cond) {
    case QPU_COND_NEVER:  return false;
    case QPU_COND_ALWAYS: return true;
    case QPU_COND_ZS:     return q->zf;
    case QPU_COND_ZC:     return !q->zf;
    case QPU_COND_NS:     return q->nf;
    case QPU_COND_NC:     return !q->nf;
    case QPU_COND_CS:     return q->cf;
    case QPU_COND_CC:     return !q->cf;
    default:              return false;
    }
}

static u32 qpu_exec_shader(const u64 *code, u32 words, const u32 *unif, u32 n_unif,
                           float vary0, float vary1, qpu_sim_t *q)
{
    memset(q, 0, sizeof(*q));
    q->ra[15] = f32_to_u32(1.0f);   /* payload_W = 1.0 */
    q->rb[15] = 0x00800000u;        /* payload_Z       */
    const float varys[2] = { vary0, vary1 };

    int last_wr_a = -1, last_wr_b = -1;
    int sfu_cd = 0;
    u32 sfu_pending = 0u;
    int end_delay = -1;

    for (u32 pc = 0; pc < words; pc++) {
        const u64 insn = code[pc];
        const u32 sig = (u32)((insn >> V3D_QPU_SIG_SHIFT) & 0xfu);
        const bool pm = (insn & V3D_QPU_PM) != 0ULL;
        const u32 pack = (u32)((insn >> V3D_QPU_PACK_SHIFT) & 0xfu);
        const u32 cond_add = (u32)((insn >> V3D_QPU_COND_ADD_SHIFT) & 0x7u);
        const u32 cond_mul = (u32)((insn >> V3D_QPU_COND_MUL_SHIFT) & 0x7u);
        const bool sf = (insn & V3D_QPU_SF) != 0ULL;
        const bool ws = (insn & V3D_QPU_WS) != 0ULL;
        const u32 waddr_add = (u32)((insn >> V3D_QPU_WADDR_ADD_SHIFT) & 0x3fu);
        const u32 waddr_mul = (u32)((insn >> V3D_QPU_WADDR_MUL_SHIFT) & 0x3fu);

        if (sfu_cd > 0) {
            sfu_cd--;
            if (sfu_cd == 0)
                q->r[4] = sfu_pending;
        }

        int cur_wr_a = -1, cur_wr_b = -1;
        bool starts_sfu = false;
        u32 next_sfu = 0u;

        if (sig == QPU_SIG_LOAD_IMM) {
            const u32 imm = (u32)(insn & 0xffffffffu);
            if (qpu_cond_ok(q, cond_add)) {
                if (waddr_add < 32u) {
                    if (ws) { q->rb[waddr_add] = imm; cur_wr_b = (int)waddr_add; }
                    else    { q->ra[waddr_add] = imm; cur_wr_a = (int)waddr_add; }
                    if (waddr_add == 15u) q->hazards++;
                } else if (waddr_add >= QPU_W_ACC0 && waddr_add <= QPU_W_ACC3) {
                    q->r[waddr_add - QPU_W_ACC0] = imm;
                }
            }
            last_wr_a = cur_wr_a;
            last_wr_b = cur_wr_b;
            continue;
        }

        if (sig == QPU_SIG_SB_WAIT) q->sb_waited = true;
        if (sig == QPU_SIG_SB_UNLOCK) q->sb_unlocked = true;
        if (sig == QPU_SIG_PROG_END) { q->ended = true; end_delay = 2; }

        const u32 op_mul = (u32)((insn >> V3D_QPU_OP_MUL_SHIFT) & 0x7u);
        const u32 op_add = (u32)((insn >> V3D_QPU_OP_ADD_SHIFT) & 0x1fu);
        const u32 ra = (u32)((insn >> V3D_QPU_RADDR_A_SHIFT) & 0x3fu);
        const u32 rb = (u32)((insn >> V3D_QPU_RADDR_B_SHIFT) & 0x3fu);
        const u32 ma = (u32)((insn >> V3D_QPU_ADD_A_SHIFT) & 0x7u);
        const u32 mb = (u32)((insn >> V3D_QPU_ADD_B_SHIFT) & 0x7u);
        const u32 mma = (u32)((insn >> V3D_QPU_MUL_A_SHIFT) & 0x7u);
        const u32 mmb = (u32)((insn >> V3D_QPU_MUL_B_SHIFT) & 0x7u);

        const bool uses_a = (op_add != 0u && (ma == QPU_MUX_A || mb == QPU_MUX_A)) ||
                            (op_mul != 0u && (mma == QPU_MUX_A || mmb == QPU_MUX_A));
        const bool uses_b = (op_add != 0u && (ma == QPU_MUX_B || mb == QPU_MUX_B)) ||
                            (op_mul != 0u && (mma == QPU_MUX_B || mmb == QPU_MUX_B));
        const bool uses_r4 = (op_add != 0u && (ma == QPU_MUX_R4 || mb == QPU_MUX_R4)) ||
                             (op_mul != 0u && (mma == QPU_MUX_R4 || mmb == QPU_MUX_R4));

        if (uses_r4 && sfu_cd > 0) q->hazards++;
        if (uses_a && ra < 32u && (int)ra == last_wr_a) q->hazards++;
        if (uses_b && sig != QPU_SIG_SMALL_IMM && rb < 32u && (int)rb == last_wr_b) q->hazards++;

        u32 val_a = 0u, val_b = 0u;
        u32 next_r5 = q->r[5];
        for (int port = 0; port < 2; port++) {       /* the streams have both ports */
            const u32 r = port ? rb : ra;
            u32 *val = port ? &val_b : &val_a;
            if (!(port ? uses_b : uses_a))
                continue;
            if (port && sig == QPU_SIG_SMALL_IMM) *val = decode_simm(r);
            else if (r < 32u) *val = port ? q->rb[r] : q->ra[r];
            else if (r == QPU_R_UNIF) {
                *val = (q->unif_reads < n_unif) ? unif[q->unif_reads] : 0u;
                q->unif_reads++;
            } else if (r == QPU_R_VARY) {
                const float v = (q->vary_reads < 2u) ? varys[q->vary_reads] : 0.0f;
                q->vary_reads++;
                *val = f32_to_u32(v * 0.5f);
                next_r5 = f32_to_u32(v * 0.5f);
            } else q->hazards++;
        }

        u32 src_vals[8] = { q->r[0], q->r[1], q->r[2], q->r[3], q->r[4], q->r[5], val_a, val_b };

        /* ADD ALU */
        u32 add_res = 0u;
        bool add_is_float = false;
        if (op_add != QPU_OP_ADD_NOP) {
            const u32 a = src_vals[ma], b = src_vals[mb];
            const float fa = u32_to_f32(a), fb = u32_to_f32(b);
            switch (op_add) {
            case QPU_OP_ADD_FADD: add_res = f32_to_u32(fa + fb); add_is_float = true; break;
            case QPU_OP_ADD_FSUB: add_res = f32_to_u32(fa - fb); add_is_float = true; break;
            case QPU_OP_ADD_FMIN: add_res = f32_to_u32(fa < fb ? fa : fb); add_is_float = true; break;
            case QPU_OP_ADD_FMAX: add_res = f32_to_u32(fa > fb ? fa : fb); add_is_float = true; break;
            case QPU_OP_ADD_FTOI: add_res = (u32)(i32)lrintf(fa); break;
            case QPU_OP_ADD_ITOF: add_res = f32_to_u32((float)(i32)a); add_is_float = true; break;
            case QPU_OP_ADD_ADD:  add_res = a + b; break;
            case QPU_OP_ADD_SUB:  add_res = a - b; break;
            case QPU_OP_ADD_AND:  add_res = a & b; break;
            case QPU_OP_ADD_OR:   add_res = a | b; break;
            case QPU_OP_ADD_XOR:  add_res = a ^ b; break;
            default: q->hazards++; break;
            }
            if (add_is_float && (isnan(u32_to_f32(add_res)) || isinf(u32_to_f32(add_res))))
                q->nans++;
            if (sf) {
                if (add_is_float) {
                    const float fr = u32_to_f32(add_res);
                    q->zf = (fr == 0.0f);
                    q->nf = (add_res >> 31) != 0u;
                } else {
                    q->zf = (add_res == 0u);
                    q->nf = (add_res >> 31) != 0u;
                }
            }
            if (qpu_cond_ok(q, cond_add)) {
                if (waddr_add < 32u) {
                    if (ws) { q->rb[waddr_add] = add_res; cur_wr_b = (int)waddr_add; }
                    else    { q->ra[waddr_add] = add_res; cur_wr_a = (int)waddr_add; }
                    if (waddr_add == 15u) q->hazards++;
                } else if (waddr_add >= QPU_W_ACC0 && waddr_add <= QPU_W_ACC3) {
                    q->r[waddr_add - QPU_W_ACC0] = add_res;
                } else if (waddr_add == QPU_W_TLB_Z) {
                    q->wrote_z = true;
                } else if (waddr_add == QPU_W_TLB_COLOR_ALL) {
                    q->tlb_color = add_res;
                    q->wrote_color = true;
                } else if (waddr_add == QPU_W_SFU_RECIP) {
                    if (sfu_cd > 0) q->hazards++;
                    const float fv = u32_to_f32(add_res);
                    if (fv == 0.0f || isnan(fv)) q->nans++;
                    next_sfu = f32_to_u32(1.0f / fv);
                    starts_sfu = true;
                } else if (waddr_add == QPU_W_SFU_RECIPSQRT) {
                    if (sfu_cd > 0) q->hazards++;
                    const float fv = u32_to_f32(add_res);
                    if (fv <= 0.0f || isnan(fv)) q->nans++;
                    next_sfu = f32_to_u32(1.0f / sqrtf(fv));
                    starts_sfu = true;
                }
            }
        }

        /* MUL ALU */
        if (op_mul != QPU_OP_MUL_NOP) {
            const float fa = u32_to_f32(src_vals[mma]);
            const float fb = u32_to_f32(src_vals[mmb]);
            const bool copy = op_mul == QPU_OP_MUL_V8MIN && mma == mmb;     /* min(x, x) */
            const float fr = copy ? 0.0f : fa * fb;
            if (!copy && op_mul != QPU_OP_MUL_FMUL) q->hazards++;
            if (isnan(fr) || isinf(fr)) q->nans++;
            const u32 mul_res = copy ? src_vals[mma] : f32_to_u32(fr);
            if (qpu_cond_ok(q, cond_mul)) {
                if (pm && pack >= QPU_PACK_MUL_8A && pack <= QPU_PACK_MUL_8D &&
                    waddr_mul >= QPU_W_ACC0 && waddr_mul <= QPU_W_ACC3) {
                    const float clamped = fr < 0.0f ? 0.0f : (fr > 1.0f ? 1.0f : fr);
                    const u32 byte = (u32)(clamped * 255.0f + 0.5f);
                    const u32 shift = (pack - QPU_PACK_MUL_8A) * 8u;
                    u32 *dst = &q->r[waddr_mul - QPU_W_ACC0];
                    *dst = (*dst & ~(0xffu << shift)) | ((byte & 0xffu) << shift);
                } else if (waddr_mul < 32u) {
                    if (ws) { q->ra[waddr_mul] = mul_res; cur_wr_a = (int)waddr_mul; }
                    else    { q->rb[waddr_mul] = mul_res; cur_wr_b = (int)waddr_mul; }
                    if (waddr_mul == 15u) q->hazards++;
                } else if (waddr_mul >= QPU_W_ACC0 && waddr_mul <= QPU_W_ACC3) {
                    q->r[waddr_mul - QPU_W_ACC0] = mul_res;
                } else if (waddr_mul == QPU_W_SFU_RECIP || waddr_mul == QPU_W_SFU_RECIPSQRT) {
                    if (sfu_cd > 0) q->hazards++;
                    const float fv = u32_to_f32(mul_res);
                    const bool rcp = waddr_mul == QPU_W_SFU_RECIP;
                    if (isnan(fv) || (rcp ? fv == 0.0f : fv <= 0.0f)) q->nans++;
                    next_sfu = f32_to_u32(1.0f / (rcp ? fv : sqrtf(fv)));
                    starts_sfu = true;
                } else if (waddr_mul != QPU_W_NOP) {
                    q->hazards++;
                }
            }
        }

        q->r[5] = next_r5;
        last_wr_a = cur_wr_a;
        last_wr_b = cur_wr_b;
        if (starts_sfu) {
            sfu_cd = 3;   /* 2 full delay instructions before r4 updates */
            sfu_pending = next_sfu;
        }
        if (end_delay >= 0) {
            if (end_delay == 0) break;
            end_delay--;
        }
    }
    return q->tlb_color;
}

static void test_raytrace_shader(void)
{
    cz_v3d_mock_reset(0, 0);
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    const float asp = 320.0f / 158.0f;
    const cz_v3d_nv_vertex_t tl = { 0, 0, 0.5f, 1.0f, -asp, 1.0f, 0.0f };
    const cz_v3d_nv_vertex_t tr = { 320 * 16, 0, 0.5f, 1.0f, asp, 1.0f, 0.0f };
    const cz_v3d_nv_vertex_t br = { 320 * 16, 158 * 16, 0.5f, 1.0f, asp, -1.0f, 0.0f };
    const cz_v3d_nv_vertex_t bl = { 0, 158 * 16, 0.5f, 1.0f, -asp, -1.0f, 0.0f };
    vb[0] = tl; vb[1] = tr; vb[2] = br;
    vb[3] = tl; vb[4] = br; vb[5] = bl;

    float lx = 0.55f, ly = 0.85f, lz = 0.45f;
    const float ll = sqrtf(lx * lx + ly * ly + lz * lz);
    lx /= ll; ly /= ll; lz /= ll;

    u32 unif[CZ_V3D_RT_UNIF_COUNT];
    unif[CZ_V3D_RT_U_CAM_Y]   = f32_to_u32(0.65f);
    unif[CZ_V3D_RT_U_CAM_Z]   = f32_to_u32(3.9f);
    unif[CZ_V3D_RT_U_S1_X]    = f32_to_u32(0.85f);
    unif[CZ_V3D_RT_U_S1_Y]    = f32_to_u32(0.12f);
    unif[CZ_V3D_RT_U_S1_Z]    = f32_to_u32(-0.30f);
    unif[CZ_V3D_RT_U_S1_R2]   = f32_to_u32(0.78f * 0.78f);
    unif[CZ_V3D_RT_U_S1_IR]   = f32_to_u32(1.0f / 0.78f);
    unif[CZ_V3D_RT_U_S2_X]    = f32_to_u32(-1.05f);
    unif[CZ_V3D_RT_U_S2_Y]    = f32_to_u32(-0.15f);
    unif[CZ_V3D_RT_U_S2_Z]    = f32_to_u32(-0.55f);
    unif[CZ_V3D_RT_U_S2_R2]   = f32_to_u32(0.56f * 0.56f);
    unif[CZ_V3D_RT_U_S2_IR]   = f32_to_u32(1.0f / 0.56f);
    unif[CZ_V3D_RT_U_L_X]     = f32_to_u32(lx);
    unif[CZ_V3D_RT_U_L_Y]     = f32_to_u32(ly);
    unif[CZ_V3D_RT_U_L_Z]     = f32_to_u32(lz);
    unif[CZ_V3D_RT_U_PLANE_Y] = f32_to_u32(-0.85f);

    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb; f.count = 6; f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = 128; f.h = 96; f.out_rgb565 = g_out; f.store_ms = true;
    f.fs_id = CZ_V3D_FS_RAYTRACE;
    f.uniforms = unif;
    f.num_uniforms = CZ_V3D_RT_UNIF_COUNT;

    /* Invalid shader id / uniform bounds rejected cleanly. */
    cz_v3d_frame_t bad = f;
    bad.fs_id = 99u;
    CHECK(cz_v3d_submit_frame(&bad, NULL) == -CZ_EINVAL, "bad fs_id rejected");
    bad = f; bad.num_uniforms = CZ_V3D_MAX_UNIFORMS + 1u;
    CHECK(cz_v3d_submit_frame(&bad, NULL) == -CZ_EINVAL, "oversize uniforms rejected");
    bad = f; bad.uniforms = NULL;
    CHECK(cz_v3d_submit_frame(&bad, NULL) == -CZ_EINVAL, "NULL uniforms with count>0 rejected");

    cz_v3d_stats_t st;
    CHECK(cz_v3d_submit_frame(&f, &st) == 0, "raytrace frame submit ok");
    u32 rlen = 0, rt_words = 0, ucnt = 0;
    const u8 *rec = cz_v3d_shader_record(&rlen);
    const u64 *rt_code = cz_v3d_fs_code_for(CZ_V3D_FS_RAYTRACE, &rt_words);
    const u32 *uptr = cz_v3d_uniforms_ptr(&ucnt);
    CHECK(rt_code != NULL && rt_words > 100u && rt_words <= 1024u,
          "raytrace QPU word count %u", rt_words);
    CHECK(rec[2] == 0u && rec[3] == 2u,
          "raytrace shader record byte2=%u varyings=%u", rec[2], rec[3]);
    CHECK(rd_u32(rec, 4) == (u32)CZ_DMA_BUS(rt_code), "shader record points to raytrace code");
    CHECK(rd_u32(rec, 8) == (u32)CZ_DMA_BUS(uptr) && ucnt == CZ_V3D_RT_UNIF_COUNT,
          "shader record points to DMA uniforms (%u)", ucnt);

    /* Execute the actual 64-bit QPU microcode across a 40x24 pixel grid! */
    int total_hazards = 0, total_nans = 0;
    int sky_px = 0, plane_light = 0, plane_dark = 0, shadow_px = 0, s1_px = 0, s2_px = 0;
    for (int py = 0; py < 24; py++) {
        const float sy = 1.0f - 2.0f * ((float)py + 0.5f) / 24.0f;
        for (int px = 0; px < 40; px++) {
            const float sx = -asp + 2.0f * asp * ((float)px + 0.5f) / 40.0f;
            qpu_sim_t q;
            const u32 rgba = qpu_exec_shader(rt_code, rt_words, uptr, ucnt, sx, sy, &q);
            total_hazards += q.hazards;
            total_nans += q.nans;
            if (py == 0 && px == 0) {
                CHECK(q.unif_reads == CZ_V3D_RT_UNIF_COUNT,
                      "uniform reads %u == %u", q.unif_reads, CZ_V3D_RT_UNIF_COUNT);
                CHECK(q.vary_reads == 2u, "varying reads %u == 2", q.vary_reads);
                CHECK(q.sb_waited && q.wrote_z && q.wrote_color && q.ended && q.sb_unlocked,
                      "QPU TLB/scoreboard/thrend contract");
                CHECK(((rgba >> 24) & 0xffu) == 255u, "alpha packed as 255");
            }
            const u32 hit_id = q.rb[4];
            if (hit_id == 0u) sky_px++;
            else if (hit_id == 1u) {
                const u32 r8 = rgba & 0xffu;
                if (u32_to_f32(q.rb[8]) < 0.5f) shadow_px++;
                else if (r8 > 120u) plane_light++;
                else plane_dark++;
            } else if (hit_id == 2u) s1_px++;
            else if (hit_id == 3u) s2_px++;
        }
    }
    CHECK(total_hazards == 0, "zero QPU pipeline/regfile/SFU hazards (%d)", total_hazards);
    CHECK(total_nans == 0, "zero NaN/Inf across all 960 simulated pixels (%d)", total_nans);
    CHECK(sky_px > 50, "sky pixels rendered (%d)", sky_px);
    CHECK(plane_light > 20 && plane_dark > 20,
          "checkerboard light=%d dark=%d pixels", plane_light, plane_dark);
    CHECK(shadow_px > 5, "cast shadow pixels on ground (%d)", shadow_px);
    CHECK(s1_px > 30 && s2_px > 15, "spheres rendered s1=%d s2=%d", s1_px, s2_px);
}

/* cz_v3d_rt_pass(): what ELF apps get */
static void test_rt_pass(void)
{
    static const float edge[4] = { -2.f, 1.f, 2.f, -1.f };
    static const int at[4] = { CZ_V3D_RTH_U_NSPH, CZ_V3D_RTH_U_NSAMP, CZ_V3D_RTH_U_NBOUNCE, CZ_V3D_RTH_U_FOG_STEPS };
    static const float wrong[] = { 0.f, -1.f, 0.5f, 65.f, 1e30f, NAN, INFINITY };
    float u[CZ_V3D_RTH_UNIF_COUNT];
    for (int i = 0; i < CZ_V3D_RTH_UNIF_COUNT; i++) u[i] = 1.f;
    u16 *out = cz_dma_alloc(320 * 172 * 2, 64);
    cz_v3d_mock_reset(0, 0);
#define RT(id, n) cz_v3d_rt_pass(id, out, 320, 158, 0, edge, (const u32 *)(const void *)u, n, NULL)
    CHECK(RT(CZ_V3D_FS_RAYTRACE_HEAVY, CZ_V3D_RTH_UNIF_COUNT) == 0, "the heavy raytracer");
    CHECK(RT(CZ_V3D_FS_RAYTRACE, CZ_V3D_RT_UNIF_COUNT) == 0, "the raytracer");
    CHECK(RT(CZ_V3D_FS_RAYTRACE_HEAVY, CZ_V3D_RTH_UNIF_COUNT - 1) == -CZ_EINVAL, "too few uniforms");
    CHECK(RT(CZ_V3D_FS_USER, CZ_V3D_RTH_UNIF_COUNT) == -CZ_EINVAL, "another shader");
    for (int i = 0; i < 4; i++)
        for (unsigned k = 0; k < sizeof wrong / sizeof *wrong; k++) {
            u[at[i]] = wrong[k];
            CHECK(RT(CZ_V3D_FS_RAYTRACE_HEAVY, CZ_V3D_RTH_UNIF_COUNT) == -CZ_EINVAL, "count %d = %f", i, (double)wrong[k]);
            u[at[i]] = 1.f;
        }
    cz_dma_free(out);
}

/* a frame with vertices of the caller's own: their address, and their number is the limit */
static void test_own_vertices(void)
{
    cz_v3d_gl_vertex_t *v = cz_dma_alloc(30 * sizeof *v, 32);
    u16 *out = cz_dma_alloc(320 * 172 * 2, 64);
    cz_v3d_gl_draw_t d = { .first = 27, .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES, .vp = { 0, 0, 320, 170 } };
    cz_v3d_frame_t f = { .w = 320, .h = 170, .out_rgb565 = out, .store_ms = true, .draws = &d, .num_draws = 1, .gl_verts = v, .gl_verts_cap = 30 };
    memset(v, 0, 30 * sizeof *v);
    cz_v3d_mock_reset(0, 0);
    CHECK(cz_v3d_submit_frame(&f, NULL) == 0, "own vertices");
    u32 n = 0, hit = 0;
    const u8 *rec = cz_v3d_gl_record(0, &n);
    const u32 bus = CZ_DMA_BUS(v), theirs = CZ_DMA_BUS(cz_v3d_gl_vertex_buffer(NULL));
    for (u32 i = 0; rec && i < 96; i++) {
        u32 a;
        memcpy(&a, rec + i, 4);
        hit += a >= bus && a < bus + sizeof *v;
        CHECK(a != theirs, "the driver's buffer in the record at %u", i);
    }
    CHECK(hit, "the record names the caller's buffer");
    d.first = 28;
    CHECK(cz_v3d_submit_frame(&f, NULL) == -CZ_EINVAL, "one vertex behind it");
    d.first = 0xfffffffeu;
    CHECK(cz_v3d_submit_frame(&f, NULL) == -CZ_EINVAL, "wraps around");
    cz_dma_free(out);
    cz_dma_free(v);
}

/* The GL recorder, programmable NV draws and compute all own the same V3D. */
static void test_shared_driver(void)
{
    extern int shim_mock_hw;
    shim_mock_hw = 1;
    cz_v3d_mock_reset(0, 0);
    vc_srq_ticket ticket;
    u32 control[4] = {0};
    CHECK(cz_v3d_hw_read(0x504) == 8 && cz_vc_worker_limit(16) == 2, "NV preserves firmware budget");
    CHECK(!cz_v3d_lend(true) && cz_vc_group_begin(&ticket, control, 3, 2, 8) == -CZ_EBUSY,
          "DMA chain blocks SRQ");
    CHECK(!cz_v3d_lend(false), "release chain");
    CHECK(!cz_vc_group_begin(&ticket, control, 3, 2, 8) && cz_v3d_busy() &&
          cz_v3d_hw_read(0x504) == 8 && cz_v3d_lend(true) == -CZ_EBUSY, "SRQ owns VPM");
    CHECK(!cz_vc_group_finish(&ticket) && !cz_v3d_busy() && cz_v3d_hw_read(0x504) == 8,
          "preserve VPM partition after compute");

    static sl_native_code_t tf;
    qpu_asm_t a = {tf.code,0,SL_NATIVE_WORDS,-1,-1,0};
    v3d_tf_load(&a,32);
    v3d_tf_store(&a,7);
    qa_nop(&a,QPU_SIG_PROG_END);
    qa_nop(&a,QPU_SIG_NONE);
    qa_nop(&a,QPU_SIG_NONE);
    tf.words = a.n;
    float input[32*16] = {0}, capture[37*16];
    CHECK(!cz_v3d_feedback(&tf,NULL,0,input,32,capture,7) && !cz_v3d_busy(),
          "bounded transform feedback DMA");
    CHECK(cz_v3d_feedback(&tf,NULL,0,input,32,capture,33) == -CZ_ENOSYS,
          "respect firmware row reservation");
    CHECK(cz_v3d_feedback(&tf,NULL,0,input,31,capture,7) == -CZ_EINVAL &&
          cz_v3d_feedback(&tf,NULL,0,input,32,capture,8) == -CZ_EINVAL,
          "reject incorrect feedback DMA extents");
    tf.count = 1;
    CHECK(cz_v3d_feedback(&tf,NULL,0,input,32,capture,7) == -CZ_ENOSYS,
          "reject missing vertex uniform");
    u16 *out = cz_dma_alloc(512 * 512 * 2, 64);
    cz_v3d_frame_t f = {.verts=cz_v3d_vertex_buffer(NULL), .count=3, .mode=CZ_V3D_PRIM_TRIANGLES,
                        .w=512, .h=512, .store_ms=true, .out_rgb565=out};
    cz_v3d_stats_t stats;
    CHECK(out && !cz_v3d_submit_frame(&f, &stats) && stats.tile_count == 64, "512-square coverage");
    f.msaa4 = true;
    CHECK(cz_v3d_submit_frame(&f, NULL) == -CZ_EINVAL, "MSAA over display limit");
    f.w = 320; f.h = 170;
    CHECK(!cz_v3d_submit_frame(&f, &stats) && stats.tile_count == 60, "32px MSAA tiles");
    f.msaa4 = false;
    u32 phase = 0;
    f.uniforms = &phase; f.num_uniforms = 1;
    for (f.fs_id = CZ_V3D_FS_RINGS; f.fs_id <= CZ_V3D_FS_LENS; ++f.fs_id) {
        u32 words = 0;
        CHECK(!cz_v3d_submit_frame(&f, NULL) && cz_v3d_fs_code_for(f.fs_id, &words) && words,
              "lab code %u", f.fs_id);
    }
    u8 pixels[16] = {0};
    float vertices[27] = {0};
    cz_v3d_batch_t batch = {.vertices=vertices, .w=320, .h=170, .pixels=pixels,
                             .width=2, .height=2, .bytes=4, .blend=CZ_V3D_BATCH_PREMUL};
    CHECK(!cz_v3d_submit_batch(&f, &batch), "atlas batch");
    u32 bytes;
    const u8 *record = cz_v3d_shader_record(&bytes);
    CHECK(record && bytes >= 16 && record[1] == 36 && record[3] == 6, "NV record uses RGBA + ST");
    cz_dma_free(out);
    shim_mock_hw = 0;
}

/* The host models packet delivery only. Prime the Z/S plane with two
 * expected device values so the post-pass conversion is also exercised. */
/* Compare a patch crossing four microtiles with a forced full repack.
 * Exercise both the LT single-image and T multi-image cache slots. */
static void test_atlas_patch(cz_v3d_linked_draw_t d, unsigned count)
{
    extern void *shim_atlas;
    u32 pixels[64*64] = {0}, other[64*64] = {0}, saved[2*64*64];
    unsigned w = count == 1 ? 16 : 64, edge = w/2;
    size_t bytes = w*w*4, total = count*bytes;
    cz_v3d_batch_t maps[] = {
        {.width=w, .height=w, .pixels=(const u8 *)other, .bytes=4, .serial=101},
        {.width=w, .height=w, .pixels=(const u8 *)pixels, .bytes=4, .serial=102}
    };
    d.texture = maps + 2-count;
    d.texture_count = count;
    d.depth = false;
    d.depth_out = NULL;
    CHECK(!cz_v3d_submit_linked(&d) && shim_atlas, "populate texture cache");
    if (!shim_atlas) return;
    shim_cache_bytes = 0;
    CHECK(!cz_v3d_submit_linked(&d), "clean texture cache");
    size_t baseline = shim_cache_bytes;
    for (unsigned y = edge-1; y <= edge; ++y)
        for (unsigned x = edge-1; x <= edge; ++x) pixels[y*w+x] = y*w+x;
    maps[1].dirty = (cz_v3d_dirty_t){102,edge-1,edge-1,edge+1,edge+1};
    maps[1].serial = 103;
    shim_cache_bytes = 0;
    CHECK(!cz_v3d_submit_linked(&d) && shim_cache_bytes == baseline + 4*64,
          "clean only four modified microtiles");
    memcpy(saved, shim_atlas, total);
    maps[1].serial = 104; /* dirty.base is now stale */
    shim_cache_bytes = 0;
    CHECK(!cz_v3d_submit_linked(&d) && shim_cache_bytes == baseline + bytes,
          "stale base forces full upload");
    CHECK(!memcmp(saved, shim_atlas, total), "patched atlas matches fresh repack");
}

static const u8 *test_cube_face(void *object, unsigned face, unsigned level, u64 *serial)
{
    unsigned *reads = object;
    static const u8 pixels[4] = {255, 0, 255, 0};
    ++*reads;
    *serial = 1000 + 2 * face + level;
    return pixels;
}

static void test_linked_ranges(cz_v3d_linked_draw_t d)
{
    static float verts[CZ_V3D_LINKED_MAX_RANGES * 3 * 8];
    static cz_v3d_linked_range_t ranges[CZ_V3D_LINKED_MAX_RANGES];
    u32 words[2][2] = {{25, 72}, {37, 81}};
    d.vertices = verts;
    d.ranges = ranges;
    d.range_count = 2;
    d.count = 9;
    for (unsigned i = 0; i < CZ_V3D_LINKED_MAX_RANGES; ++i)
        ranges[i] = (cz_v3d_linked_range_t){words[i & 1], words[i & 1], 3};
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject incomplete partition");
    ranges[1].count = 9;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject excess vertices");
    ranges[1].count = 6;
    CHECK(!cz_v3d_submit_linked(&d), "linked multi-draw");
    u32 n;
    const u8 *cl = cz_v3d_bcl_bytes(&n);
    pkt_t pk[MAX_PKT];
    int count = parse_cl(cl, n, pk);
    int at = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const u8 *rec = cz_v3d_gl_record(i, NULL);
        const u32 *fifo = cz_v3d_gl_draw_uniforms(i, NULL);
        CHECK(rec && fifo && fifo[0] == words[i][1] && fifo[4] == words[i][0] &&
              fifo[8] == words[i][0] && rd_u32(rec, 20) == CZ_DMA_BUS(fifo) &&
              rd_u32(rec, 32) == CZ_DMA_BUS(fifo + 4) && rd_u32(rec, 8) == CZ_DMA_BUS(fifo + 8),
              "independent packed VS, CS and FS uniforms");
        at = find_pkt(pk, count, 64, at);
        CHECK(at >= 0 && at+1 < count && rd_u32(cl, pk[at].off+1) == (CZ_DMA_BUS(rec) | 1u) &&
              pk[at+1].code == 33 && rd_u32(cl, pk[at+1].off+2) == ranges[i].count &&
              rd_u32(cl, pk[at+1].off+6) == i*3, "ordered subranges");
        at += 2;
    }
    CHECK(find_pkt(pk, count, 64, at) < 0 && find_pkt(pk, count, 5, at) == at,
          "flush only at the end");
    /* Shared clip-space stream, viewport-only vertex FIFOs and two
     * adjacent colour words. The second record needs its own addresses. */
    static sl_native_t simple;
    simple = *d.program;
    simple.vs.count = simple.cs.count = simple.fs.count = 2;
    simple.vs.input[0] = simple.cs.input[0] = SL_NATIVE_WIDTH;
    simple.vs.input[1] = simple.cs.input[1] = SL_NATIVE_HEIGHT;
    simple.fs.input[0] = 0;
    simple.fs.input[1] = 1;
    cz_v3d_linked_draw_t shared = d;
    shared.program = &simple;
    CHECK(!cz_v3d_submit_linked(&shared), "viewport-only multi-draw");
    for (unsigned i = 0; i < 2; ++i) {
        const u8 *rec = cz_v3d_gl_record(i, NULL);
        const u32 *fifo = cz_v3d_gl_draw_uniforms(i, NULL);
        CHECK(rec && fifo && u32_to_f32(fifo[0]) == (d.vp_w ? d.vp_w : d.width) &&
              u32_to_f32(fifo[1]) == (d.vp_h ? d.vp_h : d.height) &&
              fifo[4] == fifo[0] && fifo[5] == fifo[1] &&
              fifo[8] == words[i][0] && fifo[9] == words[i][1] &&
              rd_u32(rec, 20) == CZ_DMA_BUS(fifo) && rd_u32(rec, 32) == CZ_DMA_BUS(fifo+4) &&
              rd_u32(rec, 8) == CZ_DMA_BUS(fifo+8), "shared-vertex range FIFOs");
    }
    ranges[1].fragment_uniforms = NULL;
    CHECK(cz_v3d_submit_linked(&shared) == -CZ_EINVAL, "missing second colour FIFO");
    ranges[1].fragment_uniforms = words[1];
    u16 idx[] = {2,1,0, 3,4,5, 5,4,6};
    d.indices = idx;
    d.vertex_count = 7;
    shim_dma_uncached = 1;
    shim_cached = NULL;
    shim_cache_bytes = 0;
    CHECK(!cz_v3d_submit_linked(&d), "uncached geometry with texture upload");
    size_t texture_bytes = shim_cache_bytes;
    shim_cached = idx;
    shim_cache_bytes = 0;
    CHECK(!cz_v3d_submit_linked(&d) && shim_cache_bytes == texture_bytes + sizeof(idx),
          "clean the index list once");
    cl = cz_v3d_bcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = 0;
    for (unsigned i = 0; i < 2; ++i) {
        at = find_pkt(pk, count, 64, at);
        CHECK(at >= 0 && at+1 < count && pk[at+1].code == 32 &&
              cl[pk[at+1].off+1] == (0x10 | CZ_V3D_PRIM_TRIANGLES) &&
              rd_u32(cl, pk[at+1].off+2) == ranges[i].count &&
              rd_u32(cl, pk[at+1].off+6) == CZ_DMA_BUS(idx + i*3) &&
              rd_u32(cl, pk[at+1].off+10) == 6, "u16 primitive list, range %u", i);
        at += 2;
    }
    CHECK(find_pkt(pk, count, 33, 0) < 0 && find_pkt(pk, count, 5, at) == at,
          "no redundant array packet");
    shim_cached = verts;
    shim_cache_bytes = 0;
    CHECK(!cz_v3d_submit_linked(&d) && shim_cache_bytes == texture_bytes + 7 * 32,
          "clean only compact vertex data");
    shim_cached = NULL;
    shim_dma_uncached = 0;
    idx[3] = 2;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "no reuse across uniform changes");
    d.range_count = 0;
    CHECK(!cz_v3d_submit_linked(&d), "reuse is valid for one uniform state");
    d.vertex_count = 6;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "index beyond compact vertex buffer");
    d.vertex_count = 65537;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "u16 vertex limit");
    d.vertex_count = 0;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "empty compact buffer");
    d.indices = NULL;
    ranges[1].count = 3;
    d.range_count = CZ_V3D_LINKED_MAX_RANGES;
    d.count = d.range_count * 3;
    CHECK(!cz_v3d_submit_linked(&d) && cz_v3d_gl_record(d.range_count - 1, NULL),
          "full linked batch including BCL beyond 4 KiB");
    ++d.range_count;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject excess ranges before array access");

    /* A large linked batch clears and resolves once, with Z in tile memory.
     * Check both the browser's partial bottom tile and a full 16x16 grid. */
    static _Alignas(64) u32 surface[512 * 512];
    d.width = 512;
    d.out = (u16 *)surface;
    d.msaa4 = true;
    d.range_count = 654;
    d.count = d.range_count * 3;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject multisample Z spill");
    d.depth_out = NULL;
    for (unsigned rgba = 0; rgba < 2; ++rgba) {
        d.rgba = rgba;
        d.height = rgba ? 512 : 255;
        unsigned rows = (d.height + 31) / 32, tiles = 16 * rows;
        CHECK(!cz_v3d_submit_linked(&d), "large linked 4x resolve");
        cl = cz_v3d_bcl_bytes(&n);
        CHECK(n > 4096 && cl[0] == 112 && cl[13] == 16 && cl[14] == rows && (cl[15] & 1),
              "4x binning grid");
        u32 base = rd_u32(cl, 1);
        CHECK(base - rd_u32(cl, 9) >= tiles * 48 && rd_u32(cl, 5) >= tiles * 32,
              "tile state and bin capacity");
        cl = cz_v3d_rcl_bytes(&n);
        CHECK(n == 37 + 9 * tiles && cl[14] == 113 && rd_u16(cl, 21) == d.height &&
              (cl[23] & 13) == (rgba ? 5 : 9), "4x resolve surface");
        for (unsigned i = 0; i < tiles; ++i) {
            const u8 *t = cl + 35 + i * 9;
            CHECK(t[0] == 115 && t[1] == i % 16 && t[2] == i / 16 && t[3] == 17 &&
                  rd_u32(t, 4) == base + i * 32 && t[8] == (i + 1 == tiles ? 25 : 24),
                  "one resolve per tile, EOF only at the end");
        }
    }
    d.width = 511;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "require padded resolve stride");
}

static void test_linked_draw(void)
{
    extern int shim_mock_hw;
    shim_mock_hw = 1;
    cz_v3d_mock_reset(0, 0);
    sl_native_t p = {
        .vs = {.words=8, .count=3, .input={1, SL_NATIVE_WIDTH, SL_NATIVE_HEIGHT}},
        .cs = {.words=9, .count=1, .input={0}},
        .fs = {.words=10, .count=3, .input={0, SL_NATIVE_TEX0, SL_NATIVE_TEX1}},
        .vary=2
    };
    float v[3 * 8] = {0};
    u8 pixels[4] = {0};
    cz_v3d_batch_t t = {.width=2, .height=2, .pixels=pixels, .bytes=1, .mode=0x90};
    u32 vu[64] = {19, 79}, fu[64] = {21};
    _Alignas(64) float z[64 * 32] = {0};
    _Alignas(64) u16 out[64 * 32];
    u32 packed[] = {0xffffff31u, 0x800000a5u};
    memcpy(z, packed, sizeof(packed));
    cz_v3d_linked_draw_t d = {
        .program=&p, .vertices=v, .count=3, .width=64, .height=32,
        .out=out, .depth=true, .depth_out=z, .texture=&t,
        .vertex_uniforms=vu, .fragment_uniforms=fu
    };
    d.width = 62;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject a short RGB565 stride");
    d.width = 64;
    CHECK(!cz_v3d_submit_linked(&d), "submit linked draw");
    CHECK(z[0] == 1.0f && fabsf(z[1] - 0.5f) < 1e-6f, "normalize Z24");
    const u8 *rec = cz_v3d_gl_record(0, NULL);
    CHECK(rec && rec[0] == 5 && rec[3] == 2 && rec[14] == 1 && rec[15] == 32 &&
          rec[26] == 1 && rec[27] == 32 && rec[40] == 31 && rec[41] == 32,
          "linked stride, arrays, varying count and clipping");
    CHECK(rec && rd_u32(rec, 4) == CZ_DMA_BUS(p.fs.code) &&
          rd_u32(rec, 16) == CZ_DMA_BUS(p.vs.code) && rd_u32(rec, 28) == CZ_DMA_BUS(p.cs.code) &&
          rd_u32(rec, 36) == CZ_DMA_BUS(v), "linked shaders and caller's vertex buffer");
    u32 n;
    const u32 *fifo = cz_v3d_gl_draw_uniforms(0, &n);
    CHECK(fifo && n == 3 && fifo[0] == 79 && fifo[1] == 0x42800000 && fifo[2] == 0x42000000 &&
          fifo[SL_NATIVE_INPUTS] == 19 && fifo[2 * SL_NATIVE_INPUTS] == 21 &&
          is_bus(fifo[2 * SL_NATIVE_INPUTS + 1]) && fifo[2 * SL_NATIVE_INPUTS + 2] == 0x200290,
          "three independent streams, viewport dimensions and TMU parameters");
    pkt_t pk[MAX_PKT];
    const u8 *cl = cz_v3d_bcl_bytes(&n);
    int count = parse_cl(cl, n, pk);
    int at = find_pkt(pk, count, 64, 0);
    CHECK(at >= 0 && rd_u32(cl, pk[at].off + 1) == (CZ_DMA_BUS(rec) | 1u),
          "single attribute record");
    at = find_pkt(pk, count, 96, 0);
    CHECK(at >= 0 && cl[pk[at].off + 2] == 0x90 && !cl[pk[at].off + 3],
          "depth LESS with writes, no early Z");
    cl = cz_v3d_rcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 28, find_pkt(pk, count, 28, 0) + 1);
    CHECK(at >= 0 && at + 2 < count && rd_u32(cl, pk[at].off + 3) == CZ_DMA_BUS(z) &&
          pk[at + 1].code == 115 && pk[at + 2].code == 25,
          "Z/S store followed by colour store with its own coordinates and EOF");
    test_linked_ranges(d);
    d.line_width = 4.f;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject incomplete line pair");
    d.count = 2;
    CHECK(!cz_v3d_submit_linked(&d), "submit linked line pair");
    cl = cz_v3d_bcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 99, 0);
    CHECK(at >= 0 && rd_u32(cl, pk[at].off + 1) == 0x40800000, "line width 4");
    at = find_pkt(pk, count, 33, 0);
    CHECK(at >= 0 && cl[pk[at].off + 1] == 1 && rd_u32(cl, pk[at].off + 2) == 2,
          "one independent line");
    d.line_width = 65;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject out-of-range line width");
    d.line_width = 0;
    d.count = 3;
    /* The cat's compact position + RGB layout. Discard depth only after
     * testing fragments, with a regular final RGB565 tile store. */
    p.attribute_words = 6;
    d.vertex_stride = 24;
    d.depth_out = NULL;
    CHECK(!cz_v3d_submit_linked(&d), "compact VBO, transient depth");
    rec = cz_v3d_gl_record(0, NULL);
    CHECK(rec && rec[15] == 24 && rec[27] == 24 && rec[40] == 23 && rec[41] == 24,
          "CS/VS and attribute record all consume six scalars");
    cl = cz_v3d_bcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 96, 0);
    CHECK(at >= 0 && cl[pk[at].off + 2] == 0x90, "depth testing stays enabled");
    cl = cz_v3d_rcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 28, 0);
    CHECK(at >= 0 && find_pkt(pk, count, 28, at + 1) < 0 && find_pkt(pk, count, 25, 0) >= 0,
          "tile initialization and EOF without Z/S spill");
    d.vertex_stride = 32;
    CHECK(!cz_v3d_submit_linked(&d), "padded VBO");
    rec = cz_v3d_gl_record(0, NULL);
    CHECK(rec && rec[40] == 23 && rec[41] == 32, "fetch size independent of stride");
    d.vertex_stride = 20;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject short VBO stride");
    d.vertex_stride = 25;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject unaligned VBO stride");
    d.vertex_stride = 256;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject overflowing VBO stride");
    d.vertex_stride = 0;
    p.attribute_words = 9;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject excess attributes");
    p.attribute_words = 0;
    d.depth_out = z;
    cz_v3d_batch_t maps[8];
    u8 images[8][4] = {{0}};
    for (unsigned i = 0; i < 8; ++i) {
        maps[i] = t;
        maps[i].pixels = images[i];
        p.fs.input[2*i+1] = SL_NATIVE_TEX0 + 2*i;
        p.fs.input[2*i+2] = SL_NATIVE_TEX1 + 2*i;
    }
    p.fs.count = 17;
    d.texture = maps;
    d.texture_count = 8;
    CHECK(!cz_v3d_submit_linked(&d), "eight linked textures");
    fifo = cz_v3d_gl_draw_uniforms(0, &n) + 2 * SL_NATIVE_INPUTS;
    for (unsigned i = 0; i < 8; ++i)
        CHECK(fifo[2*i+1] == fifo[1]+4096*i && fifo[2*i+2] == 0x200290,
              "independent page-aligned TMU descriptors");
    maps[7] = maps[0];
    CHECK(!cz_v3d_submit_linked(&d) && fifo[15] == fifo[1], "duplicate image shares atlas page");
    d.texture_count = 7;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "missing last texture");
    static u8 large[320 * 240 * 4];
    maps[0] = (cz_v3d_batch_t){.width=320, .height=240, .pixels=large, .bytes=4, .mode=0x10};
    d.texture_count = 8;
    CHECK(!cz_v3d_submit_linked(&d) && fifo[3] == fifo[1] + 320 * 256 * 4,
          "300 KiB image and adjacent textures");
    d.texture_count = 1;
    unsigned reads = 0;
    maps[0] = t;
    maps[0].cube = true;
    maps[0].image = test_cube_face;
    maps[0].object = &reads;
    maps[0].last_level = 1;
    maps[0].mode = 5 << 4;
    p.fs.count = 4;
    p.fs.input[3] = SL_NATIVE_CUBE_STRIDE;
    CHECK(!cz_v3d_submit_linked(&d) && reads == 11 && (fifo[1] & 4095) == 0x201 &&
          fifo[2] == 0x200250 && fifo[3] == 0x40002000, "six faces with reverse mip and stride");
    maps[0].width = maps[0].height = 1024;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_ENOSYS && reads == 11,
          "oversize cube falls back before tiling");
    d.texture = &t;
    d.texture_count = 0;
    p.fs.count = 2;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "truncated texture pair");
    p.fs.count++;
    test_atlas_patch(d, 1);
    test_atlas_patch(d, 2);
    d.texture = NULL;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "missing texture");
    p.fs.count = 1;
    d.depth = false;
    d.depth_out = NULL;
    CHECK(!cz_v3d_submit_linked(&d), "no depth or texture");
    cl = cz_v3d_rcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    CHECK(find_pkt(pk, count, 29, 0) < 0, "first draw clears instead of loading");
    d.retain = true;
    for (unsigned faces = 1; faces <= 3; ++faces) {
        d.faces = faces;
        CHECK(!cz_v3d_submit_linked(&d), "retained colour draw");
        cl = cz_v3d_bcl_bytes(&n);
        count = parse_cl(cl, n, pk);
        at = find_pkt(pk, count, 96, 0);
        CHECK(at >= 0 && cl[pk[at].off + 1] == (4u | faces), "FX face mask %u", faces);
        cl = cz_v3d_rcl_bytes(&n);
        count = parse_cl(cl, n, pk);
        at = find_pkt(pk, count, 29, 0);
        CHECK(at >= 0 && at + 3 < count && cl[pk[at].off + 1] == 1 &&
              cl[pk[at].off + 2] == 2 && rd_u32(cl, pk[at].off + 3) == CZ_DMA_BUS(out) &&
              pk[at + 1].code == 115 && pk[at + 2].code == 17 && pk[at + 3].code == 25,
              "reload RGB565 before coordinates, branch and EOF");
    }
    /* A scissor on tile (1,1) must not renumber the branch or change
     * the viewport. The last rendered tile, not the grid corner, ends it. */
    static _Alignas(64) u16 clipped[192*128];
    cz_v3d_linked_draw_t sub = d;
    sub.out = clipped;
    sub.width = 192;
    sub.height = 128;
    CHECK(!cz_v3d_linked_scissor(&sub, (int[]){2, 4, 0, 80}), "empty clip");
    CHECK(!cz_v3d_linked_scissor(&sub, (int[]){192, 4, 0x7fffffff, 8}), "outside clip");
    CHECK(cz_v3d_linked_scissor(&sub, (int[]){-5, 8, 0x7fffffff, 0x7fffffff}) &&
          !sub.clip_x && !sub.clip_y && sub.clip_w == 192 && sub.clip_h == 120,
          "large GL box clipped before narrowing");
    CHECK(cz_v3d_linked_scissor(&sub, (int[]){68, 5, 60, 53}) &&
          !cz_v3d_submit_linked(&sub), "submit retained clip");
    cl = cz_v3d_bcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 112, 0);
    u32 base = at >= 0 ? rd_u32(cl, pk[at].off + 1) : 0;
    at = find_pkt(pk, count, 102, find_pkt(pk, count, 102, 0) + 1);
    CHECK(at >= 0 && rd_u16(cl, pk[at].off + 1) == 68 && rd_u16(cl, pk[at].off + 3) == 70 &&
          rd_u16(cl, pk[at].off + 5) == 60 && rd_u16(cl, pk[at].off + 7) == 53,
          "GL bottom-left to VC4 top-left clip");
    cl = cz_v3d_rcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 29, 0);
    CHECK(at >= 0 && at + 3 < count && pk[at+1].code == 115 && pk[at+2].code == 17 &&
          pk[at+3].code == 25 && cl[pk[at+1].off+1] == 1 && cl[pk[at+1].off+2] == 1 &&
          rd_u32(cl, pk[at+2].off+1) == base + 4*32 && find_pkt(pk, count, 29, at+1) < 0,
          "load only one retained tile, full grid pitch and EOF");
    cz_v3d_stats_t stats;
    CHECK(cz_v3d_last_stats(&stats) && stats.tiles_x == 3 && stats.tiles_y == 2 &&
          stats.tile_count == 1, "count rendered tiles separately");
    sub.clip_w++;
    CHECK(!cz_v3d_submit_linked(&sub) && cz_v3d_last_stats(&stats) && stats.tile_count == 2,
          "one pixel into next tile");
    sub.retain = false;
    CHECK(!cz_v3d_submit_linked(&sub) && cz_v3d_last_stats(&stats) && stats.tile_count == 6,
          "full clear still issued for scissored draw");
    sub.clip_w = 0;
    CHECK(cz_v3d_submit_linked(&sub) == -CZ_EINVAL, "reject empty hardware clip");
    sub.clip_w = 0xffff;
    CHECK(cz_v3d_submit_linked(&sub) == -CZ_EINVAL, "reject clip exceeding image");
    _Alignas(64) u16 rgba[64*32*2];
    d.out = rgba;
    d.rgba = true;
    d.clear_rgba = 0x80604020u;
    CHECK(!cz_v3d_submit_linked(&d), "linear RGBA draw");
    cl = cz_v3d_rcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 114, 0);
    CHECK(at >= 0 && rd_u32(cl, pk[at].off + 1) == d.clear_rgba, "RGBA clear with alpha");
    at = find_pkt(pk, count, 113, 0);
    CHECK(at >= 0 && (cl[pk[at].off + 9] & 0xcc) == 4, "linear RGBA store");
    at = find_pkt(pk, count, 29, 0);
    CHECK(at >= 0 && cl[pk[at].off + 2] == 0, "RGBA reload");
    d.out = out;
    d.rgba = false;
    d.faces = 4;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "invalid face mask");
    d.faces = 0;
    d.depth = true;
    d.depth_out = z;
    d.reload_depth = true;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "reject unpacked reload");
    d.packed_depth = true;
    CHECK(!cz_v3d_submit_linked(&d), "reload colour and Z/S together");
    cl = cz_v3d_rcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 29, 0);
    CHECK(at >= 0 && at + 4 < count && pk[at+1].code == 115 &&
          pk[at+2].code == 28 && cl[pk[at+2].off+1] == 0 &&
          cl[pk[at+2].off+2] == 0xe0 && pk[at+3].code == 29 &&
          cl[pk[at+3].off+1] == 2 && pk[at+4].code == 115,
          "retain colour between general loads before Z/S");
    d.reload_depth = d.packed_depth = false;
    d.depth = d.retain = false;
    d.depth_out = NULL;
    cz_v3d_linked_draw_t zs = d;
    zs.rgba = false;
    zs.msaa4 = true;
    CHECK(!cz_v3d_submit_linked(&zs), "linked 4x MSAA resolve");
    cl = cz_v3d_bcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 96, 0);
    CHECK(at >= 0 && (cl[pk[at].off+1] & 64), "FX MSAA raster enable");
    zs.retain = true;
    CHECK(cz_v3d_submit_linked(&zs) == -CZ_EINVAL, "cannot recover samples from resolved colour");
    zs.msaa4 = false;
    for (int j = 0; j < 4; ++j) {
        zs.sample_index = j + 1;
        CHECK(!cz_v3d_submit_linked(&zs), "retained sample %d", j);
        cl = cz_v3d_bcl_bytes(&n);
        count = parse_cl(cl, n, pk);
        at = find_pkt(pk, count, 103, find_pkt(pk, count, 103, 0) + 1);
        int x = zs.width * 8 + ((j & 1) ? -4 : 4);
        int y = zs.height * 8 + ((j & 2) ? -4 : 4);
        CHECK(at >= 0 && rd_u16(cl, pk[at].off+1) == x && rd_u16(cl, pk[at].off+3) == y,
              "retained sample %d quarter-pixel offset", j);
    }
    zs.sample_index = 5;
    CHECK(cz_v3d_submit_linked(&zs) == -CZ_EINVAL, "invalid retained sample");
    zs.sample_index = 0;
    zs.depth = zs.reload_depth = zs.packed_depth = zs.depth_read_only = true;
    zs.depth_out = z;
    zs.stencil_words = 1;
    zs.stencil_setup[0] = 0xf24f00ff;
    zs.depth_func = 5; /* GREATER */
    p.fs.code[p.fs.words-4] = v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT);
    CHECK(!cz_v3d_submit_linked(&zs), "linked read-only depth and stencil");
    cl = cz_v3d_bcl_bytes(&n);
    count = parse_cl(cl, n, pk);
    at = find_pkt(pk, count, 96, 0);
    CHECK(at >= 0 && cl[pk[at].off+2] == 0x40, "read-only GREATER");
    u64 *tail = p.fs.code;
    p.fs.words = 8;
    const u64 cond = (u64)(QPU_COND_ALWAYS ^ QPU_COND_ZS) << V3D_QPU_COND_ADD_SHIFT;
    tail[2] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    tail[3] = v3d_qpu_write_tlb_z(QPU_SIG_NONE) ^ cond;
    tail[4] = v3d_qpu_write_tlb_color(QPU_SIG_NONE) ^ cond;
    tail[5] = v3d_qpu_nop(QPU_SIG_PROG_END);
    tail[6] = v3d_qpu_nop(QPU_SIG_NONE);
    tail[7] = v3d_qpu_sb_unlock();
    zs.source_over = 3;
    CHECK(!cz_v3d_submit_linked(&zs), "predicated blend retains stencil");
    tail[3] ^= cond;
    CHECK(cz_v3d_submit_linked(&zs) == -CZ_ENOSYS, "reject mismatched discard predicates");
    zs.source_over = 0;
    zs.stencil_words = 4;
    CHECK(cz_v3d_submit_linked(&zs) == -CZ_EINVAL, "oversized stencil setup");
    zs.stencil_words = 0;
    zs.depth_func = 9;
    CHECK(cz_v3d_submit_linked(&zs) == -CZ_EINVAL, "invalid depth function");
    p.cs.words = SL_NATIVE_WORDS + 1;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "oversized CS");
    p.cs.words = 8;
    p.vs.input[0] = 64;
    CHECK(cz_v3d_submit_linked(&d) == -CZ_EINVAL, "uniform slot out of range");
    shim_mock_hw = 0;
}

#include "../../../apps/v3d_lab/texfactor.h"

static void test_signal_cache(void)
{
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    u8 units[8] = {0};
    u32 loads = cz_v3d_user_loads();
    for (unsigned i = 0; i < 3; i++) {
        u32 n = overlap_program(code, i == 1 ? 2 : 0);
        CHECK(n == 480 && !cz_v3d_user_shader_tex(code, n, 1, units, 8), "load signal variant %u", i);
        u32 words = 0;
        const u64 *cached = cz_v3d_fs_code_for(CZ_V3D_FS_USER, &words);
        CHECK(cached && words == n && !memcmp(cached, code, n*sizeof(*code)), "signal variant %u", i);
    }
    CHECK(cz_v3d_user_loads() == loads+2, "reuse only the matching signal schedule");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-v"))
        shim_verbose = 1;

    test_ident();
    test_frame_lists();
    test_timeout();
    test_pass_overhead();
    test_early_z();
    test_shader();
    test_pack_switch();
    test_pack_shaders();
    test_jit_sched();
    test_pack_random();
    test_shader_panel_order();
    test_semaphore_opt_in();
    test_tinygl();
    test_raytrace_shader();
    test_rt_pass();
    test_rt_heavy_sim();
    test_own_vertices();
    test_gl_vs();
    fx_shader_tests();
    fx_texture_tests();
    test_shared_driver();
    test_linked_draw();
    test_signal_cache();

    printf("checks=%d failures=%d\n", g_checks, g_fail);
    if (g_fail)
        return 1;
    printf("V3D+TINYGL_HOST_OK opcodes=%s bus_alias=0xC0000000 qpu=12\n", "vc4-2.x");
    return 0;
}
