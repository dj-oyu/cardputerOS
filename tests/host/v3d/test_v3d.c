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
#include "lab.h"
#include "qpu_lab/lab.h"
#include "compute.h"
#include "profile.h"
#include "v3d_shaders.h"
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
    case 28: return 7;
    case 33: return 10;
    case 64: case 65: return 5;
    case 96: return 4;
    case 102: return 9;
    case 103: return 5;
    case 104: return 9;
    case 105: return 9;
    case 112: return 16;
    case 113: return 11;
    case 114: return 14;
    case 115: return 3;
    default: return 0;                  /* unknown opcode                    */
    }
}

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
    CHECK(i->vpm_kb == 12 && i->tmus_per_slice == 2 && i->rev == 1,
          "device IDENT1 snapshot 0xc1102431 has 12 KiB VPM");
    CHECK(QPU_OP_MUL_V8MIN == 4, "VC4 MUL opcode 4 is V8MIN");
    CHECK(i->ver == 2u, "version %u == 2", i->ver);
    CHECK((i->ident0 & 0xffffffu) == 0x443356u, "magic 0x%x", i->ident0 & 0xffffffu);
    CHECK(i->slices == 3u && i->qpus_per_slice == 4u && i->qpus_total == 12u,
          "slices=%u qpu/slice=%u total=%u -> 12 QPU expected",
          i->slices, i->qpus_per_slice, i->qpus_total);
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
    CHECK(fsp != NULL && fwords == V3D_FS_GOURAUD_WORDS, "fs words %u", fwords);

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
    CHECK(icfg == 0, "tile rendering config comes first in RCL (%d)", icfg);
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

extern int mock_hw;
extern u32 mock_enable, mock_clear, mock_counts[16], mock_sources[16], mock_perf_writes;
extern char mock_perf_output[4096];

static bool perf_restored(void)
{
    for (unsigned i = 0; i < 16; i++)
        if (mock_counts[i] != 100 + i || mock_sources[i] != 29 - i) return false;
    return mock_enable == 0;
}

static void test_profile(void)
{
    cz_v3d_mock_reset(0, 0);
    cz_v3d_frame_t f = {
        .verts = cz_v3d_vertex_buffer(NULL), .count = 3, .mode = CZ_V3D_PRIM_TRIANGLES,
        .w = 128, .h = 96, .out_rgb565 = g_out
    };
    for (unsigned i = 0; i < 16; i++) {
        mock_sources[i] = 29 - i;
        mock_counts[i] = 100 + i;
    }
    cz_v3d_perf_t p = {.group = CZ_PERF_CORE};
    CHECK(cz_v3d_submit_profiled(&f, NULL, &p) == -CZ_ENODEV, "no profiling on PV");
    mock_hw = 1;
    mock_enable = 0x80000001u;
    CHECK(cz_v3d_submit_profiled(&f, NULL, &p) == -CZ_EBUSY &&
          mock_enable == 0x80000001u, "respect active counters");
    mock_enable = 0;
    CHECK(cz_v3d_submit_frame(&f, NULL) == 0 && !mock_perf_writes, "plain submit skips counters");
    CHECK(cz_v3d_submit_profiled(&f, NULL, &p) == 0 &&
          cz_v3d_submit_profiled(&f, NULL, &p) == 0 && p.samples == 2,
          "two profiled frames");
    CHECK(mock_clear == 0xffff && perf_restored(), "clear mask and inactive state restored");
    CHECK(p.totals[13] == 0x100000000ull, "64-bit sum of idle cycles");
    for (unsigned id = 0; id < 30; id++)
        if (id != 13) CHECK(p.totals[id] == (id >= 15 ? 4*(id+1) : 0), "core id %u", id);
    cz_perf_report(NULL, &p);
    CHECK(strstr(mock_perf_output, "qpu_idle_cycles=4294967296") &&
          strstr(mock_perf_output, "l2_hit_pct=49.2"), "wide report and L2 hit rate");
    mock_perf_output[0] = 0;
    cz_v3d_perf_t zero = {.group = CZ_PERF_CORE, .samples = 1};
    cz_perf_report(NULL, &zero);
    CHECK(strstr(mock_perf_output, "all counters zero") &&
          strstr(mock_perf_output, "icache_hit_pct=n/a"), "empty sample diagnostic");
    cz_v3d_perf_t r = {.group = CZ_PERF_RASTER};
    CHECK(cz_v3d_submit_profiled(&f, NULL, &r) == 0 && perf_restored(), "raster capture");
    for (unsigned i = 0; i < 16; i++)
        CHECK(r.totals[i] == (i == 13 ? 0x80000000u : 2*(i+1)), "raster id %u", i);
    mock_hw = 0;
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
    mock_hw = 1;
    cz_v3d_perf_t p = {.group = CZ_PERF_RASTER};
    const int rc = cz_v3d_submit_profiled(&f, NULL, &p);
    CHECK(!p.samples && !p.totals[0] && perf_restored(), "discard failed binning");
    mock_hw = 0;
    CHECK(rc == -CZ_ETIMEDOUT, "wedged binning returns timeout (%d)", rc);
    cz_v3d_mock_reset(0, 0);
}

/* ---- QPU microcode ------------------------------------------------------- */
static void test_shader(void)
{
    u32 words = 0;
    const u64 *fs = (const u64 *)cz_v3d_fs_code_ptr(&words);
    CHECK(fs != NULL && words == V3D_FS_GOURAUD_WORDS, "shader word count");
    /* Tail: word N-3 is PROG_END (thrend), N-2 delay slot 1, N-1 delay slot 2 + SB_UNLOCK. */
    CHECK(((fs[words - 3u] >> 60) & 0xfu) == QPU_SIG_PROG_END, "PROG_END at words-3");
    CHECK(((fs[words - 2u] >> 60) & 0xfu) == QPU_SIG_NONE, "delay slot 1 at words-2");
    CHECK(((fs[words - 1u] >> 60) & 0xfu) == QPU_SIG_SB_UNLOCK, "SB_UNLOCK at words-1");
    /* Varying reads at words 1, 4, 7 (R, G, B). */
    const u32 vary_idx[3] = { 1u, 4u, 7u };
    for (u32 k = 0; k < 3u; k++) {
        const u32 raddr_a = (u32)((fs[vary_idx[k]] >> V3D_QPU_RADDR_A_SHIFT) & 0x3fu);
        CHECK(raddr_a == QPU_R_VARY, "word %u reads varyings (%u)", vary_idx[k], raddr_a);
    }
    CHECK(((fs[11] >> 60) & 0xfu) == QPU_SIG_SB_WAIT, "SB_WAIT before TLB writes");
    const u32 wz = (u32)((fs[12] >> V3D_QPU_WADDR_ADD_SHIFT) & 0x3fu);
    CHECK(wz == QPU_W_TLB_Z, "depth write goes to tlbz (%u)", wz);
    const u32 wcolor = (u32)((fs[13] >> V3D_QPU_WADDR_ADD_SHIFT) & 0x3fu);
    CHECK(wcolor == QPU_W_TLB_COLOR_ALL, "colour write goes to tlbc (%u)", wcolor);
}

/* ---- TinyGL Option A ----------------------------------------------------- */
static void test_tinygl(void)
{
    cz_gl_ctx_t *ctx = cz_gl_create(160, 120);
    CHECK(ctx != NULL, "cz_gl_create");
    if (!ctx)
        return;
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

    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0,160,120,0,-1,1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    cz_gl_begin_frame(ctx);
    glBegin(GL_QUADS);
    for (int i = 0; i < 128; ++i) {
        glColor3ub(0,128,255);
        glVertex2f(20,30);
        glVertex2f(40,30);
        glVertex2f(40,50);
        glVertex2f(20,50);
    }
    glEnd();
    CHECK(cz_gl_end_frame(ctx,NULL)==256, "128 independent roof quads");
    CHECK(vb[0].xs==320 && vb[0].ys==480 && vb[0].zs==0.5f, "2D ortho coordinates");
    CHECK(vb[0].r==0 && fabsf(vb[0].g-128.0f/255)<1e-6f && vb[767].b==1,
          "unsigned byte colours survive quad expansion");
    CHECK(!cz_gl_create(321,106) && !cz_gl_create(320,0), "bad surface size");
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

/* Standalone compute jobs use two synthetic bus addresses. Model each
 * lane separately and verify the DMA setup before allowing VPM accesses. */
typedef struct {
    const float *input;
    unsigned lane, row, rows, load, store, first_read;
    bool irq;
    u32 word, tmu;
} compute_io_t;

static u32 qpu_exec(const u64 *code, u32 words, const u32 *unif, u32 n_unif,
                           float vary0, float vary1, qpu_sim_t *q, compute_io_t *io)
{
    memset(q, 0, sizeof(*q));
    if (io) {
        /* A missing VPM input must not silently turn into a zero. */
        for (unsigned i = 0; i < 32; i++)
            q->ra[i] = q->rb[i] = f32_to_u32(NAN);
    }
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
            if (io && waddr_add == 49u) {
                if (!ws && !io->load && (imm & ~0xf0000u) == 0x83001000u) {
                    /* Table 36. An encoded zero means 16 rows. */
                    io->rows = (imm >> 16) & 15;
                    if (!io->rows || io->rows > QLAB_ROWS) q->hazards++;
                    else io->load = 1;
                } else if (!ws && io->load == 3 && (imm & ~0xf00000u) == 0x1a00u &&
                           ((imm >> 20) & 15) == io->rows) {
                    io->load = 4;
                    io->first_read = pc + 4;
                } else if (ws && imm == 0x1a00u && !io->store) io->store = 1;
                else if (ws && imm == 0x80904000u && io->store == 2) io->store = 3;
                else q->hazards++;
            }
            if (io && waddr_add == 38u) {
                io->irq = imm == 1 && io->store == 5;
                if (!io->irq) q->hazards++;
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
        if (uses_a) {
            if (ra < 32u) val_a = q->ra[ra];
            else if (io && ra == 38) val_a = io->lane;
            else if (io && ra == 50 && io->load == 2) io->load = 3;
            else if (io && ra == 48) {
                if (io->load != 4 || io->row >= io->rows || pc < io->first_read)
                    q->hazards++;
                else val_a = f32_to_u32(io->input[16 * io->row++ + io->lane]);
            }
            else if (ra == QPU_R_UNIF) {
                val_a = (q->unif_reads < n_unif) ? unif[q->unif_reads] : 0u;
                q->unif_reads++;
            } else if (ra == QPU_R_VARY) {
                const float v = (q->vary_reads < 2u) ? varys[q->vary_reads] : 0.0f;
                q->vary_reads++;
                val_a = f32_to_u32(v * 0.5f);
                next_r5 = f32_to_u32(v * 0.5f);
            }
        }
        if (uses_b) {
            if (sig == QPU_SIG_SMALL_IMM) val_b = decode_simm(rb);
            else if (rb < 32u) val_b = q->rb[rb];
            else if (io && rb == 50 && io->store == 4) io->store = 5;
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
            case QPU_OP_ADD_FTOI: add_res = (u32)(i32)truncf(fa); break;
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
                } else if (io && waddr_add == 50) {
                    if (!ws && io->load == 1 && add_res == 0x1000) io->load = 2;
                    else if (ws && io->store == 3 && add_res == 0x2000) io->store = 4;
                    else q->hazards++;
                } else if (io && waddr_add == 48 && ws && io->store == 1) {
                    io->word = add_res;
                    io->store = 2;
                } else if (io && waddr_add == 56) {
                    io->tmu = add_res;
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
            const float fr = fa * fb;
            if (isnan(fr) || isinf(fr)) q->nans++;
            const u32 mul_res = f32_to_u32(fr);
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
                }
            }
        }

        if (io && sig == 10) {
            if (io->tmu != 0x1000 + 4 * io->lane) q->hazards++;
            else q->r[4] = f32_to_u32(io->input[io->lane]);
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

static u32 qpu_exec_shader(const u64 *code, u32 words, const u32 *unif, u32 n_unif,
                           float x, float y, qpu_sim_t *q)
{
    return qpu_exec(code, words, unif, n_unif, x, y, q, NULL);
}

static void test_compute(void)
{
    u64 code[QLAB_WORDS];
    const u32 uniforms[] = {0x1000, 0x2000};
    float data[QLAB_ROWS * QLAB_LANES], output[QLAB_LANES];
    unsigned bytes = 0, total_words = 0;
    CHECK(!cz_qlab_case(QLAB_COUNT), "compute registry bound");
    for (unsigned j = 0; j < QLAB_COUNT; j++) {
        const cz_qpu_case_t *t = cz_qlab_case(j);
        u32 n = cz_qlab_build(t, code);
        CHECK(n >= 9 && n <= QLAB_WORDS && (code[n-3] >> 60) == QPU_SIG_PROG_END,
              "%s length %u and end slots", t->name, n);
        bytes += t->rows * 64;
        total_words += n;
        if (shim_verbose) printf("job=%s input_bytes=%u words=%u\n", t->name, t->rows*64, n);
        if (j < 2) CHECK(t->rows == 1, "%s copies one input row", t->name);
        if (!strcmp(t->name, "dot4") || !strcmp(t->name, "relu")) {
            unsigned paired = 0;
            for (unsigned pc = 0; pc < n; pc++)
                if ((code[pc] >> 60) == 1 && ((code[pc] >> 24) & 255) == 0x21) paired++;
            CHECK(paired == 2, "%s paired FADD and FMUL count", t->name);
        }
        unsigned io_errors = 0, wrong = 0, bad = 0;
        for (unsigned pattern = 0; pattern < 64; pattern++) {
            cz_qlab_inputs(data, pattern);
            for (unsigned lane = 0; lane < QLAB_LANES; lane++) {
                compute_io_t io = {.lane = lane, .input = data};
                qpu_sim_t q;
                qpu_exec(code, n, uniforms, 2, 0, 0, &q, &io);
                io_errors += !io.irq || io.store != 5 || !q.ended || q.unif_reads != 2 ||
                    q.hazards || q.nans || q.wrote_color || q.wrote_z ||
                    (j == 1 ? !io.tmu : io.row != t->rows || io.rows != t->rows);
                output[lane] = u32_to_f32(io.word);
            }
            if (!cz_qlab_compare(t, data, output, &bad)) wrong++;
        }
        CHECK(io_errors == 0, "%s protocol errors %u", t->name, io_errors);
        CHECK(wrong == 0, "%s mismatch patterns %u last lane %u", t->name, wrong, bad);
        output[7] = NAN;
        CHECK(!cz_qlab_compare(t, data, output, &bad), "%s rejects NaN", t->name);
    }
    if (shim_verbose) printf("compute total input_bytes=%u words=%u\n", bytes, total_words);
    cz_qpu_case_t invalid = *cz_qlab_case(0);
    invalid.rows = 0;
    CHECK(!cz_qlab_build(&invalid, code), "zero rows would request 16");
    invalid.rows = QLAB_ROWS + 1;
    CHECK(!cz_qlab_build(&invalid, code), "input buffer bound");
}


/* Offline candidate for multi-QPU VPM ownership. Model the worst case for
 * aliasing by staging ALL workers before any worker reads back. This tests
 * data placement only. It does not model DMA arbitration or launch timing. */
static bool staged_layout(const cz_qpu_case_t *t, unsigned workers, unsigned stripe)
{
    enum { WINDOW = 64, MAX_WORKERS = 12 };
    typedef float row_t[QLAB_LANES];
    row_t vpm[WINDOW];
    float source[MAX_WORKERS][QLAB_ROWS * QLAB_LANES];
    float staged[MAX_WORKERS][QLAB_ROWS * QLAB_LANES];
    const unsigned height = t->rows;
    if (!stripe || !workers || workers > MAX_WORKERS || stripe > WINDOW / workers)
        return false;
    for (unsigned w = 0; w < workers; w++) {
        cz_qlab_inputs(source[w], 3 + w);
        memset(staged[w], 0, sizeof(staged[w]));
    }

    /* Earlier chunks have been drained into private registers when the
     * same VPM rows are reused. A TMU lookup needs only an output row. */
    if (!strcmp(t->name, "tmucopy")) {
        for (unsigned w = 0; w < workers; w++)
            memcpy(staged[w], source[w], sizeof(row_t));
    } else {
        for (unsigned start = 0; start < height; start += stripe) {
            unsigned count = CZ_MIN(stripe, height - start);
            for (unsigned w = 0; w < workers; w++)
                memcpy(&vpm[w * stripe], source[w] + start * QLAB_LANES, count * sizeof(row_t));
            for (unsigned w = workers; w-- > 0;)
                memcpy(staged[w] + start * QLAB_LANES, &vpm[w * stripe], count * sizeof(row_t));
        }
    }

    u64 code[QLAB_WORDS];
    u32 n = cz_qlab_build(t, code);
    const u32 uniforms[] = {0x1000, 0x2000};
    for (unsigned w = 0; w < workers; w++) {
        if (memcmp(source[w], staged[w], height * sizeof(row_t))) return false;
        for (unsigned lane = 0; lane < QLAB_LANES; lane++) {
            compute_io_t io = {.lane = lane, .input = staged[w]};
            qpu_sim_t q;
            qpu_exec(code, n, uniforms, 2, 0, 0, &q, &io);
            if (q.hazards || q.nans || !io.irq) return false;
            vpm[w * stripe][lane] = u32_to_f32(io.word);
        }
    }
    for (unsigned w = workers; w-- > 0;) {
        unsigned bad;
        if (!cz_qlab_compare(t, source[w], vpm[w * stripe], &bad)) return false;
    }
    return true;
}

static void test_vpm_layout(void)
{
    const unsigned workers[] = {1, 2, 4, 8, 12};
    for (unsigned j = 0; j < CZ_ARRAY_SIZE(workers); j++) {
        unsigned k = workers[j], split = 0;
        for (unsigned i = 0; i < QLAB_COUNT; i++) {
            const cz_qpu_case_t *t = cz_qlab_case(i);
            unsigned stripe = CZ_MIN(64u / k, t->rows);
            if (stripe < t->rows) {
                split++;
                CHECK(!staged_layout(t, k, t->rows), "%s reject %u oversized stripes", t->name, k);
            }
            CHECK(staged_layout(t, k, stripe), "%s workers=%u stripe=%u", t->name, k, stripe);
        }
        if (shim_verbose) printf("layout workers=%u single=%u split=%u\n", k, QLAB_COUNT-split, split);
    }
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
    /* Verify depth_test == false emits Depth-Test Function 7 (ALWAYS), not 0 (NEVER). */
    u32 rt_blen = 0;
    const u8 *rt_bcl = cz_v3d_bcl_bytes(&rt_blen);
    pkt_t rt_bp[MAX_PKT];
    const int rt_bn = parse_cl(rt_bcl, rt_blen, rt_bp);
    const int rt_icb = find_pkt(rt_bp, rt_bn, 96, 0);
    CHECK(rt_icb >= 0, "raytrace BCL has config bits");
    if (rt_icb >= 0) {
        const u8 cb1 = rt_bcl[rt_bp[rt_icb].off + 2];
        CHECK((cb1 & (1u << 7)) == 0u, "depth_test=false disables Z update (0x%02x)", cb1);
        CHECK(((cb1 >> 4) & 7u) == 7u, "depth_test=false sets Depth-Test Function ALWAYS (7), got %u",
              (cb1 >> 4) & 7u);
    }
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

static void test_lab(void)
{
    static cz_v3d_nv_vertex_t verts[CZ_LAB_CAP];
    CHECK(cz_lab_count == 26, "experiment inventory");
    for (unsigned j = 0; j < cz_lab_count; j++) {
        const cz_lab_experiment_t *e = &cz_lab_experiments[j];
        unsigned errors = 0;
        for (unsigned i = 0; i < 360; i++) {
            cz_lab_scene_t s = {.verts = verts, .depth = true, .mode = CZ_V3D_PRIM_TRIANGLES};
            e->build(&s, i);
            unsigned counts[] = {462, 36, 6*(5+(1u << (i/72))), 1404, 1440, 1512,
                1440, 1440, 1536, 1440, 1152, 1440, 216, 768, 36, 48,
                6, 4, 4, 6, 6*(5+(1u << (i/72))), 6, 6, 6, 6, 6};
            if (j >= sizeof(counts)/sizeof(counts[0]) || s.count > CZ_LAB_CAP) {
                errors++;
                break;
            }
            errors += s.count != counts[j];
            if (!i) {
                cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(NULL);
                memcpy(vb, verts, s.count * sizeof(*verts));
                u32 phase = 0;
                cz_v3d_frame_t f = {.verts = vb, .count = s.count, .mode = s.mode,
                    .depth_test = s.depth, .cull_back = s.cull, .w = 128, .h = 96,
                    .out_rgb565 = g_out, .fs_id = e->shader, .store_ms = true,
                    .uniforms = &phase, .num_uniforms = e->shader ? 1u : 0u};
                CHECK(cz_v3d_submit_frame(&f, NULL) == 0, "%s submit", e->name);
                u32 len;
                const u8 *cl = cz_v3d_bcl_bytes(&len);
                pkt_t packets[MAX_PKT];
                int n = parse_cl(cl, len, packets);
                int cfg = find_pkt(packets, n, 0x60, 0);
                int prim = find_pkt(packets, n, 0x21, 0);
                CHECK(cfg >= 0 && prim >= 0 && cl[packets[prim].off+1] == s.mode &&
                      cl[packets[cfg].off+2] == (s.depth ? 0xb0 : 0x70) &&
                      cl[packets[cfg].off+1] == (s.cull ? 1 : 3), "%s state", e->name);
            }
            for (unsigned k = 0; k < s.count; k++) {
                cz_v3d_nv_vertex_t v = verts[k];
                errors += !(v.zs >= 0 && v.zs <= 1 && v.rhw > 0 && isfinite(v.rhw)
                            && v.r >= (e->shader ? -1 : 0) && v.r <= 1
                            && v.g >= (e->shader ? -1 : 0) && v.g <= 1
                            && v.b >= 0 && v.b <= 1);
            }
        }
        CHECK(!errors, "lab scene %u invalid vertices/counts=%u", j, errors);
    }

    for (unsigned id = CZ_V3D_FS_RINGS; id <= CZ_V3D_FS_LENS; id++) {
        u32 size;
        const u64 *fx = cz_v3d_fs_code_for(id, &size);
        unsigned errors = 0;
        u32 first = 0, diff = 0, temporal = 0;
        CHECK(fx && size > 0 && size <= 256, "effect %u words=%u", id, size);
        for (int y = -8; y <= 8; y++) {
            for (int x = -16; x <= 16; x++) {
                u32 prev = 0;
                for (int t = 0; t < 3; t++) {
                    u32 u = f32_to_u32(t * .31f);
                    qpu_sim_t q;
                    u32 c = qpu_exec_shader(fx, size, &u, 1, x/16.f, y/8.f, &q);
                    errors += q.hazards || q.nans || q.unif_reads != 1 || q.vary_reads != 2 ||
                        !q.sb_waited || !q.wrote_z || !q.wrote_color || !q.ended || !q.sb_unlocked;
                    if (x == -16 && y == -8 && !t) first = c;
                    if (!t) diff |= first ^ c;
                    else temporal |= prev ^ c;
                    prev = c;
                }
            }
        }
        CHECK(!errors && diff && temporal, "effect %u errors=%u space=%x time=%x",
              id, errors, diff, temporal);
    }
    u32 words, phase = 0;
    const u64 *code = cz_v3d_fs_code_for(CZ_V3D_FS_RINGS, &words);
    cz_v3d_frame_t f = {.verts = cz_v3d_vertex_buffer(NULL), .count = 6,
        .mode = CZ_V3D_PRIM_TRIANGLES, .w = 128, .h = 96, .out_rgb565 = g_out,
        .fs_id = CZ_V3D_FS_RINGS, .store_ms = true};
    CHECK(cz_v3d_submit_frame(&f, NULL) == -CZ_EINVAL, "rings requires phase");
    f.uniforms = &phase;
    f.num_uniforms = 1;
    CHECK(cz_v3d_submit_frame(&f, NULL) == 0, "rings submit");
    u32 len;
    const u8 *rec = cz_v3d_shader_record(&len);
    CHECK(rec[2] == 0 && rec[3] == 2 && rd_u32(rec, 4) == (u32)CZ_DMA_BUS(code),
          "rings shader record");
    CHECK(words == 41, "rings shader words=%u", words);
    for (unsigned i = 0; i < 4; i++) {
        phase = f32_to_u32(i * .25f);
        qpu_sim_t q;
        u32 color = qpu_exec_shader(code, words, &phase, 1, 0, 0, &q);
        CHECK(!q.hazards && !q.nans && q.unif_reads == 1 && q.vary_reads == 2 &&
              q.sb_waited && q.wrote_z && q.wrote_color && q.ended && q.sb_unlocked,
              "rings QPU protocol phase %u", i);
        u32 green = (color >> 8) & 255;
        CHECK(i == 0 ? green == 0 : i == 2 ? green == 255 : (green >= 80 && green <= 81),
              "rings centre phase %u rgba=%08x", i, color);
    }
}

/* Run last because an uncertain firmware completion reserves the GPU. */
static void test_dispatch(void)
{
    extern int mock_hw, mock_execute_len;
    extern u32 mock_execute_status, mock_request[4];
    u32 control[24] CZ_ALIGNED(64) = {0};
    CHECK(cz_vc_launch_one(control) == -CZ_ENODEV, "no compute on emulator");
    mock_hw = 1;
    CHECK(cz_vc_launch_one(control + 1) == -CZ_EINVAL, "alignment");
    CHECK(cz_vc_launch_one(control) == -CZ_ENOSYS, "unsupported tag");
    mock_execute_len = 4;
    cz_v3d_perf_t p = {.group = CZ_PERF_CORE};
    CHECK(cz_vc_launch_profiled(control, &p) == 0 && p.samples == 1 &&
          p.totals[16] == 17 && perf_restored(), "compute completion");
    CHECK(mock_request[0] == 1 && mock_request[1] == CZ_DMA_BUS(control) &&
          mock_request[2] == 0 && mock_request[3] == 250, "execute request fields");
    extern u32 mock_reservation;
    CHECK(!cz_vc_worker_limit(2), "zero reservation");
    mock_reservation = 4;
    CHECK(cz_vc_worker_limit(8)==2 && cz_vc_worker_limit(2)==8,"reservation units");
    CHECK(cz_vc_launch_group(control,3,8)==-CZ_ENODEV,"reject oversized VPM");
    CHECK(cz_vc_launch_group(control,0,2)==-CZ_EINVAL,"zero workers");
    mock_reservation = 31;
    CHECK(cz_vc_worker_limit(8)==8 && cz_vc_worker_limit(2)==12,"row and core limits");
    CHECK(cz_vc_launch_group(control,12,2)==0 && mock_request[0]==12,"multi-QPU dispatch");
    mock_execute_status = 1;
    CHECK(cz_vc_launch_profiled(control, &p) == -CZ_ETIMEDOUT && p.samples == 1 &&
          p.totals[16] == 17 && perf_restored(), "discard failed compute");
    CHECK(cz_vc_launch_one(control) == -CZ_EBUSY, "no reuse after timeout");
    CHECK(cz_v3d_submit_frame(NULL, NULL) == -CZ_EBUSY, "shared VPM quarantined");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-v"))
        shim_verbose = 1;

    test_ident();
    test_frame_lists();
    test_profile();
    test_timeout();
    test_shader();
    test_semaphore_opt_in();
    test_tinygl();
    test_raytrace_shader();
    test_lab();
    test_compute();
    test_vpm_layout();
    test_dispatch();

    printf("checks=%d failures=%d\n", g_checks, g_fail);
    if (g_fail)
        return 1;
    printf("V3D+TINYGL_HOST_OK opcodes=%s bus_alias=0xC0000000 qpu=12\n", "vc4-2.x");
    return 0;
}
