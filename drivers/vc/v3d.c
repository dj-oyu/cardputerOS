/* drivers/vc/v3d.c — VideoCore IV V3D hardware 3D on BCM2710A1 / BCM283x.

   Two-pass tile-based rendering (docs/modules/v3d-tinygl.md):
     pass 1  Binning Control List  -> V3D_CT0CA / V3D_CT0EA
     pass 2  Rendering Control List -> V3D_CT1CA / V3D_CT1EA
   The binner fills the tile allocation memory with one sub-list per tile, the
   renderer walks those sub-lists, runs the QPU fragment shader (v3d_shaders.h)
   and stores RGB565 tiles straight into a DMA buffer we blit to the LCD.

   Nothing is invented here: register offsets and packet layouts were read from
   the public documentation and from reference implementations consulted as
   reference only, none of their code is vendored:
     * Raspberry Pi GPU registers: the V3D block sits at CZ_PERIPH_BASE +
       0x00C00000 (doe300/VC4CL src/hal/V3D.cpp uses V3D_BASE_OFFSET 0x00c00000,
       IDENT0 at +0x0000), IDENT/L2CACTL/SLCACTL/CT*CS/CT*CA/CT*EA/BFC/RFC/PCS/
       PTB/ERRSTAT offsets follow Linux drivers/gpu/drm/vc4/vc4_regs.h and
       drivers/gpu/drm/v3d/v3d_regs.h (GPL-2.0: consulted, never copied).
     * Control-list framing: a control list is a BYTE stream whose first byte of
       each packet is the packet code; every payload field sits at the bit offset
       given by Mesa's vc4_packet.xml *relative to that code byte* (Mesa
       gen_pack_header.py inserts the opcode into bits 0..7 of the payload view
       it prints, which is exactly how Linux writes them with rcl_u8()/rcl_u32()
       in drivers/gpu/drm/vc4/vc4_render_cl.c).
     * Starting and stopping lists: Linux vc4_gem.c writes CTnCA then CTnEA
       ("writing the end register is what starts the job"), flushes caches with
       L2CACTL_L2CCLR plus SLCACTL all-nibble clears before each job, and resets
       a wedged engine with CTnCS bit 15 (V3D_CTRSTA).

   QEMU has no V3D block (IDENT0 reads 0), so everything degrades to
   -CZ_ENODEV / "not present" and `v3d info` says so plainly. */
#include <cz/v3d.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/power_pm.h>
#ifndef CZ_V3D_HOST_TEST
#include <cz/mmio.h>
#endif
#include <cz/soc.h>
#include <cz/kernel.h>
#include <cz/smp.h>
#include <string.h>
#include "v3d_shaders.h"
#include "v3d_raytrace_shader.h"
#include "v3d_feedback.h"
#include "v3d_user_shader.h"
#include "v3d_rt_heavy_shader.h"
#include "v3d_fx_shader.h"
#include <cz/v3d_tex.h>
#include <cz/v3d_linked.h>
#include <cz/v3d_stall.h>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifdef CZ_QPU_REPLAY
#include <cz/tty.h>
#include <cz/vfs.h>
#endif
#include "profile.h"
#include "compute.h"
#include "v3d_lab_shader.h"
#include "v3d_lab_fx.h"
#include "v3d_batch.h"

#define V3D_BASE            (CZ_PERIPH_BASE + 0x00C00000UL)
#define MBOX_TAG_ENABLE_QPU 0x00030012u

/* ---- register offsets (vc4_regs.h / v3d_regs.h) -------------------------- */
#define R_IDENT0        0x00000u
#define R_IDENT1        0x00004u
#define R_IDENT2        0x00008u
#define R_L2CACTL       0x00020u
#define  L2CENA             (1u << 0)
#define  L2CDIS             (1u << 1)
#define  L2CCLR             (1u << 2)
#define R_SLCACTL       0x00024u
#define R_CT0CS         0x00100u
#define R_CT1CS         0x00104u
#define R_CT0EA         0x00108u
#define R_CT1EA         0x0010cu
#define R_CT0CA         0x00110u
#define R_CT1CA         0x00114u
#define R_PCS           0x00130u
#define  BMACTIVE          (1u << 0)
#define  BMBUSY            (1u << 1)
#define  RMACTIVE          (1u << 2)
#define  RMBUSY            (1u << 3)
#define R_BFC           0x00134u
#define R_RFC           0x00138u
#define R_INTCTL        0x00030u    /* pending bits, write 1 to clear      */
#define R_INTENA        0x00034u    /* write 1 to enable                   */
#define R_INTDIS        0x00038u    /* write 1 to disable                  */
#define  INT_FRDONE        (1u << 0) /* render frame done (last tile EOF)  */
#define  INT_FLDONE        (1u << 1) /* binner flush done (end of the BCL) */
#define R_ERRSTAT       0x00f20u
#define R_PCTRC         0x00670u    /* performance counters: clear (mask)  */
#define R_PCTRE         0x00674u    /* enable (mask | bit 31)              */
#define R_PCTR(i)       (0x00680u + 8u * (i))
#define R_PCTRS(i)      (0x00684u + 8u * (i))
#define PCTRE_EN        (1u << 31)
#define CT_RESET        (1u << 15)
#define CT_RUN          (1u << 5)   /* V3D_CTRUN: the thread is executing     */
#define CT_SUBS         (1u << 4)   /* V3D_CTSUBS: inside a sub-list          */
#define CT_SEMA         (1u << 12)  /* V3D_CTSEMA: waiting on the semaphore   */
#define PCS_BMOOM       (1u << 8)   /* binner out of memory: waits for BPOA/BPOS */
#define R_BPOA          0x00308u    /* binner overflow pool: address ...       */
#define R_BPOS          0x0030cu    /* ... and size (writing it hands it over) */

/* Packet codes (Mesa vc4_packet.h names, in bytes). */
#define PK_HALT           0u
#define PK_NOP            1u
#define PK_FLUSH_ALL      5u
#define PK_START_BINNING  6u
#define PK_INC_SEMAPHORE  7u
#define PK_WAIT_SEMAPHORE 8u
#define PK_BRANCH_SUB     17u
#define PK_STORE_MS_EOF   25u
#define PK_INDEX_PRIM     32u
#define PK_ARRAY_PRIM     33u
#define PK_LINE_WIDTH     99u
#define PK_SHADER_STATE_GL 64u
#define PK_SHADER_STATE_NV 65u
#define PK_CONFIG_BITS    96u
#define CONFIG_CW         (1u << 2)
#define PK_DEPTH_OFFSET   101u
#define PK_CLIP_WINDOW    102u
#define PK_VIEWPORT_OFFSET 103u
#define PK_CLIPPER_XY     105u
#define PK_CLIPPER_Z      106u
#define R_VPMBASE       0x00504u    /* VPM kept for user programs (none: 0)   */
#define V3D_GL_BCL_BYTES 64u        /* bin list bytes of one draw, at most     */
#define V3D_BCL_BYTES   (4096u + CZ_V3D_GL_MAX_DRAWS * V3D_GL_BCL_BYTES)
#define V3D_GL_REC_BYTES 64u        /* shader record + 2 attribute records   */
#define V3D_GL_UNIF_WORDS (CZ_V3D_GL_UNIF_BYTES / 4u)       /* >= V3D_GLU_LIT_WORDS                  */
#define PK_TILE_BIN_CFG   112u
#define PK_TILE_RENDER_CFG 113u
#define PK_CLEAR_COLORS   114u
#define PK_TILE_COORDS    115u
#define PK_STORE_GENERAL  28u
#define PK_STORE_MS_TILE  24u
#define PK_STORE_MS_EOF   25u
/* Store Tile Buffer General flag values (vc4_packet.xml / vc4_packet.h). */
#define VC4_LSBUFFER_NONE             0u
#define VC4_LSBUFFER_COLOR            1u
#define VC4_PIXEL_BGR565_DITHERED     1u     /* payload bits 8..9           */
#define VC4_PIXEL_BGR565              2u     /* not dithered                */

/* Linked draws cover up to 512x512. Four samples halve each tile axis.
 * At this size only the single-pass resolve can use the 32x32 grid:
 * no loads or Z spill, just coordinates, branch and resolved store. */
#define V3D_TILE_PX       64
#define V3D_MAX_TILES     (16u * 16u)
_Static_assert(38u + V3D_MAX_TILES * (3u + 5u + 1u) <= 4096u, "MSAA resolve RCL");
#define PK_LOAD_GENERAL    29u
#define V3D_TSDA_BYTES    48u    /* Linux vc4_validate.c: 48 B per tile      */
#define V3D_TILE_ENTRY_BYTES 32u /* 32 B per entry; branch target = base + i*32 */
#define V3D_EXTRA_BINS    (64u * 1024u) /* overflow allocation area          */
/* When the tile allocation memory is full the binner takes blocks from an
 * overflow pool (BPOA/BPOS) and, when that is used up too, stops with
 * PCS.BMOOM until it gets another.  Without one it stopped for good at about
 * 16K small triangles and the engine stayed wedged until a reboot. */
#define V3D_BINPOOL_BYTES (1024u * 1024u)
#define V3D_BINPOOL_MAX   4u            /* chunks a frame may take          */

/* Wait budget for one pass: the engine may wedge, we must never spin forever. */
#define V3D_WAIT_MS       900u
/* With the interrupt on, the wait still looks at the hardware this often, so a
 * lost or unrouted interrupt costs at most this much per pass. */
#define V3D_IRQ_CHECK_MS  20
/* Passes that ended while the interrupt never came before we give up on it. */
#define V3D_IRQ_GIVE_UP   3u
#define roundup(x,a)    ((((x) + (a) - 1u) / (a)) * (a))

typedef struct {
    u8  *p;
    u32 pos;
    u32 cap;
} v3d_cl_t;

#ifndef CZ_V3D_HOST_TEST
static cz_mutex_t g_mx = CZ_MUTEX_INIT(g_mx);     /* cz_v3d_lock() */
#endif
static cz_v3d_info_t g_info;
static bool g_inited;
static cz_v3d_stats_t g_stats;
static bool g_have_stats;
static cz_v3d_wait_stats_t g_waits, g_pending_waits;

bool cz_v3d_last_waits(cz_v3d_wait_stats_t *out)
{
    if (!out || !g_waits.bin.attempted) return false;
    *out = g_waits;
    return true;
}
static const char *g_last_stage;

static u8  *g_bcl;        /* binning control list buffer                    */
static u8  *g_rcl;        /* rendering control list buffer                  */
static u32  g_bcl_left, g_rcl_left;     /* cl_end(): bytes that are not known to be 0 */
static u8  *g_tiles;      /* TSDA + tile allocation memory (one block)      */
static u8  *g_binpool[V3D_BINPOOL_MAX];  /* binner overflow chunks (kept)   */
static u32  g_binpool_used;     /* chunks handed out this frame             */
static u32  g_binpool_peak;     /* most a frame has needed                  */
static u32  g_tile_alloc_off;   /* tile alloc offset inside g_tiles         */
static u32  g_tiles_bytes;
static u64 *g_fs_code;    /* QPU Gouraud microcode                          */
static u32  g_fs_code_words, g_fs_panel_words;
static bool g_packed = true;   /* shaders packed by v3d_qpu_schedule()         */
static u64 *g_fs_panel;   /* the same, writing the panel's byte order      */
static u64 *g_fs_dummy;   /* QPU solid-white diagnostic microcode           */
static u64 *g_fs_raytrace;/* QPU hardware raytracing microcode              */
static u32  g_fs_raytrace_words;
static u64 *g_fs_rth;      /* heavy raytracer (loops over a sphere table)    */
static u32  g_fs_rth_words;
static u32  g_fs_rth_nsph;  /* sphere / wake counts it was built (unrolled) for */
static u32  g_fs_rth_nwake;
/* cz_v3d_user_shader(): the programs that were checked last stay in the V3D's
 * memory, so that a sketch which takes turns with a few (one step into a
 * target, one picture of it) does not have each checked and copied again
 * in every frame.  The hash filters candidates. Compare all words before
 * reusing a previously validated program. */
#define V3D_USER_SLOTS 4u
typedef struct {
    u64 *code;                  /* cz_dma_alloc(), `room` words                  */
    u32  room, words, unif, lookups;
    u64  hash;
    u32  used;                  /* g_user_clock when it was asked for last       */
    u8   unit[CZ_V3D_USER_MAX_LOOKUPS];
} v3d_user_t;
static v3d_user_t g_user[V3D_USER_SLOTS];
static u32  g_user_clock, g_user_loads;
static const u64 *g_fs_user;    /* the one that runs next                        */
static u32  g_fs_user_words, g_fs_user_unif;
static const u8 *g_fs_user_unit;                        /* the texture of each lookup */
static u32  g_fs_user_lookups, g_fs_user_hash;
static cz_v3d_nv_vertex_t *g_quad;                      /* cz_v3d_user_pass()'s       */
static const u8 *g_target;                              /* RGBA8888 in tiles, or NULL: f->out_rgb565 */
static u32 *g_uniforms;   /* DMA QPU uniform stream (up to 32 words)        */
static u32  g_uniforms_count;
static u8  *g_shader_rec; /* shader record + attribute records              */
static cz_v3d_nv_vertex_t *g_verts;   /* also the GL path's vertices         */
static u8  *g_gl_recs;    /* GL shader records, V3D_GL_REC_BYTES a draw     */
static u32 *g_gl_unif;    /* their uniform streams, V3D_GL_UNIF_WORDS a draw */
static u32 g_gl_stride;  /* uniform words between recorded draws */
static u32  g_gl_draws;   /* draws of the last GL frame                    */
#define V3D_GL_CODES 5u
static u64 *g_gl_code[V3D_GL_CODES]; /* coordinate shader, vertex shader lit / unlit, FX without / with a texture */
static u32  g_gl_words[V3D_GL_CODES];
/* Fragment shaders of FX draws, one for each `shader` word in use. */
#define V3D_FX_CODES 64u
static struct { u64 *code; u32 key, words, used; } g_fx[V3D_FX_CODES];
static u32  g_fx_clock;
static u32  g_verts_cap = 65535;   /* 21845 triangles a frame (1.5 MiB of NV vertices) */
static u32  g_frames;
static u32  g_bcl_len, g_rcl_len;

/* Completion by interrupt: [0] binning (FLDONE), [1] rendering (FRDONE).
 * Off by default: the V3D interrupt also reaches the VideoCore, and with
 * FLDONE/FRDONE enabled the firmware's mailbox stops answering (-110) after
 * a few hundred frames (`v3dbench run`) until the next reboot.  `v3d irq on`
 * turns it on for experiments. */
static bool g_irq_on;
/* Polling: how long the last pass of each kind took, to sleep through most
 * of the next one in a single wakeup. */
#define V3D_PRED_SLOTS 12u         /* 4 built-ins and 8 tagged user passes */
static u32  g_pass_pred_us[V3D_PRED_SLOTS][2];  /* per fragment shader: a heavy raytrace frame
                                    * must not make the next cube frame oversleep */
static u32  g_pass_pred_vc[V3D_PRED_SLOTS][2];  /* vertices of the frame that set it    */
static u32  g_pass_vc;             /* vertices of the frame in flight      */
static u32  g_pass_slot;

/* Two unrelated shaders often share the low three hash bits. Never use
 * another program's render time on a miss. Distinguish the display from
 * tiled targets, including when both happen to have the same dimensions. */
static unsigned pass_slot(u32 fs, unsigned w, unsigned h)
{
    if (fs < CZ_V3D_FS_USER) return fs;
    static struct {
        u32 hash, width, height;
        bool tiled;
    } keys[V3D_PRED_SLOTS - CZ_V3D_FS_USER];
    static unsigned next;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(keys); ++i)
        if (keys[i].hash == g_fs_user_hash && keys[i].width == w &&
            keys[i].height == h && keys[i].tiled == !!g_target)
            return CZ_V3D_FS_USER + i;
    unsigned i = next;
    next = (next + 1) % CZ_ARRAY_SIZE(keys);
    keys[i].hash = g_fs_user_hash;
    keys[i].width = w;
    keys[i].height = h;
    keys[i].tiled = !!g_target;
    unsigned slot = CZ_V3D_FS_USER + i;
    for (int k = 0; k < 2; k++)
        g_pass_pred_us[slot][k] = g_pass_pred_vc[slot][k] = 0;
    return slot;
}
static bool g_early_z;    /* experiment: `v3d earlyz on`                      */
static bool g_perf_on;
static u32  g_perf_n, g_perf_ev[CZ_V3D_PERF_MAX], g_perf_cnt[CZ_V3D_PERF_MAX];

void cz_v3d_rth_pad(u32 words)
{
    v3d_rth_pad_words = words;
    g_fs_rth_nsph = 0u;                  /* rebuilt by the next heavy frame */
}

void cz_v3d_set_early_z(bool on) { g_early_z = on; }
bool cz_v3d_early_z(void) { return g_early_z; }

void cz_v3d_perf_enable(bool on)
{
    g_perf_on = on;
    g_perf_n = 0;
}

int cz_v3d_perf_read(u32 events[CZ_V3D_PERF_MAX], u32 counts[CZ_V3D_PERF_MAX])
{
    for (u32 i = 0; i < g_perf_n; i++) {
        events[i] = g_perf_ev[i];
        counts[i] = g_perf_cnt[i];
    }
    return (int)g_perf_n;
}
#ifndef CZ_V3D_HOST_TEST
static u32  g_irq_misses;
static cz_sem_t g_pass_sem[2];
static volatile u64 g_pass_done_us[2];
static volatile u32 g_irq_count;
/* Only used under g_mx by the bounded irqprobe. A single source is armed
 * immediately before a pass and disabled in its interrupt handler. */
#ifdef CZ_V3D_IRQ_PROBE
static volatile u32 probe_source;
#else
#define probe_source 0u
#endif
static bool irq_for_pass(bool binning)
{
    return g_irq_on || probe_source == (binning ? INT_FLDONE : INT_FRDONE);
}
#endif

/* ---- MMIO: real hardware, or the host suite's register model ------------- */
#ifdef CZ_V3D_HOST_TEST
u32  cz_v3d_mock_rd(u32 off);
void cz_v3d_mock_wr(u32 off, u32 val);
bool cz_v3d_mock_cached(const void *p);     /* is this memory outside of the DMA pool? */
static u32 v3d_rd(u32 off) { return cz_v3d_mock_rd(off); }
static void v3d_wr(u32 off, u32 v) { cz_v3d_mock_wr(off, v); }
#else
static u32 v3d_rd(u32 off) { return mmio_read32(V3D_BASE + off); }
static void v3d_wr(u32 off, u32 v) { mmio_write32(V3D_BASE + off, v); }
#endif

#ifdef CZ_V3D_HOST_TEST
static void v3d_dsb(void) {}
void cz_v3d_lock(void) {}
void cz_v3d_unlock(void) {}
#else
static void v3d_dsb(void) { CZ_DSB(); }

/* Threads of core 0 take turns with the V3D.  A computation on a worker core
 * must not come here at all, and would not notice while the lock is free. */
void cz_v3d_lock(void)
{
    cz__core0_only("the V3D driver");
    cz_mutex_lock(&g_mx);
}
void cz_v3d_unlock(void) { cz_mutex_unlock(&g_mx); }
#endif

/* Bus addresses for everything the GPU reads come from cz_dma_alloc(). */
#define V3D_BUS(p)        CZ_DMA_BUS(p)

/* Memory of cz_dma_alloc() is not cached (kernel/arch/mmu.c): there is nothing
 * to write back or to drop, and walking 69 KiB of tile memory line by line
 * before every pass took longer than a small pass's lists.  A buffer from
 * somewhere else (cz_v3d_frame_t.out_rgb565 may be one) is treated as before. */
static bool v3d_cached(const void *p)
{
#ifdef CZ_V3D_HOST_TEST
    return cz_v3d_mock_cached(p);
#else
    static uintptr_t from, to;
    if (!to) {
        cz_mem_layout_t m;
        cz_mem_layout(&m);
        from = m.dma_start;
        to = m.dma_end;
    }
    return (uintptr_t)p < from || (uintptr_t)p >= to;
#endif
}
static void v3d_cache_clean_invalidate(const void *p, size_t n)
{
    if (v3d_cached(p))
        cz_dcache_clean_invalidate(p, n);
}

/* ---- control list writer (byte stream, code byte first) ------------------ */
static void cl_reset(v3d_cl_t *cl, u8 *buf, u32 cap)
{
    cl->p = buf;
    cl->cap = cap;
    cl->pos = 0;
}

/* The list is complete.  Behind it everything is 0, as if the whole list had
 * been cleared first: only what the list before it left there is written, for
 * the memory is not cached and a write to it is slow.  *left: how far the
 * buffer may hold something else (at first all of it). */
static void cl_end(const v3d_cl_t *cl, u32 *left)
{
    if (*left > cl->pos)
        memset(cl->p + cl->pos, 0, *left - cl->pos);
    *left = cl->pos;
}

static bool cl_space(v3d_cl_t *cl, u32 n)
{
    if (cl->pos + n <= cl->cap)
        return true;
    CZ_LOGE("v3d", "control list overflow (%u + %u > %u)", cl->pos, n, cl->cap);
    return false;
}

static u8 *cl_pkt(v3d_cl_t *cl, u8 code, u32 payload_bytes)
{
    /* Packets are framed exactly the way Linux frames them: a code byte, then
     * the payload whose fields sit at the bit offsets from vc4_packet.xml.
     * cl_pkt() reserves the payload and hands back its base, so a field can
     * never drift away from where the hardware looks for it. */
    if (!cl_space(cl, 1u + payload_bytes))
        return NULL;
    cl->p[cl->pos] = code;
    u8 *base = cl->p + cl->pos + 1u;
    memset(base, 0, payload_bytes);
    cl->pos += 1u + payload_bytes;
    return base;
}

static void cl_p8(u8 *b, u32 off, u8 v) { if (b) b[off] = v; }

static void cl_p16(u8 *b, u32 off, u32 v)
{
    if (!b)
        return;
    b[off] = (u8)v;
    b[off + 1u] = (u8)(v >> 8);
}

static void cl_p32(u8 *b, u32 off, u32 v) { if (b) memcpy(b + off, &v, 4); }

/* Little-endian bit field inside a packet payload, for fields that are not
 * byte aligned (the tile-store flags ride in the same bytes as the address). */
static void cl_pbits(u8 *b, u32 bit, u32 size, u64 val)
{
    if (!b)
        return;
    for (u32 i = 0; i < size; i++) {
        const u32 dst = bit + i;
        const u32 m = 1u << (dst % 8u);
        if ((val >> i) & 1ULL)
            b[dst / 8u] = (u8)(b[dst / 8u] | m);
        else
            b[dst / 8u] = (u8)(b[dst / 8u] & ~m);
    }
}

/* ---- memory ------------------------------------------------------------ */
/* The triangle, vertex and light raytracing programs, packed or as emitted. */
static int v3d_build_shaders(void)
{
    const bool p = g_packed;
    g_fs_code_words = p ? v3d_fs_gouraud_build(g_fs_code) : v3d_fs_gouraud_emit(g_fs_code);
    g_fs_panel_words = p ? v3d_fs_gouraud_panel_build(g_fs_panel) : v3d_fs_gouraud_panel_emit(g_fs_panel);
    g_gl_words[0] = p ? v3d_cs_build(g_gl_code[0]) : v3d_cs_emit(g_gl_code[0]);
    g_gl_words[1] = p ? v3d_vs_build(g_gl_code[1], true) : v3d_vs_emit(g_gl_code[1], true);
    g_gl_words[2] = p ? v3d_vs_build(g_gl_code[2], false) : v3d_vs_emit(g_gl_code[2], false);
    for (u32 t = 0; t < 2u; t++) {
        const u32 n = v3d_vs_fx_build(g_gl_code[3u + t], t);
        g_gl_words[3u + t] = p ? v3d_qpu_pack_program(g_gl_code[3u + t], n) : n;
    }
    g_fs_raytrace_words = p ? v3d_fs_raytrace_build(g_fs_raytrace)
                            : v3d_fs_raytrace_build_upto(g_fs_raytrace, 99u);
    for (u32 k = 0; k < V3D_GL_CODES; k++) {
        if (g_gl_words[k] > V3D_VS_MAX_WORDS) {
            CZ_LOGE("v3d", "vertex shader %u is %u words (max %u)", k, g_gl_words[k], V3D_VS_MAX_WORDS);
            return -CZ_ENOMEM;
        }
        cz_dcache_clean_invalidate(g_gl_code[k], V3D_VS_MAX_WORDS * sizeof(u64));
    }
    cz_dcache_clean_invalidate(g_fs_code, V3D_FS_GOURAUD_WORDS * sizeof(u64));
    cz_dcache_clean_invalidate(g_fs_panel, V3D_FS_GOURAUD_PANEL_WORDS * sizeof(u64));
    cz_dcache_clean_invalidate(g_fs_raytrace, V3D_FS_RAYTRACE_MAX_WORDS * sizeof(u64));
    return 0;
}

static int v3d_ensure_memory(void)
{
    if (g_bcl)
        return 0;
    g_bcl = cz_dma_alloc(V3D_BCL_BYTES, 64);
    g_rcl = cz_dma_alloc(4096, 64);
    g_bcl_left = V3D_BCL_BYTES;
    g_rcl_left = 4096u;
    /* TSDA first, then the tile allocation array on a 4 KiB boundary, then the
     * overflow area (Linux vc4_validate.c lays it out exactly like this). */
    const u32 tsda = V3D_TSDA_BYTES * V3D_MAX_TILES;
    g_tile_alloc_off = (tsda + 4095u) & ~4095u;
    g_tiles_bytes = g_tile_alloc_off +
                    roundup(V3D_TILE_ENTRY_BYTES * V3D_MAX_TILES, 256u) +
                    V3D_EXTRA_BINS;
    g_tiles = cz_dma_alloc(g_tiles_bytes, 4096);
    g_fs_code = cz_dma_alloc(V3D_FS_GOURAUD_WORDS * sizeof(u64), 64);
    g_fs_panel = cz_dma_alloc(V3D_FS_GOURAUD_PANEL_WORDS * sizeof(u64), 64);
    g_fs_dummy = cz_dma_alloc(V3D_FS_DUMMY_WORDS * sizeof(u64), 64);
    g_fs_raytrace = cz_dma_alloc(V3D_FS_RAYTRACE_MAX_WORDS * sizeof(u64), 64);
    g_fs_rth = cz_dma_alloc(V3D_FS_RTH_MAX_WORDS * sizeof(u64), 64);
    g_uniforms = cz_dma_alloc(CZ_V3D_MAX_UNIFORMS * sizeof(u32), 64);
    g_shader_rec = cz_dma_alloc(256, 16);
    g_verts = cz_dma_alloc((size_t)g_verts_cap * sizeof(cz_v3d_gl_vertex_t), 32);
    g_gl_recs = cz_dma_alloc(CZ_V3D_GL_MAX_DRAWS * V3D_GL_REC_BYTES, 16);
    _Static_assert(CZ_V3D_GL_MAX_DRAWS * V3D_GL_UNIF_WORDS <= CZ_V3D_LINKED_FIFO_WORDS,
                   "fixed function uniform streams");
    g_gl_unif = cz_dma_alloc(CZ_V3D_LINKED_FIFO_WORDS * sizeof(u32), 16);
    bool codes = true;
    for (u32 k = 0; k < V3D_GL_CODES; k++)
        codes &= (g_gl_code[k] = cz_dma_alloc(V3D_VS_MAX_WORDS * sizeof(u64), 64)) != NULL;
    if (!g_bcl || !g_rcl || !g_tiles || !g_fs_code || !g_fs_panel || !g_fs_dummy ||
        !g_fs_raytrace || !g_fs_rth || !g_uniforms || !g_shader_rec || !g_verts ||
        !g_gl_recs || !g_gl_unif || !codes) {
        CZ_LOGE("v3d", "DMA allocation failed");
#define DROP(p) do { cz_dma_free(p); (p) = NULL; } while (0)
        DROP(g_bcl); DROP(g_rcl); DROP(g_tiles); DROP(g_fs_code); DROP(g_fs_panel); DROP(g_fs_dummy);
        DROP(g_fs_raytrace); DROP(g_fs_rth); DROP(g_uniforms); DROP(g_shader_rec); DROP(g_verts);
        DROP(g_gl_recs); DROP(g_gl_unif);
        for (u32 k = 0; k < V3D_GL_CODES; k++)
            DROP(g_gl_code[k]);
#undef DROP
        return -CZ_ENOMEM;          /* the next frame tries again */
    }

    const int rc = v3d_build_shaders();
    if (rc < 0)
        return rc;
    v3d_fs_dummy_build(g_fs_dummy);
    g_fs_rth_nsph = 6u;
    g_fs_rth_nwake = 0u;
    g_fs_rth_words = v3d_fs_rt_heavy_build(g_fs_rth, g_fs_rth_nsph, g_fs_rth_nwake);
    if (g_fs_rth_words > V3D_FS_RTH_MAX_WORDS) {
        CZ_LOGE("v3d", "heavy raytracer is %u words (max %u)", g_fs_rth_words, V3D_FS_RTH_MAX_WORDS);
        g_fs_rth_words = 0u;
    }
    cz_dcache_clean_invalidate(g_fs_rth, V3D_FS_RTH_MAX_WORDS * sizeof(u64));
    cz_dcache_clean_invalidate(g_fs_dummy, V3D_FS_DUMMY_WORDS * sizeof(u64));
    memset(g_uniforms, 0, CZ_V3D_MAX_UNIFORMS * sizeof(u32));
    memset(g_shader_rec, 0, 256);
    return 0;
}

/* The shader state packet hands the renderer a bus address plus how many
 * attribute arrays follow the record (vc4_packet.xml Shader State packets:
 * address bits 31:4, attribute-array count in bits 2..0). */
enum { SHADER_REC_NV = 0,     /* docs/modules/v3d-tinygl.md §2.3 shape      */
       SHADER_REC_V3D2 = 1 }; /* Mesa vc4_packet.xml "Shader Record" layout  */
static int g_rec_variant = SHADER_REC_NV;
static u32 g_shader_flags_override = 0xFFFFFFFFu;   /* "auto" unless cmd sets it */
void cz_v3d_set_shader_flags(u32 flags) { g_shader_flags_override = flags; }
void cz_v3d_set_shader_record_variant(int v)
{
    g_rec_variant = (v == SHADER_REC_V3D2) ? SHADER_REC_V3D2 : SHADER_REC_NV;
}

#define LAB_SHADERS (CZ_V3D_FS_LENS - CZ_V3D_FS_RINGS + 1u)
static u64 (*g_lab)[V3D_FS_FX_MAX_WORDS];
static u32 g_lab_words[LAB_SHADERS];
static int prepare_lab_shaders(void)
{
    if (g_lab)
        return 0;
    u64 (*code)[V3D_FS_FX_MAX_WORDS] = cz_dma_alloc(LAB_SHADERS * sizeof(*code), 64);
    if (!code)
        return -CZ_ENOMEM;
    for (unsigned i = 0; i < LAB_SHADERS; i++) {
        u32 n = i ? v3d_fs_fx_build(code[i], i - 1) : v3d_fs_lab_build(code[i]);
        if (!n || n > V3D_FS_FX_MAX_WORDS) {
            cz_dma_free(code);
            return -CZ_EINVAL;
        }
        g_lab_words[i] = n;
    }
    cz_dcache_clean_invalidate(code, LAB_SHADERS * sizeof(*code));
    g_lab = code;
    return 0;
}

static u64 *batch_code;
static u32 *batch_atlas;
static u64 batch_serial;
static unsigned linked_offset[SL_NATIVE_TEXTURES];
enum { LINKED_LEVELS = 11, LINKED_LIMIT = 12u * 1024 * 1024 };
static unsigned batch_capacity;
static unsigned linked_stride[SL_NATIVE_TEXTURES], linked_shape[SL_NATIVE_TEXTURES];
static u64 linked_serial[SL_NATIVE_TEXTURES][6 * LINKED_LEVELS];
static unsigned linked_size[SL_NATIVE_TEXTURES];

static void v3d_fill_shader_record(const cz_v3d_frame_t *f, const cz_v3d_batch_t *batch)
{
    memset(g_shader_rec, 0, 256);
    const u32 fs_id = f->dummy_fs ? CZ_V3D_FS_DUMMY : f->fs_id;
    u32 fs_bus = V3D_BUS(f->panel_order ? g_fs_panel : g_fs_code);
    u8  n_vary = 3u;
    if (fs_id == CZ_V3D_FS_DUMMY) {
        fs_bus = V3D_BUS(g_fs_dummy);
        n_vary = 0u;
    } else if (fs_id >= CZ_V3D_FS_RINGS) {
        fs_bus = V3D_BUS(g_lab[fs_id - CZ_V3D_FS_RINGS]);
        n_vary = 2u;
    } else if (fs_id == CZ_V3D_FS_RAYTRACE) {
        fs_bus = V3D_BUS(g_fs_raytrace);
        n_vary = 2u;
    } else if (fs_id == CZ_V3D_FS_RAYTRACE_HEAVY) {
        fs_bus = V3D_BUS(g_fs_rth);
        n_vary = 2u;
    } else if (fs_id == CZ_V3D_FS_USER) {
        fs_bus = V3D_BUS(g_fs_user);
        n_vary = 2u;
    }

    u32 uni_bus = V3D_BUS(g_shader_rec) + 128u;         /* zeroed uniform area */
    if (f->uniforms && f->num_uniforms > 0u) {
        memcpy(g_uniforms, f->uniforms, (size_t)f->num_uniforms * sizeof(u32));
        if (fs_id == CZ_V3D_FS_RAYTRACE_HEAVY) {    /* the shader seeks back into it */
            g_uniforms[CZ_V3D_RTH_U_SELF] = V3D_BUS(g_uniforms);
            const u32 nw = v3d_rth_derive(g_uniforms);
            float nf;
            memcpy(&nf, &g_uniforms[CZ_V3D_RTH_U_NSPH], 4);
            u32 n = nf < 1.0f ? 1u : (nf > (float)CZ_V3D_RTH_MAX_SPHERES ? CZ_V3D_RTH_MAX_SPHERES : (u32)nf);
            if (n != g_fs_rth_nsph || nw != g_fs_rth_nwake) {  /* unrolled per count */
                const u32 w = v3d_fs_rt_heavy_build(g_fs_rth, n, nw);
                if (w <= V3D_FS_RTH_MAX_WORDS) {
                    g_fs_rth_nsph = n;
                    g_fs_rth_nwake = nw;
                    g_fs_rth_words = w;
                    cz_dcache_clean_invalidate(g_fs_rth, V3D_FS_RTH_MAX_WORDS * sizeof(u64));
                }
            }
        }
        v3d_cache_clean_invalidate(g_uniforms, (size_t)f->num_uniforms * sizeof(u32));
        uni_bus = V3D_BUS(g_uniforms);
        g_uniforms_count = f->num_uniforms;
    } else {
        g_uniforms_count = 0u;
    }

    if (g_rec_variant == SHADER_REC_NV) {
        /* Broadcom V3D 2.x NV Shader State Record (Table 36, 16 bytes):
         *   [0]     flag_bits (bit 0 = FS single-threaded; bit 3 = 0 for NV screen coords)
         *   [1]     shaded_vertex_data_stride (24 B)
         *   [2]     fs_num_uniforms (ignored by V3D 2.x HW; recorded for diagnostics)
         *   [3]     fs_num_varyings (3 Gouraud / 2 Raytrace / 0 Dummy)
         *   [4..7]  fs_code_addr (bus)
         *   [8..11] fs_uniforms_addr (bus)
         *   [12..15] shaded_vertex_data_addr (bus) */
        u8 *r = g_shader_rec;
        r[0] = (u8)((g_shader_flags_override == 0xFFFFFFFFu) ? 0x01u
                                                             : g_shader_flags_override);
        r[1] = batch ? 36 : (u8)sizeof(cz_v3d_nv_vertex_t);
        r[2] = 0u;                         /* unused by V3D 2.x HW (Mesa writes 0) */
        if (batch) {
            fs_bus = V3D_BUS(batch_code + (batch->stencil ? 3 : batch->blend) * BATCH_WORDS);
            n_vary = batch->stencil ? 0 : 6;
        }
        r[3] = n_vary;
        const u32 vbus = batch ? V3D_BUS(batch->vertices) : V3D_BUS(f->verts);

        memcpy(r + 4, &fs_bus, 4);
        memcpy(r + 8, &uni_bus, 4);
        memcpy(r + 12, &vbus, 4);
        return;
    }

    /* The V3D 2.x record exactly as vc4_packet.xml lays it out (byte offsets):
     *   byte 0      flags (bit 0 single-threaded FS, bit 2 enable clipping)
     *   byte 3      fragment-shader varyings
     *   bytes 4..7  FS microcode bus address
     *   bytes 8..11 FS uniforms bus address
     *   byte 14     attribute-array select bits, byte 15 total attribute size
     * followed by one 8-byte Attribute Record per array: bus address,
     * number-of-bytes-minus-1, stride, VS/CS VPM offsets. */
    u8 *r = g_shader_rec;
    r[0] = 0x01;                       /* QPU_SHADER_FLAG_FS_SINGLE_THREAD  */
    r[2] = 0u;
    r[3] = n_vary;
    memcpy(r + 4, &fs_bus, 4);
    memcpy(r + 8, &uni_bus, 4);
    r[14] = (n_vary == 0u) ? 0u : 1u;  /* array 0 selected                 */
    r[15] = (u8)sizeof(cz_v3d_nv_vertex_t);   /* 24 B of attributes        */
    u32 vbus = V3D_BUS(f->verts);
    memcpy(r + 36, &vbus, 4);          /* attribute record after the record */
    r[40] = 23u;                       /* number of bytes minus one        */
    r[41] = (u8)sizeof(cz_v3d_nv_vertex_t); /* stride                      */
    r[42] = 0u;                        /* VS VPM offset                    */
    r[43] = 0u;                        /* CS VPM offset                    */
}

/* The fragment shader for an FX draw's `shader` word.  One that this frame
 * does not use yet makes room when all places are taken. */
static int v3d_fx_code(u32 key, u32 frame)
{
    u32 at = 0;
    for (u32 i = 0; i < V3D_FX_CODES; i++) {
        if (g_fx[i].words && g_fx[i].key == key) { g_fx[i].used = frame; return (int)i; }
        if (g_fx[i].used < g_fx[at].used) at = i;
    }
    if (g_fx[at].used == frame)
        return -CZ_ENOMEM;
    if (!g_fx[at].code && !(g_fx[at].code = cz_dma_alloc(V3D_FX_MAX_WORDS * sizeof(u64), 64)))
        return -CZ_ENOMEM;
    g_fx[at].words = v3d_fx_build(g_fx[at].code, key);
    if (g_fx[at].words > V3D_FX_MAX_WORDS) {
        CZ_LOGE("v3d", "fragment shader %08x is %u words", key, g_fx[at].words);
        g_fx[at].words = 0u;
        return -CZ_ENOMEM;
    }
    cz_dcache_clean_invalidate(g_fx[at].code, V3D_FX_MAX_WORDS * sizeof(u64));
    g_fx[at].key = key;
    g_fx[at].used = frame;
    return (int)at;
}

/* An FX draw: its own fragment shader, whose uniforms follow the vertex
 * shader's; r g b a and perhaps s t between the two. */
static int v3d_fill_fx(const cz_v3d_gl_draw_t *d, u8 *r, u32 *u, u32 frame)
{
    const bool tex = d->fx.shader & CZ_V3D_FX_TEX;
    u32 p[2] = { 0u, 0u };
    if (tex && !cz_v3d_tex_config((int)d->fx.tex, d->fx.tex_mode, p))
        return -CZ_EINVAL;
    const int at = v3d_fx_code(d->fx.shader, frame);
    if (at < 0)
        return at;
    v3d_fx_uniforms(&d->fx, p, u + V3D_FX_UNIF_AT);
    const u32 fs = V3D_BUS(g_fx[at].code), vs = V3D_BUS(g_gl_code[tex ? 4 : 3]);
    const u32 fu = V3D_BUS(u + V3D_FX_UNIF_AT);
    r[3] = tex ? 6u : 4u;
    memcpy(r + 4, &fs, 4);
    memcpy(r + 8, &fu, 4);
    memcpy(r + 16, &vs, 4);
    return 0;
}

/* GL path: one shader record and uniform stream per draw.  The record is
 * vc4_packet.xml's "Shader Record" (byte offsets): flags, FS varyings, FS
 * code / uniforms, then for the vertex and the coordinate shader the number
 * of uniforms, the attribute arrays they select, the bytes of attributes
 * and the code / uniforms addresses; the two attribute records follow (the
 * position, then normal + colour, from the same interleaved buffer). */
static int v3d_fill_gl_records(const cz_v3d_frame_t *f)
{
    const u32 frame = ++g_fx_clock;
    g_gl_draws = 0;
    const u32 vbus = f->gl_verts ? V3D_BUS(f->gl_verts) : V3D_BUS(g_verts);
    const u32 stride = (u32)sizeof(cz_v3d_gl_vertex_t);
    for (u32 i = 0; i < f->num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f->draws[i];
        u32 *u = &g_gl_unif[i * V3D_GL_UNIF_WORDS];
        const u32 nu = v3d_gl_uniforms(d, u);
        const u32 ubus = V3D_BUS(u);
        const u32 fs = V3D_BUS(f->panel_order ? g_fs_panel : g_fs_code);
        const u32 vs = V3D_BUS(g_gl_code[d->lit ? 1 : 2]);
        const u32 cs = V3D_BUS(g_gl_code[0]);
        u8 *r = &g_gl_recs[i * V3D_GL_REC_BYTES];
        memset(r, 0, V3D_GL_REC_BYTES);
        r[0] = 0x01u | 0x04u;            /* FS single-threaded, clipping on   */
        r[3] = 3u;                       /* R G B                            */
        memcpy(r + 4, &fs, 4);
        memcpy(r + 8, &ubus, 4);         /* the FS reads none                 */
        r[12] = (u8)nu;
        r[14] = 0x3u;                    /* VS: both arrays                   */
        r[15] = (u8)stride;
        memcpy(r + 16, &vs, 4);
        memcpy(r + 20, &ubus, 4);
        r[24] = (u8)V3D_GLU_POS_WORDS;
        r[26] = 0x1u;                    /* CS: the position                  */
        r[27] = 12u;
        memcpy(r + 28, &cs, 4);
        memcpy(r + 32, &ubus, 4);
        const u32 a1 = vbus + 12u;
        memcpy(r + 36, &vbus, 4);        /* x y z                             */
        r[40] = 11u;                     /* bytes - 1                         */
        r[41] = (u8)stride;
        r[42] = 0u;                      /* VS VPM offset (bytes)             */
        r[43] = 0u;                      /* CS VPM offset                     */
        memcpy(r + 44, &a1, 4);          /* normal, colour                    */
        r[48] = 23u;
        r[49] = (u8)stride;
        r[50] = 12u;
        r[51] = 0u;
        if (d->how & CZ_V3D_HOW_FX) {
            const int rc = v3d_fill_fx(d, r, u, frame);
            if (rc < 0)
                return rc;
        }
    }
    g_gl_stride = V3D_GL_UNIF_WORDS;
    g_gl_draws = f->num_draws;
    return 0;
}

/* Linked WebGL stages are emitted by the kernel compiler only. Keep all
 * fetch addresses driver-controlled. The one draw borrows the GL uniform
 * arena, with independent FIFO streams in VS, CS and FS order. */
static unsigned linked_bytes(const sl_native_t *p)
{
    return p->attribute_words ? 4u * p->attribute_words : 32u;
}

/* Serialized by the V3D lock. Derive the blend epilogue without touching
 * cached shader binaries. Only replace a known colour tail. Preserve
 * discard flags across the blend instructions and predicate both stores.
 * r2 holds packed RGBA. rb15 still holds Z. */
static u64 over_code[SL_NATIVE_WORDS + 16] __attribute__((aligned(64)));
static unsigned linked_over(const u64 *code, unsigned n, unsigned mode)
{
    if (n < 6 || mode > 3 || code[n-1] != v3d_qpu_sb_unlock() ||
        code[n-2] != v3d_qpu_nop(QPU_SIG_NONE)) return 0;
    unsigned k;
    const u64 zs = (u64)(QPU_COND_ALWAYS ^ QPU_COND_ZS) << V3D_QPU_COND_ADD_SHIFT;
    u64 predicate = 0;
    if (code[n-3] == v3d_qpu_write_tlb_color(QPU_SIG_PROG_END) &&
        code[n-4] == v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT)) k = n-4;
    else if (code[n-3] == v3d_qpu_nop(QPU_SIG_PROG_END) &&
             code[n-6] == v3d_qpu_nop(QPU_SIG_SB_WAIT)) {
        predicate = code[n-4] ^ v3d_qpu_write_tlb_color(QPU_SIG_NONE);
        if ((predicate && predicate != zs) ||
            code[n-5] != (v3d_qpu_write_tlb_z(QPU_SIG_NONE) ^ predicate)) return 0;
        k = n-6;
    }
    else return 0;
    memcpy(over_code, code, k * sizeof(u64));
    enum { N = QPU_R_NOP, MUL8 = 3, ADD8 = 6, NOT32 = 23 };
    over_code[k++] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    over_code[k++] = v3d_qpu_op1(false, QPU_OP_ADD_OR, 0, false, 2, 2, N, N, false, 0);
    over_code[k++] = v3d_qpu_nop(8); /* tile colour to r4, also separates ra0 read */
    over_code[k++] = v3d_qpu_op1(false, QPU_OP_ADD_OR, QPU_W_ACC0, false,
        QPU_MUX_A, QPU_MUX_A, 0, N, false, 0) | ((u64)3 << V3D_QPU_UNPACK_SHIFT);
    over_code[k++] = v3d_qpu_op1(false, NOT32, QPU_W_ACC1, false, 0, 0, N, N, false, 0);
    over_code[k++] = v3d_qpu_op1(true, MUL8, QPU_W_ACC1, false, 4, 1, N, N, false, 0);
    if (mode == 3) {
        over_code[k++] = v3d_qpu_ldi(QPU_W_ACC3, false, QPU_COND_ALWAYS, 0xff000000u);
        over_code[k++] = v3d_qpu_op1(false, QPU_OP_ADD_OR, QPU_W_ACC0, false, 0, 3, N, N, false, 0);
    }
    if (mode != 1)
        over_code[k++] = v3d_qpu_op1(true, MUL8, QPU_W_ACC2, false, 2, 0, N, N, false, 0);
    over_code[k++] = v3d_qpu_op1(true, ADD8, QPU_W_ACC2, false, 2, 1, N, N, false, 0);
    over_code[k++] = v3d_qpu_write_tlb_z(QPU_SIG_NONE) ^ predicate;
    over_code[k++] = v3d_qpu_write_tlb_color(QPU_SIG_PROG_END) ^ predicate;
    over_code[k++] = v3d_qpu_nop(QPU_SIG_NONE);
    over_code[k++] = v3d_qpu_sb_unlock();
    return k;
}

/* AG100-R Tables 27 and 28. The fragment shader starts with stencil
 * disabled. Insert setup after the scoreboard wait and before TLB_Z;
 * immediate writes do not perturb uniforms, conditions or live registers.
 * The compiler emits no branch targets past its final wait. */
static unsigned linked_stencil(const cz_v3d_linked_draw_t *d, const u64 *code, unsigned n)
{
    unsigned k = n;
    while (k && (code[k-1] >> 60) != QPU_SIG_SB_WAIT) --k;
    if (n < 4 || !k || k > n-3 || n + d->stencil_words + 1 > CZ_ARRAY_SIZE(over_code)) return 0;
    bool split = code[k-1] == v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT);
    if (!split && code[k-1] != v3d_qpu_nop(QPU_SIG_SB_WAIT)) return 0;
    unsigned extra = d->stencil_words + split;
    if (code != over_code) memcpy(over_code, code, k*sizeof(u64));
    memmove(over_code + k + extra, code + k, (n-k)*sizeof(u64));
    if (split) over_code[k-1] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    for (unsigned i=0; i<d->stencil_words; ++i)
        over_code[k++] = v3d_qpu_ldi(43u, false, QPU_COND_ALWAYS, d->stencil_setup[i]);
    if (split) over_code[k] = v3d_qpu_write_tlb_z(QPU_SIG_NONE);
    return n + extra;
}

static int linked_stage(const cz_v3d_linked_draw_t *d, const sl_native_code_t *s,
                        unsigned slot, unsigned offset, u8 *rec, u32 *fifo)
{
    const bool fragment = slot == 2;
    unsigned vw = d->vp_w ? d->vp_w : d->width;
    unsigned vh = d->vp_h ? d->vp_h : d->height;
    const u32 *values = fragment ? d->fragment_uniforms : d->vertex_uniforms;
    unsigned count = !fragment && d->vertex_uniform_count ? d->vertex_uniform_count : 64u;
    if (count > SL_NATIVE_VERTEX_WORDS) return -CZ_EINVAL;
    bool cleaned = false;
    unsigned planes = 0;
    if (!s->words || s->words > SL_NATIVE_WORDS || s->count > SL_NATIVE_INPUTS)
        return -CZ_EINVAL;
    for (u32 i = 0; i < s->count; i++) {
        unsigned src = s->input[i];
        if (src < count && values)
            fifo[i] = values[src];
        else if (fragment && src == SL_NATIVE_SAMPLE && d->sample_index) {
            float threshold = (d->sample_index-.5f)*.25f;
            memcpy(&fifo[i],&threshold,sizeof threshold);
        } else if (!fragment && src >= SL_NATIVE_INSTANCE && src < SL_NATIVE_INSTANCE + 32) {
            unsigned slot = src - SL_NATIVE_INSTANCE;
            if (!d->instance || !(d->program->instance_mask & (1u << slot))) return -CZ_EINVAL;
            memcpy(&fifo[i], d->instance + slot, sizeof(*fifo));
        } else if (!fragment && src >= SL_NATIVE_INDEXED && src < SL_NATIVE_INDEXED + SL_NATIVE_PICKS) {
            if (!cz_v3d_linked_pick(&s->pick[src - SL_NATIVE_INDEXED], values, count, &fifo[i]))
                return -CZ_EINVAL;
        } else if (!fragment && src >= SL_NATIVE_GATHER && src < SL_NATIVE_GATHER + SL_NATIVE_PICKS) {
            const sl_native_pick_t *pick = &s->pick[src - SL_NATIVE_GATHER];
            /* ELF submissions only supply the fixed 64-word stream. */
            if (!values || count <= 64 || pick->base >= count || !pick->stride ||
                !pick->elements || pick->elements - 1u > (count - 1u - pick->base) / pick->stride)
                return -CZ_EINVAL;
            if (!cleaned && v3d_cached(values)) {
                cz_dcache_clean(values, count * sizeof(*values));
                cleaned = true;
            }
            fifo[i] = V3D_BUS(values + pick->base);
        } else if (fragment && src >= SL_NATIVE_HDR && src < SL_NATIVE_HDR + 4*SL_NATIVE_TEXTURES) {
            unsigned j = (src-SL_NATIVE_HDR)/4, ch = (src-SL_NATIVE_HDR)%4;
            const sl_native_image_t *shape = &d->program->direct[j];
            if (!d->direct || !shape->w || !shape->h || !shape->depth ||
                (!shape->word_bytes || shape->word_bytes > 16) ||
                ch*4 >= shape->word_bytes) return -CZ_EINVAL;
            const sl_native_plane_t *plane = &d->direct[j];
            if (!plane->base || ((uintptr_t)plane->base & 3) ||
                plane->bytes != (((u64)shape->w*shape->h*shape->depth*shape->word_bytes + 3) & ~3ull))
                return -CZ_EINVAL;
            if (rec == g_gl_recs && !(planes & (1u << j)) && v3d_cached(plane->base)) {
                cz_dcache_clean(plane->base, plane->bytes);
                planes |= 1u << j;
            }
            fifo[i] = V3D_BUS(plane->base + 4*ch);
        } else if (src == SL_NATIVE_WIDTH)
            fifo[i] = v3d_f32_bits((float)vw);
        else if (src == SL_NATIVE_HEIGHT)
            fifo[i] = v3d_f32_bits((float)(fragment ? d->height : vh));
        else if (!fragment && (src == SL_NATIVE_INV_W || src == SL_NATIVE_INV_H))
            fifo[i] = v3d_f32_bits(1.f / (src == SL_NATIVE_INV_W ? vw : vh));
        else if (fragment && src >= SL_NATIVE_TEX0 && src < SL_NATIVE_INV_W &&
                 !((src - SL_NATIVE_TEX0) & 1u) && d->texture &&
                 i + 1 < s->count && s->input[i + 1] == src + 1) {
            unsigned index = (src - SL_NATIVE_TEX0) / 2;
            if (index >= (d->texture_count ? d->texture_count : 1)) return -CZ_EINVAL;
            const cz_v3d_batch_t *t = d->texture + index;
            fifo[i] = V3D_BUS(batch_atlas + linked_offset[index] / sizeof(u32)) |
                      ((u32)t->cube << 9) | t->last_level;
            fifo[++i] = (t->height << 20) | (t->width << 8) | t->mode;
            if (t->cube) {
                if (i + 1 >= s->count || s->input[i + 1] != SL_NATIVE_CUBE_STRIDE)
                    return -CZ_EINVAL;
                fifo[++i] = (1u << 30) | linked_stride[index];
            }
        } else {
            return -CZ_EINVAL;
        }
    }
    u8 *r = rec + offset;
    cl_p32(r, 8, V3D_BUS(fifo));
    if (rec != g_gl_recs) return 0;   /* common shader and attribute setup copied */
    const u64 *code = s->code;
    unsigned words = s->words;
    if (fragment && d->source_over) {
        words = linked_over(code, words, d->source_over);
        if (!words) return -CZ_ENOSYS;
        code = over_code;
    }
    if (fragment && d->stencil_words) {
        words = linked_stencil(d, code, words);
        if (!words) return -CZ_ENOSYS;
        code = over_code;
    }
    if (v3d_cached(code))
        cz_dcache_clean(code, words * sizeof(*code));
    if (!fragment) {
        r[0] = (u8)s->count;
        r[2] = 1;                      /* select the sole attribute */
        r[3] = (u8)linked_bytes(d->program);
    }
    cl_p32(r, 4, V3D_BUS(code));
    return 0;
}

/* Shared clip-space vertices leave only the viewport in the two vertex
 * FIFOs. The fragment stage may still take a contiguous uniform slice.
 * All other token streams require the full resolver for each range. */
static bool linked_simple_fifos(const sl_native_t *p)
{
    if (p->vs.count != 2 || p->cs.count != 2 ||
        p->vs.input[0] != SL_NATIVE_WIDTH || p->vs.input[1] != SL_NATIVE_HEIGHT ||
        p->cs.input[0] != SL_NATIVE_WIDTH || p->cs.input[1] != SL_NATIVE_HEIGHT ||
        !p->fs.count || p->fs.count > 64 || p->fs.input[0] > 64 - p->fs.count)
        return false;
    for (unsigned i = 1; i < p->fs.count; ++i)
        if (p->fs.input[i] != p->fs.input[0] + i) return false;
    return true;
}

static int linked_record(const cz_v3d_linked_draw_t *d)
{
    _Static_assert(3 * SL_NATIVE_INPUTS <= CZ_V3D_LINKED_FIFO_WORDS,
                   "linked uniform streams");
    _Static_assert(CZ_V3D_LINKED_MAX_RANGES <= CZ_V3D_GL_MAX_DRAWS, "shader records");
    g_gl_draws = 0;
    const sl_native_t *p = d->program;
    unsigned bytes = linked_bytes(p);
    unsigned stride = d->vertex_stride ? d->vertex_stride : 32;
    /* Preserve the diagnostic layout of a single draw. Multiple ranges
     * share this same DMA pool, with compact, 16-byte aligned FIFOs. */
    unsigned n = d->range_count ? d->range_count : 1;
    unsigned vs = d->range_count ? cz_v3d_linked_stage_stride(&p->vs) : SL_NATIVE_INPUTS;
    unsigned cs = d->range_count ? cz_v3d_linked_stage_stride(&p->cs) : SL_NATIVE_INPUTS;
    unsigned fs = d->range_count ? cz_v3d_linked_stage_stride(&p->fs) : SL_NATIVE_INPUTS;
    g_gl_stride = vs + cs + fs;
    cz_v3d_linked_draw_t draw = *d;
    for (unsigned i = 0; i < n; ++i) {
        u8 *r = g_gl_recs + i * V3D_GL_REC_BYTES;
        u32 *fifo = g_gl_unif + i * g_gl_stride;
        if (!i) {
            memset(r, 0, V3D_GL_REC_BYTES);
            r[0] = 0x05u;              /* single-threaded FS, clip enabled */
            r[3] = (u8)p->vary;
            cl_p32(r, 36, V3D_BUS(d->vertices));
            r[40] = (u8)(bytes - 1);
            r[41] = (u8)stride;
        } else {
            memcpy(r, g_gl_recs, V3D_GL_REC_BYTES);
        }
        if (d->range_count) {
            draw.vertex_uniforms = d->ranges[i].vertex_uniforms;
            draw.fragment_uniforms = d->ranges[i].fragment_uniforms;
        }
        int rc = linked_stage(&draw, &p->vs, 0, 12, r, fifo);
        if (!rc) rc = linked_stage(&draw, &p->cs, 1, 24, r, fifo + vs);
        if (!rc) rc = linked_stage(&draw, &p->fs, 2, 0, r, fifo + vs + cs);
        if (rc) return rc;
        /* The first range validated all three stages, adapted the FS tail
         * and cleaned the code. Patch FIFO addresses in cached memory so
         * subsequent records never read back from the uncached DMA pool. */
        if (!i && n > 1 && linked_simple_fifos(p)) {
            u32 record[V3D_GL_REC_BYTES / sizeof(u32)];
            memcpy(record, g_gl_recs, sizeof(record));
            u32 width = v3d_f32_bits((float)(d->vp_w ? d->vp_w : d->width));
            u32 height = v3d_f32_bits((float)(d->vp_h ? d->vp_h : d->height));
            for (unsigned j = 1; j < n; ++j) {
                const u32 *values = d->ranges[j].fragment_uniforms;
                if (!values) return -CZ_EINVAL;
                u32 *u = g_gl_unif + j * g_gl_stride;
                u[0] = u[vs] = width;
                u[1] = u[vs+1] = height;
                memcpy(u + vs + cs, values + p->fs.input[0], p->fs.count * sizeof(u32));
                record[20/4] = V3D_BUS(u);
                record[32/4] = V3D_BUS(u + vs);
                record[8/4] = V3D_BUS(u + vs + cs);
                memcpy(g_gl_recs + j * V3D_GL_REC_BYTES, record, sizeof(record));
            }
            break;
        }
    }
    unsigned vertices = d->indices ? d->vertex_count : d->count;
    if (v3d_cached(d->vertices))
        cz_dcache_clean(d->vertices, (size_t)(vertices - 1) * stride + bytes);
    if (d->indices && v3d_cached(d->indices))
        cz_dcache_clean(d->indices, d->count * sizeof(*d->indices));
    g_gl_draws = n;
    return 0;
}

/* ---- cache flush before a pass (vc4_gem.c vc4_flush_caches()) ------------ */
static void v3d_flush_caches(void)
{
    v3d_wr(R_L2CACTL, L2CCLR | L2CENA);
    v3d_wr(R_SLCACTL, 0x0f0f0f0fu);   /* ICC|UCC|T0CC|T1CC on all slices */
    v3d_dsb();
}

/* ---- running one control list ------------------------------------------- */
static u32 pass_counter(bool binning) { return v3d_rd(binning ? R_BFC : R_RFC); }

/* Completion looks the way Linux's interrupt handler reads it (vc4_gem.c): the
 * thread leaves RUN state once its control list reached the end.  We accept
 * either the frame counter moving, or the list being finished (CTnCA == CTnEA
 * with RUN cleared and the thread idle in PCS), so a cold first pass that
 * needs more than a few milliseconds still counts.  We never busy-spin: the
 * scheduler runs between the probes. */
static bool pass_finished(bool binning, u32 before)
{
    const u32 cs = v3d_rd(binning ? R_CT0CS : R_CT1CS);
    const u32 pcs = v3d_rd(R_PCS);
    const u32 ca = v3d_rd(binning ? R_CT0CA : R_CT1CA);
    const u32 ea = v3d_rd(binning ? R_CT0EA : R_CT1EA);
    if (pass_counter(binning) != before)
        return true;
    const bool busy = binning ? ((pcs & (BMACTIVE | BMBUSY)) != 0u)
                              : ((pcs & (RMACTIVE | RMBUSY)) != 0u);
    return !busy && !(cs & CT_RUN) && !(cs & CT_SEMA) && ca == ea;
}

#ifndef CZ_V3D_HOST_TEST
/* Only wakes the waiting thread: the bits are cleared, the time noted. */
static void v3d_isr(int irq, void *arg)
{
    (void)irq; (void)arg;
    const u32 one = probe_source;
    const u32 st = v3d_rd(R_INTCTL) & (one ? one : (INT_FLDONE | INT_FRDONE));
    if (!st) return;
    if (one) v3d_wr(R_INTDIS, one);
    v3d_wr(R_INTCTL, st);
    v3d_dsb();
    const u64 now = cz_time_us();
    g_irq_count++;
    if (st & INT_FLDONE) {
        g_pass_done_us[0] = now;
        cz_sem_post(&g_pass_sem[0]);
    }
    if (st & INT_FRDONE) {
        g_pass_done_us[1] = now;
        cz_sem_post(&g_pass_sem[1]);
    }
}
#endif

/* Before a pass: no stale pending bit or semaphore count from an earlier one. */
static void v3d_arm_pass(bool binning)
{
#ifndef CZ_V3D_HOST_TEST
    if (!irq_for_pass(binning))
        return;
    cz_sem_t *s = &g_pass_sem[binning ? 0 : 1];
    v3d_wr(R_INTCTL, binning ? INT_FLDONE : INT_FRDONE);
    v3d_dsb();
    while (cz_sem_wait(s, 0) == 0) {
    }
    if (probe_source) {
        v3d_wr(R_INTENA, probe_source);
        v3d_dsb();
    }
#else
    (void)binning;
#endif
}

/* Hands the binner the next overflow chunk (allocated the first time it is
 * needed, then kept); false when there is none left to give. */
static bool v3d_binpool_feed(void)
{
    if (g_binpool_used >= V3D_BINPOOL_MAX)
        return false;
    u8 **c = &g_binpool[g_binpool_used];
    if (!*c)
        *c = cz_dma_alloc(V3D_BINPOOL_BYTES, 4096);
    if (!*c)
        return false;
    g_binpool_used++;
    if (g_binpool_used > g_binpool_peak)
        g_binpool_peak = g_binpool_used;
    v3d_wr(R_BPOA, V3D_BUS(*c));
    v3d_wr(R_BPOS, V3D_BINPOOL_BYTES);
    v3d_dsb();
    return true;
}

/* During binning: a binner that ran out of memory gets more.  false when it
 * is out of memory and nothing is left: the pass will not end. */
static bool v3d_bin_keep_going(bool binning)
{
    if (!binning || !(v3d_rd(R_PCS) & PCS_BMOOM))
        return true;
    if (v3d_binpool_feed())
        return true;
    CZ_LOGE("v3d", "binner out of memory (%u MiB of overflow used)",
            (unsigned)(g_binpool_used * (V3D_BINPOOL_BYTES >> 20)));
    return false;
}

/* Keep the firmware's partition for the lifetime of the engine. Moving
 * VPMBASE around user jobs corrupted the next vertex fetches on VC4. */
static u32 firmware_vpm;

/* After a pass that never ended: switch the V3D off and on through the
 * firmware and set it up again, so that one bad frame does not leave the
 * engine wedged (resetting the control-list thread does not clear a binner
 * stopped for memory). */
static void v3d_recover(void)
{
#ifndef CZ_V3D_HOST_TEST
    u32 en = 0;
    (void)cz_mbox_call_tag(MBOX_TAG_ENABLE_QPU, &en, 4, 4);
    en = 1;
    (void)cz_mbox_call_tag(MBOX_TAG_ENABLE_QPU, &en, 4, 4);
    v3d_wr(R_L2CACTL, L2CENA);
    firmware_vpm = v3d_rd(R_VPMBASE) & 31u;
    v3d_wr(R_INTDIS, ~0u);
    v3d_wr(R_INTCTL, ~0u);
    if (g_irq_on)
        v3d_wr(R_INTENA, INT_FLDONE | INT_FRDONE);
    v3d_dsb();
    CZ_LOGW("v3d", "engine reset after a pass that did not end");
#endif
}

/* Time the V3D has worked, with the pass that runs now (g_busy_from != 0). */
static u64 g_busy_us, g_busy_from, g_busy_end_us;
u64 cz_v3d_busy_us(void)
{
    const u64 from = g_busy_from;
    return g_busy_us + (from ? cz_time_us() - from : 0u);
}

/* Waits for one pass; *pass_us gets the time from t_start to its completion. */
static int v3d_wait_end(bool binning, u32 before, u64 t_start, u32 *pass_us,
                        cz_v3d_pass_wait_t *wait)
{
    const u64 dl = cz_time_ms() + V3D_WAIT_MS;
#ifndef CZ_V3D_HOST_TEST
    if (irq_for_pass(binning)) {
        wait->irq_wait = true;
        const int k = binning ? 0 : 1;
        while (cz_time_ms() < dl) {
            if (!v3d_bin_keep_going(binning))
                goto timeout;
            if (cz_sem_wait(&g_pass_sem[k], V3D_IRQ_CHECK_MS) == 0) {
                *pass_us = (u32)(g_pass_done_us[k] - t_start);
                g_stats.irq = true;
                return 0;
            }
            if (pass_finished(binning, before)) {
                /* done, but no interrupt: not routed to the ARM after all? */
                if (g_irq_count == 0u && ++g_irq_misses >= V3D_IRQ_GIVE_UP) {
                    CZ_LOGW("v3d", "no V3D interrupt seen: completion by polling");
                    v3d_wr(R_INTDIS, INT_FLDONE | INT_FRDONE);
                    g_irq_on = false;
                    g_info.irq = false;
                }
                *pass_us = (u32)(cz_time_us() - t_start);
                return 0;
            }
        }
        goto timeout;
    }
#endif
    /* Polling: sleep through 7/8 of what the last pass of this kind took in
     * one go, then look again after 1/32 of the time spent so far (10..500
     * us): a few wakeups per pass, never a busy spin.  A pass that was
     * already done at the first look may have been overslept (a lighter
     * scene follows a heavy one), so the guess is dropped and the next pass
     * is measured from the start; otherwise it becomes the time measured.  The frame counter counts from the start; the
     * idle-engine picture only after 200 us, once the engine has surely
     * picked the list up. */
    u32 *pred = &g_pass_pred_us[g_pass_slot][binning ? 0 : 1];
    u32 *pvc = &g_pass_pred_vc[g_pass_slot][binning ? 0 : 1];
    /* a frame with fewer vertices than the one measured gets a shorter
     * sleep (a 100-triangle frame after a 21K-triangle one slept 98 ms) */
    u32 guess = *pred;
    if (g_pass_vc < *pvc)
        guess = (u32)((u64)guess * g_pass_vc / *pvc);
    const u32 first = guess - guess / 8u;
    bool slept = false;
    if (first > 20u) {
        wait->predicted_sleep_us = wait->requested_us = first;
        ++wait->sleeps;
        cz_sleep_us(first);
        slept = true;
    }
    for (bool first_look = true; cz_time_ms() < dl; first_look = false) {
        const u64 el = cz_time_us() - t_start;
        if (!v3d_bin_keep_going(binning))
            break;
        if (first_look) wait->first_check_us = (u32)el;
        ++wait->checks;
        if (pass_counter(binning) != before || (el > 200u && pass_finished(binning, before))) {
            *pass_us = (u32)(cz_time_us() - t_start);
            *pred = (slept && first_look) ? 0u : *pass_us;
            *pvc = g_pass_vc;
            return 0;
        }
        u64 step = el / 32u;
        u32 delay = step < 10u ? 10u : step > 500u ? 500u : (u32)step;
        ++wait->sleeps;
        wait->requested_us += delay;
        cz_sleep_us(delay);
    }
#ifndef CZ_V3D_HOST_TEST
timeout:
#endif
    CZ_LOGE("v3d", "%s timeout: CT%uCS=0x%x PCS=0x%x ERRSTAT=0x%x CA=%x EA=%x",
            binning ? "bin" : "render", binning ? 0u : 1u,
            v3d_rd(binning ? R_CT0CS : R_CT1CS), v3d_rd(R_PCS),
            v3d_rd(R_ERRSTAT),
            v3d_rd(binning ? R_CT0CA : R_CT1CA),
            v3d_rd(binning ? R_CT0EA : R_CT1EA));
    v3d_wr(binning ? R_CT0CS : R_CT1CS, CT_RESET);
    v3d_dsb();
    v3d_recover();
    return -CZ_ETIMEDOUT;
}

static int v3d_wait_pass(bool binning, u32 before, u64 t_start, u32 *pass_us)
{
    g_busy_from = t_start;
    /* Only publish complete attempts. Readers see the preceding pair while
     * either pass is sleeping. A bin timeout leaves render unattempted. */
    if (binning) g_pending_waits = (cz_v3d_wait_stats_t){0};
    cz_v3d_pass_wait_t *wait = binning ? &g_pending_waits.bin : &g_pending_waits.render;
    wait->attempted = true;
    const int rc = v3d_wait_end(binning, before, t_start, pass_us, wait);
    g_busy_end_us = cz_time_us();
    wait->result = rc;
    wait->elapsed_us = (u32)(g_busy_end_us - t_start);
    if (!binning || rc < 0) g_waits = g_pending_waits;
    g_busy_from = 0;
    g_busy_us += g_busy_end_us - t_start;
    return rc;
}

static void v3d_start_pass(bool binning, u32 bus_start, u32 bus_end)
{
    /* Writing the end address starts the job (Linux vc4_gem.c submit_cl()). */
    if (binning) {
        v3d_wr(R_CT0CA, bus_start);
        v3d_dsb();
        v3d_wr(R_CT0EA, bus_end);
    } else {
        v3d_wr(R_CT1CA, bus_start);
        v3d_dsb();
        v3d_wr(R_CT1EA, bus_end);
    }
    v3d_dsb();
}
/* Configuration bits byte 0: forward (1) and reverse (2) faces, and what is
 * forward: 4 is clockwise as the chip counts it.  Its Y points down, so that is
 * OpenGL's counter-clockwise.  Byte 1: Z update and the
 * comparison (LEQUAL 3, or ALWAYS 7 without a depth test: 0 is NEVER and
 * drops every fragment); byte 2: early-Z on and kept up to date, when switched
 * on and the draw tests the depth.  A draw without a depth test changes no Z, so
 * what early-Z knows stays true for the draws after it. */
static void v3d_bcl_config(v3d_cl_t *cl, bool depth_test, bool cull_back, u32 func, bool early, bool msaa4)
{
    u32 cb0 = 1u << 0 | CONFIG_CW | (msaa4 ? 1u << 6 : 0);
    if (!cull_back)
        cb0 |= 1u << 1;
    const u32 cb1 = depth_test ? ((1u << 7) | (func << 4)) : (7u << 4);
    u8 *cb = cl_pkt(cl, PK_CONFIG_BITS, 3);
    cl_p8(cb, 0, (u8)cb0);
    cl_p8(cb, 1, (u8)cb1);
    cl_p8(cb, 2, early && depth_test ? 3u : 0u);
}

/* The same for an FX draw, which says each of these itself. */
static void v3d_bcl_fx_config(v3d_cl_t *cl, const cz_v3d_gl_fx_t *x, bool msaa4)
{
    u8 *cb = cl_pkt(cl, PK_CONFIG_BITS, 3);
    cl_p8(cb, 0, (u8)((x->faces & 3u) | CONFIG_CW | (x->offset ? 8u : 0u) | (msaa4 ? 64u : 0u)));
    cl_p8(cb, 1, (u8)((x->zwrite ? 0x80u : 0u) | (x->zfunc & 7u) << 4));
    cl_p8(cb, 2, 0u);
    if (!x->offset)
        return;
    u8 *o = cl_pkt(cl, PK_DEPTH_OFFSET, 4);         /* the top halves of floats */
    cl_p16(o, 0, v3d_f32_bits(x->offs[0]) >> 16);
    cl_p16(o, 2, v3d_f32_bits(x->offs[1]) >> 16);
}

/* What a draw may paint: OpenGL clips to the viewport, the hardware's
 * clipper only to the depth range. */
static void v3d_draw_window(const cz_v3d_gl_draw_t *d, int w, int h, i32 out[4])
{
    i32 x0, y0, x1, y1;
    if (d->how & CZ_V3D_HOW_FX) {
        x0 = d->fx.clip[0]; y0 = d->fx.clip[1];
        x1 = x0 + d->fx.clip[2]; y1 = y0 + d->fx.clip[3];
    } else {
        x0 = (i32)floorf(d->vp[0]); y0 = (i32)floorf(d->vp[1]);
        x1 = (i32)ceilf(d->vp[0] + d->vp[2]); y1 = (i32)ceilf(d->vp[1] + d->vp[3]);
    }
    x0 = CZ_CLAMP(x0, 0, w); y0 = CZ_CLAMP(y0, 0, h);
    x1 = CZ_CLAMP(x1, x0, w); y1 = CZ_CLAMP(y1, y0, h);
    out[0] = x0; out[1] = y0; out[2] = x1 - x0; out[3] = y1 - y0;
}

static void cl_pf(u8 *b, u32 off, float v) { if (b) memcpy(b + off, &v, 4); }

/* The GL path: per draw its state, its shader record and its vertex range.
 * The screen position the shaders write is relative to the viewport centre
 * (Viewport Offset); the clipper uses the same scales for the vertices it
 * makes when it cuts a triangle at the near plane. */
static void v3d_bcl_gl_draws(v3d_cl_t *cl, const cz_v3d_frame_t *f,
                             const cz_v3d_linked_draw_t *linked)
{
    i32 window[4] = { 0, 0, f->w, f->h };           /* v3d_build_bcl() set it */
    bool early = g_early_z;
    for (u32 i = 0; i < f->num_draws; i++)
        early &= !(f->draws[i].how & CZ_V3D_HOW_FX);    /* these leave its Z behind */
    for (u32 i = 0; i < f->num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f->draws[i];
        i32 win[4];
        v3d_draw_window(d, f->w, f->h, win);
        if (!win[2] || !win[3])
            continue;                               /* all of it is outside   */
        if (memcmp(win, window, sizeof(win))) {
            u8 *cw = cl_pkt(cl, PK_CLIP_WINDOW, 8);
            for (u32 k = 0; k < 4u; k++)
                cl_p16(cw, 2u * k, (u32)win[k]);
            memcpy(window, win, sizeof(win));
        }
        if (d->how & CZ_V3D_HOW_FX)
            v3d_bcl_fx_config(cl, &d->fx, f->msaa4);
        else
            v3d_bcl_config(cl, d->depth_test, d->cull_back, d->how & CZ_V3D_HOW_LESS ? 1u : 3u, early, false);
        u8 *vp = cl_pkt(cl, PK_VIEWPORT_OFFSET, 4);
        cl_p16(vp, 0, (u32)(i32)((d->vp[0] + d->vp[2] * 0.5f) * 16.0f) & 0xffffu);
        cl_p16(vp, 2, (u32)(i32)((d->vp[1] + d->vp[3] * 0.5f) * 16.0f) & 0xffffu);
        u8 *xy = cl_pkt(cl, PK_CLIPPER_XY, 8);
        cl_pf(xy, 0, d->vp[2] * 8.0f);
        cl_pf(xy, 4, d->vp[3] * -8.0f);
        u8 *z = cl_pkt(cl, PK_CLIPPER_Z, 8);
        cl_pf(z, 0, 0.5f);               /* offset, then scale */
        cl_pf(z, 4, 0.5f);
        /* Linked ranges need only another record and primitive. In
         * particular do not restart binning, clear tiles or reset depth. */
        unsigned n = linked ? linked->range_count : 0;
        unsigned first = d->first;
        if (n && !linked->indices) {
            /* These two packets have no reserved bytes. Emit every field
             * once, without first clearing the payload or reading the one
             * known attribute selector back from the DMA record. */
            enum { PAIR_BYTES = 5 + 10 };
            if (!cl_space(cl, n * PAIR_BYTES)) return;
            u8 *dst = cl->p + cl->pos;
            for (unsigned j = 0; j < n; ++j, dst += PAIR_BYTES) {
                unsigned count = linked->ranges[j].count;
                dst[0] = PK_SHADER_STATE_GL;
                cl_p32(dst, 1, V3D_BUS(g_gl_recs + (i+j) * V3D_GL_REC_BYTES) | 1u);
                dst[5] = PK_ARRAY_PRIM;
                dst[6] = (u8)d->mode;
                cl_p32(dst, 7, count);
                cl_p32(dst, 11, first);
                first += count;
            }
            cl->pos += n * PAIR_BYTES;
            continue;
        }
        for (unsigned j = 0; j < (n ? n : 1); ++j) {
            unsigned count = n ? linked->ranges[j].count : d->count;
            u8 *sh = cl_pkt(cl, PK_SHADER_STATE_GL, 4);
            const u8 *rec = &g_gl_recs[(i + j) * V3D_GL_REC_BYTES];
            /* VS selects all arrays, mask 1 for linked or 3 for fixed. */
            cl_p32(sh, 0, V3D_BUS(rec) | (rec[14] == 1 ? 1u : 2u));
            if (linked && linked->indices) {
                /* VC4 Indexed Primitive List, 16-bit indices. Keep the same
                 * vertex base for every shader record and advance the list. */
                u8 *ip = cl_pkt(cl, PK_INDEX_PRIM, 13);
                cl_p8(ip, 0, (u8)(d->mode | 0x10u));
                cl_p32(ip, 1, count);
                cl_p32(ip, 5, V3D_BUS(linked->indices + first));
                cl_p32(ip, 9, linked->vertex_count - 1);
            } else {
                u8 *ap = cl_pkt(cl, PK_ARRAY_PRIM, 9);
                cl_p8(ap, 0, (u8)d->mode);
                cl_p32(ap, 1, count);
                cl_p32(ap, 5, first);
            }
            first += count;
        }
    }
}

/* ---- pass 1: the binning control list ------------------------------------ */
static void v3d_build_bcl(v3d_cl_t *cl, const cz_v3d_frame_t *f,
                          u32 tiles_x, u32 tiles_y, const cz_v3d_batch_t *batch,
                          const cz_v3d_linked_draw_t *linked)
{
    /* only the part this frame can use: the memory is not cached */
    unsigned records = linked && linked->range_count ? linked->range_count : f->num_draws;
    cl_reset(cl, g_bcl, f->draws ? 4096u + records * V3D_GL_BCL_BYTES : 4096u);

    /* Tile Binning Mode Configuration.  Field offsets are vc4_packet.xml's,
     * counted from the payload that follows the code byte: tile allocation
     * memory at bits 0..31 and its size at 32..63, the TSDA address at 64..95,
     * tiles_x at 96, tiles_y at 104 and the flags byte at 112 (auto-initialise
     * the TSDA; initial block 32 B, allocation block 128 B). */
    u8 *bc = cl_pkt(cl, PK_TILE_BIN_CFG, 15);
    cl_p32(bc, 0, V3D_BUS(g_tiles) + g_tile_alloc_off);
    cl_p32(bc, 4, g_tiles_bytes - g_tile_alloc_off);
    cl_p32(bc, 8, V3D_BUS(g_tiles));
    cl_p8(bc, 12, (u8)tiles_x);
    cl_p8(bc, 13, (u8)tiles_y);
    cl_pbits(bc, 112, 8, (1ull << 2) | (2ull << 5) | f->msaa4);

    /* Start Tile Binning MUST immediately follow Tile Binning Mode Config. */
    cl_pkt(cl, PK_START_BINNING, 0);

    /* Clip Window (0, 0, w, h): x 15:0, y 31:16, width 47:32, height 63:48. */
    u8 *cw = cl_pkt(cl, PK_CLIP_WINDOW, 8);
    cl_p16(cw, 0, batch ? batch->x : 0u);
    cl_p16(cw, 2, batch ? batch->y : 0u);
    cl_p16(cw, 4, batch ? batch->w : (u32)f->w);
    cl_p16(cw, 6, batch ? batch->h : (u32)f->h);

    /* Viewport Offset = (0, 0) because NV vertices are already in 12.4 screen coords. */
    u8 *vp = cl_pkt(cl, PK_VIEWPORT_OFFSET, 4);
    cl_p16(vp, 0, 0u);
    cl_p16(vp, 2, 0u);

    if (f->draws) {
        if (linked && linked->line_width > 0)
            cl_pf(cl_pkt(cl, PK_LINE_WIDTH, 4), 0, linked->line_width);
        v3d_bcl_gl_draws(cl, f, linked);
        cl_pkt(cl, PK_FLUSH_ALL, 0);
        if (f->wait_semaphore)
            cl_pkt(cl, PK_INC_SEMAPHORE, 0);
        cl_pkt(cl, PK_HALT, 0);
        return;
    }

    /* (ALWAYS without a depth test: seen on the device, NEVER made the
     * full-screen raytrace quad store only the clear colour.) */
    v3d_bcl_config(cl, f->depth_test, f->cull_back, 3u, g_early_z, f->msaa4);

    /* Shader state: the record address in bits 31:4 and the number of
     * attribute arrays in bits 2..0 (vc4_packet.xml Shader State packets). */
    const u32 rec_bus = V3D_BUS(g_shader_rec);
    u8 *sh = cl_pkt(cl, (g_rec_variant == SHADER_REC_V3D2) ? PK_SHADER_STATE_GL
                                                           : PK_SHADER_STATE_NV, 4);
    cl_p32(sh, 0, (g_rec_variant == SHADER_REC_V3D2)
               ? (rec_bus | 1u)        /* one attribute array follows       */
               : rec_bus);

    /* Vertex Array Primitives: mode in bits 0..3, length in bits 8..39, first
     * vertex in bits 40..71. */
    if (!f->no_prims) {
        u8 *ap = cl_pkt(cl, PK_ARRAY_PRIM, 9);
        cl_p8(ap, 0, (u8)f->mode);
        cl_p32(ap, 1, f->count);
        cl_p32(ap, 5, 0u);
    }

    cl_pkt(cl, PK_FLUSH_ALL, 0);
    if (f->wait_semaphore)
        cl_pkt(cl, PK_INC_SEMAPHORE, 0);
    cl_pkt(cl, PK_HALT, 0);
}

/* ---- pass 2: the rendering control list ---------------------------------- */
static u32 v3d_build_rcl(v3d_cl_t *cl, const cz_v3d_frame_t *f,
                          u32 tiles_x, u32 tiles_y, const cz_v3d_batch_t *batch,
                          const cz_v3d_linked_draw_t *linked)
{
    float *depth_out = linked && linked->depth ? linked->depth_out : NULL;
    const bool rgba = linked && linked->rgba;
    const bool retain = (batch && batch->retain) || (linked && linked->retain);
    cl_reset(cl, g_rcl, 4096);

    if (!f->minimal_rcl) {
        /* Before the configuration: after it, the device used the clear
         * colour of the frame before (and its Z: the first frame after a
         * power-on was empty).
         * Clear Colors: RGB565 -> ABGR8888 (R in bits 7:0, G in 15:8, B in 23:16, A in 31:24). */
        /* panel_order: the swapped value, as the shader writes it
         * (v3d_fs_gouraud_panel_build) */
        const u32 c = f->panel_order ? (u32)(u16)((f->clear_rgb565 >> 8) | (f->clear_rgb565 << 8))
                                     : (u32)f->clear_rgb565;
        const u32 r5 = (c >> 11) & 0x1fu, g6 = (c >> 5) & 0x3fu, b5 = c & 0x1fu;
        /* the top bits again below: the store rounds this to the same value,
         * and white (31) without them to 30 */
        const u32 r8 = (r5 << 3) | r5 >> 2;
        const u32 g8 = (g6 << 2) | g6 >> 4;
        const u32 b8 = (b5 << 3) | b5 >> 2;
        const u32 clear_rgba = rgba ? linked->clear_rgba : r8 | (g8 << 8) | (b8 << 16) | (0xffu << 24);
        u8 *cc = cl_pkt(cl, PK_CLEAR_COLORS, 13);
        cl_p32(cc, 0, clear_rgba);
        cl_p32(cc, 4, clear_rgba);
        cl_p32(cc, 8, batch && batch->stencil ? 0u : 0x00ffffffu);
        cl_p8(cc, 12, batch && batch->stencil ? batch->initial : 0u);
    }

    u8 *tr = cl_pkt(cl, PK_TILE_RENDER_CFG, 10);
    cl_p32(tr, 0, g_target ? V3D_BUS(g_target) : V3D_BUS(f->out_rgb565));
    cl_p16(tr, 4, (u32)f->w);
    cl_p16(tr, 6, (u32)f->h);
    /* Linear BGR565 (bits 3:2 = 2 = BGR565 non-dithered, bits 7:6 = 0 = Linear). */
    /* Bit 11 turns early-Z off; bit 10, its direction, stays 0: nearer is less. */
    /* A target: RGBA8888 (1) in "T" tiles (bits 7:6 = 1), the TMU's layout. */
    cl_pbits(tr, 64, 16, (g_target ? 1ull << 2 | 1ull << 6 : rgba ? 1ull << 2 : 2ull << 2) | (g_early_z ? 0ull : 1ull << 11) | f->msaa4);

    if (!f->minimal_rcl) {
        u8 *tc0 = cl_pkt(cl, PK_TILE_COORDS, 2);
        cl_p8(tc0, 0, 0u);
        cl_p8(tc0, 1, 0u);
        u8 *sn = cl_pkt(cl, PK_STORE_GENERAL, 6);
        cl_pbits(sn, 0, 3, 0ull);              /* buffer to store: None      */
        cl_pbits(sn, 13, 3, 0ull);             /* allow clear to take effect */
        cl_p32(sn, 2, 0u);
    }

    /* The renderer normally waits for the binner with WAIT_ON_SEMAPHORE.  On
     * this chip that packet wedges the render thread (measured on hardware:
     * CT1CA stops right after it), while our submit already waits for the
     * binning pass to finish before starting the renderer - so the wait is
     * off unless f->wait_semaphore asks for it explicitly. */
    if (f->wait_semaphore)
        cl_pkt(cl, PK_WAIT_SEMAPHORE, 0);      /* opt-in only */

    /* A retained draw need only load, execute and store the tiles touched
     * by the hardware clip window. Binning still uses the full target grid:
     * the branch offset below must retain its original row pitch. A clear
     * draw must store even untouched tiles to publish the background. */
    u32 x0 = 0, y0 = 0, x1 = tiles_x, y1 = tiles_y;
    if (retain && (batch || (linked->clip_w && (!depth_out || linked->reload_depth)))) {
        u32 x = batch ? batch->x : linked->clip_x;
        u32 y = batch ? batch->y : linked->clip_y;
        u32 w = batch ? batch->w : linked->clip_w;
        u32 h = batch ? batch->h : linked->clip_h;
        /* Retained paths are single-sample, with validated nonempty boxes. */
        x0 = x / V3D_TILE_PX;
        y0 = y / V3D_TILE_PX;
        x1 = (x + w + V3D_TILE_PX - 1) / V3D_TILE_PX;
        y1 = (y + h + V3D_TILE_PX - 1) / V3D_TILE_PX;
    }
    const u32 total = (x1 - x0) * (y1 - y0);
    u32 n = 0;
    for (u32 ty = y0; ty < y1; ty++) {
        for (u32 tx = x0; tx < x1; tx++, n++) {
            if (retain) {
                /* AG100-R p. 66: loads precede tile coordinates. Read the
                 * previous resolved colour tile before compositing on it. */
                u8 *load = cl_pkt(cl, PK_LOAD_GENERAL, 6);
                cl_pbits(load, 0, 3, VC4_LSBUFFER_COLOR);
                /* AG100-R table 38: RGBA is 0 for general loads,
                 * but 1 in the tile rendering mode configuration. */
                cl_pbits(load, 8, 2, rgba ? 0u : 2u);
                cl_p32(load, 2, V3D_BUS(f->out_rgb565));
            }
            if (linked && linked->reload_depth) {
                if (retain) {
                    /* A second general load needs a tile boundary. Store
                     * NONE with all clears inhibited to preserve colour. */
                    u8 *xy = cl_pkt(cl, PK_TILE_COORDS, 2);
                    cl_p8(xy, 0, (u8)tx);
                    cl_p8(xy, 1, (u8)ty);
                    u8 *keep = cl_pkt(cl, PK_STORE_GENERAL, 6);
                    cl_pbits(keep, 13, 3, 7u);
                }
                u8 *load = cl_pkt(cl, PK_LOAD_GENERAL, 6);
                cl_pbits(load, 0, 3, 2u);
                cl_p32(load, 2, V3D_BUS(depth_out));
            }
            u8 *tc = cl_pkt(cl, PK_TILE_COORDS, 2);
            cl_p8(tc, 0, (u8)tx);              /* column in bits 0..7        */
            cl_p8(tc, 1, (u8)ty);              /* row in bits 8..15          */

            if (!f->no_branch) {
                u8 *br = cl_pkt(cl, PK_BRANCH_SUB, 4);
                cl_p32(br, 0, V3D_BUS(g_tiles) + g_tile_alloc_off +
                              (ty * tiles_x + tx) * V3D_TILE_ENTRY_BYTES);
            }

            /* Store Tile Buffer General.  The packet reads its address from
             * payload bit 20, so Linux writes the flag word and the address as
             * one overlapping pair: bits 0..2 buffer, 4..5 tiling, 6..7 mode,
             * 8..9 pixel format, and bit 19 means "last tile of frame" - which
             * is bit 3 of the address we hand it, because addresses are page
             * aligned.  V3D_STORE_MS=1 uses the doc's MS-resolved stores
             * instead (codes 24 and 25) so hardware can tell us which framing
             * this V3D accepts. */
            /* Store the tile.  Framing follows Linux's vc4_render_cl.c: a
             * code byte, the flag bits, then the bus address — the packet
             * reads its address from payload bit 20, so "last tile of frame"
             * (payload bit 19) rides as bit 3 of the page-aligned address,
             * exactly like Linux ORs VC4_LOADSTORE_TILE_BUFFER_EOF in.
             * f->store_ms (or a -DV3D_STORE_MS build) picks the doc's
             * MS-resolved stores instead (codes 24, and 25 with EOF), which is
             * what a real device can tell us whether this V3D prefers. */
            const bool last_tile = (n + 1u == total);
            if (depth_out) {
                /* Preserve the colour tile for the second store and issue
                 * coordinates again. Only the colour store may signal EOF. */
                u8 *zs = cl_pkt(cl, PK_STORE_GENERAL, 6);
                cl_pbits(zs, 0, 3, 2u);
                cl_pbits(zs, 13, 3, 7u);
                cl_p32(zs, 2, V3D_BUS(depth_out));
                u8 *again = cl_pkt(cl, PK_TILE_COORDS, 2);
                cl_p8(again, 0, (u8)tx);
                cl_p8(again, 1, (u8)ty);
            }
            if (batch && batch->stencil) {
                u8 *st = cl_pkt(cl, PK_STORE_GENERAL, 6);
                cl_pbits(st, 0, 3, 2u); /* raster Z/stencil, AG100-R Table 38 */
                cl_p32(st, 2, V3D_BUS(batch_atlas) | (last_tile ? 8u : 0u));
            } else if (f->store_ms || f->msaa4) {
                cl_pkt(cl, last_tile ? PK_STORE_MS_EOF : PK_STORE_MS_TILE, 0);
            } else {
                u8 *st = cl_pkt(cl, PK_STORE_GENERAL, 6);
                cl_pbits(st, 0, 3, VC4_LSBUFFER_COLOR);
                cl_pbits(st, 4, 2, 0ull);        /* tiling: raster (linear)   */
                cl_pbits(st, 6, 2, 0ull);        /* mode: no multisample      */
                cl_pbits(st, 8, 2, (f->panel_order || f->no_dither) ? VC4_PIXEL_BGR565 : VC4_PIXEL_BGR565_DITHERED);
                cl_p32(st, 2, V3D_BUS(f->out_rgb565) |
                             (last_tile ? (1u << 3) : 0u));
            }
        }
    }
    cl_pkt(cl, PK_NOP, 0);
    cl_pkt(cl, PK_HALT, 0);
    return total;
}

/* ---- public API ---------------------------------------------------------- */

static int v3d_init(void)
{
    if (g_inited)
        return g_info.present ? 0 : -CZ_ENODEV;

    u32 en = 1;
    g_info.qpu_enable_err = cz_mbox_call_tag(MBOX_TAG_ENABLE_QPU, &en, 4, 4);

    g_info.ident0 = v3d_rd(R_IDENT0);
    g_info.ident1 = v3d_rd(R_IDENT1);
    g_info.ident2 = v3d_rd(R_IDENT2);
    g_info.ver = (g_info.ident0 >> 24) & 0xffu;
    g_info.rev = g_info.ident1 & 0xfu;
    g_info.slices = (g_info.ident1 >> 4) & 0xfu;
    g_info.qpus_per_slice = (g_info.ident1 >> 8) & 0xfu;
    g_info.tmus_per_slice = (g_info.ident1 >> 12) & 0xfu;
    g_info.vpm_kb = (g_info.ident1 >> 28) & 0xfu;             /* in KB, 0 for 16 */
    if (!g_info.vpm_kb)
        g_info.vpm_kb = 16u;
    g_info.qpus_total = g_info.slices * g_info.qpus_per_slice;
    g_info.present = (g_info.ident0 & 0xffffffu) == 0x443356u; /* 'V','3','D' */

    if (!g_info.present) {
        CZ_LOGW("v3d", "no V3D here: IDENT0=0x%08x (QEMU/emulator?)", g_info.ident0);
        g_inited = true;
        return -CZ_ENODEV;
    }
    v3d_wr(R_L2CACTL, L2CENA);
    firmware_vpm = v3d_rd(R_VPMBASE) & 31u;
    v3d_wr(R_INTDIS, ~0u);            /* all V3D interrupts off ...          */
    v3d_wr(R_INTCTL, ~0u);            /* ... and none pending                */
#ifndef CZ_V3D_HOST_TEST
    /* The handler is registered, but FLDONE/FRDONE stay disabled (see
     * g_irq_on): passes end by polling unless `v3d irq on`. */
    cz_sem_init(&g_pass_sem[0], 0);
    cz_sem_init(&g_pass_sem[1], 0);
    (void)cz_irq_register(CZ_IRQ_V3D, v3d_isr, NULL);   /* enabled by cz_v3d_set_irq */
#endif
    g_info.irq = g_irq_on;
    CZ_LOGI("v3d", "V3D %u rev %u: %u slices x %u QPU (%u total), %u TMU/slice",
            g_info.ver, g_info.rev, g_info.slices, g_info.qpus_per_slice,
            g_info.qpus_total, g_info.tmus_per_slice);
    g_inited = true;
    int rc = v3d_ensure_memory();
    return rc ? rc : 0;
}

int cz_v3d_init(void)
{
    if (g_inited && (!g_info.present || g_gl_words[0]))
        return g_info.present ? 0 : -CZ_ENODEV;
    cz_v3d_lock();              /* the first one waits for the firmware */
    const int rc = v3d_init();
    cz_v3d_unlock();
    return rc;
}

int cz_v3d_set_irq(bool on)
{
    int rc = cz_v3d_init();
    if (rc < 0)
        return rc;
#ifndef CZ_V3D_HOST_TEST
    cz_v3d_lock();
    if (on) {
        v3d_wr(R_INTCTL, INT_FLDONE | INT_FRDONE);
        v3d_wr(R_INTENA, INT_FLDONE | INT_FRDONE);
    } else {
        v3d_wr(R_INTDIS, INT_FLDONE | INT_FRDONE);
    }
    v3d_dsb();
    g_irq_on = on;
    cz_v3d_unlock();
#else
    g_irq_on = false;
#endif
    g_info.irq = g_irq_on;
    return 0;
}

bool cz_v3d_packed(void) { return g_packed; }

static bool gpu_busy; /* quarantined on uncertain compute completion */
static bool g_lent;                  /* a DMA chain runs the V3D               */
int cz_v3d_lend(bool on)
{
    cz_v3d_lock();              /* not in the middle of somebody's frame */
    const int rc = on && (g_lent || gpu_busy) ? -CZ_EBUSY : 0;
    if (!rc)
        g_lent = on;
    cz_v3d_unlock();
    return rc;
}

int cz_v3d_set_packed(bool on)
{
    if (g_lent)
        return -CZ_EBUSY;
    cz_v3d_lock();
    g_packed = on;
    /* without memory yet: built with it, on first use.  Every job flushes the QPU's caches. */
    const int rc = g_bcl ? v3d_build_shaders() : 0;
    cz_v3d_unlock();
    return rc;
}

int cz_v3d_raytrace_debug_stop(u32 stop)
{
    int rc = v3d_ensure_memory();
    if (rc < 0)
        return rc;
    if (stop >= 100u && stop < 100u + V3D_FS_RAYTRACE_MAX_WORDS - 16u) {
        /* the first (stop - 100) words of the full program (not packed), then magenta */
        const u32 full = v3d_fs_raytrace_build_upto(g_fs_raytrace, 99u);
        qpu_asm_t A = { g_fs_raytrace, stop - 100u, V3D_FS_RAYTRACE_MAX_WORDS, -1, -1, 0 };
        if (A.n > full)
            A.n = full;
        g_fs_raytrace_words = qa_debug_end(&A);
    } else {
        g_fs_raytrace_words = v3d_fs_raytrace_build_upto(g_fs_raytrace, stop);
    }
    cz_dcache_clean_invalidate(g_fs_raytrace, V3D_FS_RAYTRACE_MAX_WORDS * sizeof(u64));
    return (int)g_fs_raytrace_words;
}

const char *cz_v3d_last_stage(void) { return g_last_stage ? g_last_stage : ""; }

bool cz_v3d_available(void) { return g_inited && g_info.present; }
const cz_v3d_info_t *cz_v3d_get_info(void)
{
#ifndef CZ_V3D_HOST_TEST
    g_info.irqs = g_irq_count;
#endif
    return &g_info;
}
bool cz_v3d_last_stats(cz_v3d_stats_t *out)
{
    if (!g_have_stats)
        return false;
    *out = g_stats;
    return true;
}

u32 cz_v3d_count_pixels(const u16 *fb, int w, int h, u16 bg)
{
    u32 n = 0;
    for (int i = 0; i < w * h; i++)
        if (fb[i] != bg)
            n++;
    return n;
}

/* A GL frame: every draw a non-empty range of the buffer, the triangles
 * mode in whole triangles; the total goes into f->count (the statistics and
 * the polling wait go by it). */
static int v3d_check_gl_draws(cz_v3d_frame_t *f, bool lines)
{
    if (f->num_draws == 0u || f->num_draws > CZ_V3D_GL_MAX_DRAWS)
        return -CZ_EINVAL;
    const u32 cap = f->gl_verts ? f->gl_verts_cap : g_verts_cap;
    u32 total = 0;
    for (u32 i = 0; i < f->num_draws; i++) {
        const cz_v3d_gl_draw_t *d = &f->draws[i];
        if (d->count == 0u || d->first > cap || d->count > cap - d->first)
            return -CZ_EINVAL;
        if (lines ? (d->mode != 1 || (d->count & 1u)) :
            d->mode == CZ_V3D_PRIM_TRIANGLES ? (d->count % 3u) != 0u
            : (d->mode != CZ_V3D_PRIM_TRIANGLE_STRIP && d->mode != CZ_V3D_PRIM_TRIANGLE_FAN) ||
              d->count < 3u)
            return -CZ_EINVAL;
        /* an FX draw's shader word comes from cz/v3d.h's values only */
        if ((d->how & CZ_V3D_HOW_FX) && (f->panel_order || d->lit || CZ_V3D_FX_ENV(d->fx.shader) > CZ_V3D_FX_ENV_ADD ||
            CZ_V3D_FX_ALPHA(d->fx.shader) > CZ_V3D_FX_ALPHA_NOTEQUAL || CZ_V3D_FX_EQ(d->fx.shader) > CZ_V3D_FX_EQ_MAX ||
            CZ_V3D_FX_SRC(d->fx.shader) > CZ_V3D_BLEND_SRC_ALPHA_SATURATE || CZ_V3D_FX_DST(d->fx.shader) > CZ_V3D_BLEND_SRC_ALPHA_SATURATE))
            return -CZ_EINVAL;
        total += d->count;
    }
    f->count = total;
    return 0;
}

/* The heavy raytracer counts with these and steps through its tables by them:
 * a count beyond a table would read what is behind it. */
static bool v3d_rth_counts_ok(const u32 *u)
{
    static const struct { u8 at, max; } n[] = {
        { CZ_V3D_RTH_U_NSPH, CZ_V3D_RTH_MAX_SPHERES }, { CZ_V3D_RTH_U_NSAMP, CZ_V3D_RTH_MAX_SAMPLES },
        { CZ_V3D_RTH_U_NBOUNCE, CZ_V3D_RTH_MAX_BOUNCES }, { CZ_V3D_RTH_U_FOG_STEPS, 64 },
    };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(n); i++) {
        float v;
        memcpy(&v, &u[n[i].at], 4);
        if (!(v >= 1.0f && v <= (float)n[i].max))       /* also not a number */
            return false;
    }
    return true;
}

#ifdef CZ_V3D_STALL_BENCH
#ifdef CZ_CLOCK_BENCH
void cz_v3d_clocklog_pre(void);
void cz_v3d_clocklog_post(u64 start_us, u32 render_us, int rc);
#endif
/* The benchmark is scoped to the caller and its optional worker. Save the disabled
 * counter bank only for the duration of one pair of control lists. */
static struct {
    cz_thread_t *owner;
    cz_thread_t *const *worker;
    cz_v3d_stall_t *buf;
    unsigned capacity, count, depth;
    int error;
    u32 previous[CZ_PERF_SLOTS];
    u8 sources[CZ_PERF_SLOTS];
} stall;

void cz_v3d_stall_begin(cz_v3d_stall_t *buf, unsigned capacity, cz_thread_t *const *worker)
{
    if (stall.owner) {
        if (stall.owner == cz_thread_self()) {
            stall.error = -CZ_EBUSY;
            stall.depth++;
        }
        return;
    }
    stall.owner = cz_thread_self();
    stall.worker = worker;
    stall.buf = buf;
    stall.capacity = capacity;
    stall.count = 0;
    stall.depth = 1;
    stall.error = buf && capacity ? 0 : -CZ_EINVAL;
}

int cz_v3d_stall_end(void)
{
    if (!stall.owner || stall.owner != cz_thread_self()) return -CZ_EBUSY;
    if (--stall.depth) return -CZ_EBUSY;
    stall.owner = NULL;
    stall.worker = NULL;
    stall.buf = NULL;
    return stall.error ? stall.error : (int)stall.count;
}

static void stall_start(void)
{
    v3d_wr(R_PCTRC, 0xffffu);
    v3d_dsb();
    v3d_wr(R_PCTRE, PCTRE_EN | 0xffffu);
    v3d_dsb();
}

static cz_v3d_stall_t *stall_acquire(void)
{
    if (!stall.owner || stall.error) return NULL;
    if (stall.owner != cz_thread_self() && (!stall.worker || *stall.worker != cz_thread_self())) return NULL;
    if (stall.count >= stall.capacity) stall.error = -CZ_ENOSPC;
    else if (cz_platform() != CZ_PLATFORM_HW) stall.error = -CZ_ENODEV;
    else if (v3d_rd(R_PCTRE) & (PCTRE_EN | 0xffffu)) stall.error = -CZ_EBUSY;
    if (stall.error) return NULL;
    /* tgl_run_open enables legacy reporting automatically. This scoped
     * measurement replaces that report for this submit only. */
    g_perf_n = 0;
    for (unsigned i = 0; i < CZ_PERF_SLOTS; i++) {
        stall.sources[i] = v3d_rd(R_PCTRS(i)) & 31u;
        stall.previous[i] = v3d_rd(R_PCTR(i));
        v3d_wr(R_PCTRS(i), 14u + i);
    }
    stall_start();
    return &stall.buf[stall.count++];
}

static void stall_stop(u32 *dest, bool last, int rc)
{
    v3d_wr(R_PCTRE, 0);
    v3d_dsb();
    for (unsigned i = 0; i < CZ_PERF_SLOTS; i++) {
        dest[i] = v3d_rd(R_PCTR(i));
        if (last || rc < 0) {
            v3d_wr(R_PCTRS(i), stall.sources[i]);
            v3d_wr(R_PCTR(i), stall.previous[i]);
        }
    }
    v3d_dsb();
    if (rc < 0) stall.error = rc;
}
#endif

static int submit_internal(cz_v3d_frame_t *f, cz_v3d_stats_t *stats_out,
                           const cz_v3d_batch_t *batch, const cz_v3d_linked_draw_t *linked)
{
    if (!f)
        return -CZ_EINVAL;
    if (g_lent || gpu_busy)
        return -CZ_EBUSY;
    if (f->draws) {
        if (v3d_check_gl_draws(f, linked && linked->line_width > 0) < 0 || f->fs_id != CZ_V3D_FS_GOURAUD || f->dummy_fs)
            return -CZ_EINVAL;
    } else if (f->count < 3u || (f->mode == CZ_V3D_PRIM_TRIANGLES ? f->count % 3u != 0u :
               f->mode != CZ_V3D_PRIM_TRIANGLE_STRIP && f->mode != CZ_V3D_PRIM_TRIANGLE_FAN)) {
        return -CZ_EINVAL;
    }
    if (f->w <= 0 || f->h <= 0 || (!g_target && !f->out_rgb565) ||
        (f->msaa4 && (g_target || (!linked && (f->draws || f->w > CZ_LCD_WIDTH || f->h > CZ_LCD_HEIGHT)))) ||
        (g_target ? (f->w > CZ_LCD_WIDTH || f->h > (int)CZ_V3D_TARGET_MAX_H)
                  : (f->w > 512 || f->h > 512)))
        return -CZ_EINVAL;
    if (!f->draws && (!f->verts || (f->verts != g_quad && ((u32)f->count > g_verts_cap || f->verts != g_verts))))
        return -CZ_EINVAL;         /* vertices must live in our DMA buffer   */
    if (f->fs_id > CZ_V3D_FS_LENS || (f->fs_id >= CZ_V3D_FS_RINGS && f->num_uniforms != 1))
        return -CZ_EINVAL;
    if (f->fs_id == CZ_V3D_FS_USER && (!g_fs_user_words || f->num_uniforms < g_fs_user_unif))
        return -CZ_EINVAL;
    if (f->fs_id == CZ_V3D_FS_RAYTRACE_HEAVY && !f->dummy_fs &&
        f->num_uniforms < CZ_V3D_RTH_UNIF_COUNT)
        return -CZ_EINVAL;
    if (f->num_uniforms > CZ_V3D_MAX_UNIFORMS || (f->num_uniforms > 0u && !f->uniforms))
        return -CZ_EINVAL;
    if (f->fs_id == CZ_V3D_FS_RAYTRACE_HEAVY && !f->dummy_fs && !v3d_rth_counts_ok(f->uniforms))
        return -CZ_EINVAL;
    int rc = cz_v3d_init();
    if (rc < 0)
        return rc;
    rc = v3d_ensure_memory();
    if (rc < 0)
        return rc;
    if (f->fs_id == CZ_V3D_FS_RAYTRACE_HEAVY && g_fs_rth_words == 0u)
        return -CZ_ENOSYS;                  /* the program did not fit       */

    if (f->fs_id >= CZ_V3D_FS_RINGS && (rc = prepare_lab_shaders()) < 0) return rc;
    const u32 tile = f->msaa4 ? V3D_TILE_PX / 2 : V3D_TILE_PX;
    const u32 tiles_x = ((u32)f->w + tile - 1u) / tile;
    const u32 tiles_y = ((u32)f->h + tile - 1u) / tile;
    if (tiles_x * tiles_y > V3D_MAX_TILES) return -CZ_EINVAL;

    if (f->draws) {
        rc = linked ? linked_record(linked) : v3d_fill_gl_records(f);
        if (rc < 0) { g_last_stage = "shaders"; return rc; }
    } else {
        v3d_fill_shader_record(f, batch);
    }

    /* PK_LOAD_GENERAL may consume pixels written by the CPU. Even when
     * clearing, dirty lines must never evict over a subsequent tile store.
     * Cover all linear output paths, including fixed and batched draws. */
    const size_t output_bytes = (size_t)f->w * f->h * (linked && linked->rgba ? 4u : 2u);
    const bool cached_output = !g_target && v3d_cached(f->out_rgb565);
    if (cached_output) cz_dcache_clean_invalidate(f->out_rgb565, output_bytes);
    v3d_cache_clean_invalidate(g_tiles, g_tiles_bytes);

    v3d_cl_t bcl, rcl;
    v3d_build_bcl(&bcl, f, tiles_x, tiles_y, batch, linked);
    cl_end(&bcl, &g_bcl_left);
    const u32 rendered_tiles = v3d_build_rcl(&rcl, f, tiles_x, tiles_y, batch, linked);
    cl_end(&rcl, &g_rcl_left);

    g_stats.irq = false;
    const u64 t0 = cz_time_us();
#ifndef CZ_V3D_HOST_TEST
    if (t0 - g_busy_end_us > 1000000u)
        cz_pm_work_starts();        /* the governor may look every 4 s only */
#endif
    const u32 bfc0 = pass_counter(true);
    v3d_flush_caches();
    g_binpool_used = 0;
    if (!v3d_binpool_feed()) {
        g_last_stage = "bin pool";
        return -CZ_ENOMEM;
    }
    v3d_arm_pass(true);
#ifdef CZ_V3D_STALL_BENCH
    cz_v3d_stall_t *sample = stall_acquire();
#endif
    const u64 tb = cz_time_us();
    v3d_start_pass(true, V3D_BUS(g_bcl), V3D_BUS(g_bcl) + bcl.pos);
    const u32 fs = f->dummy_fs ? CZ_V3D_FS_DUMMY : f->fs_id;
    g_pass_slot = pass_slot(fs, f->w, f->h);
    g_pass_vc = f->count;
    rc = v3d_wait_pass(true, bfc0, tb, &g_stats.bin_us);
#ifdef CZ_V3D_STALL_BENCH
    if (sample) stall_stop(sample->bin, false, rc);
#endif
    if (rc < 0) { g_last_stage = "bin"; return rc; }

    static const u8 perf_ev[CZ_V3D_PERF_MAX] = { 2, 3, 5, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 28, 29 };
    /* The shell can toggle the legacy mode while a control list sleeps.
     * Pair its enable and readback on the same submission. */
#ifdef CZ_V3D_STALL_BENCH
    const bool render_perf = g_perf_on && !sample;
#else
    const bool render_perf = g_perf_on;
#endif
    if (render_perf) {
        const u32 mask = (1u << sizeof(perf_ev)) - 1u;
        v3d_wr(R_PCTRE, 0u);
        for (u32 i = 0; i < sizeof(perf_ev); i++)
            v3d_wr(R_PCTRS(i), perf_ev[i]);
        v3d_wr(R_PCTRC, mask);
        v3d_wr(R_PCTRE, PCTRE_EN | mask);
    }
    const u32 rfc0 = pass_counter(false);
    v3d_flush_caches();
    v3d_arm_pass(false);
    v3d_dsb();
#ifdef CZ_V3D_STALL_BENCH
#ifdef CZ_CLOCK_BENCH
    if (sample) cz_v3d_clocklog_pre();
#endif
    if (sample) stall_start();
#endif
    const u64 tr = cz_time_us();
    v3d_start_pass(false, V3D_BUS(g_rcl), V3D_BUS(g_rcl) + rcl.pos);
    rc = v3d_wait_pass(false, rfc0, tr, &g_stats.render_us);
#ifdef CZ_V3D_STALL_BENCH
    if (sample) stall_stop(sample->render, true, rc);
#ifdef CZ_CLOCK_BENCH
    if (sample) cz_v3d_clocklog_post(tr, g_stats.render_us, rc);
#endif
#endif
    if (rc < 0) {
        if (render_perf) v3d_wr(R_PCTRE, 0u);
        g_last_stage = "render";
        return rc;
    }
    if (render_perf) {
        for (u32 i = 0; i < sizeof(perf_ev); i++) {
            g_perf_ev[i] = perf_ev[i];
            g_perf_cnt[i] = v3d_rd(R_PCTR(i));
        }
        g_perf_n = sizeof(perf_ev);
        v3d_wr(R_PCTRE, 0u);
    }

    /* The renderer's tile stores are visible to the CPU after this barrier. */
    v3d_dsb();
    if (cached_output) cz_dcache_invalidate(f->out_rgb565, output_bytes);

    g_stats.bcl_words = bcl.pos / 4u;
    g_stats.rcl_words = rcl.pos / 4u;
    g_stats.tiles_x = tiles_x;
    g_stats.tiles_y = tiles_y;
    g_stats.tile_count = rendered_tiles;
    g_stats.vertex_count = f->count;
    g_stats.bfc = pass_counter(true);
    g_stats.rfc = pass_counter(false);
    g_stats.errstat = v3d_rd(R_ERRSTAT);
    g_stats.ct0cs = v3d_rd(R_CT0CS);
    g_stats.ct1cs = v3d_rd(R_CT1CS);
    g_stats.us = cz_time_us() - t0;
    g_have_stats = true;
    if (stats_out)
        *stats_out = g_stats;
    g_bcl_len = bcl.pos;
    g_rcl_len = rcl.pos;
    g_frames++;
    /* ERRSTAT bits stay set: log only a bit that was not there before (a
     * warning on every frame filled the log at 500 lines a second).  Not
     * errors, so never logged:
     *   bit 12 VCDI, "VCD idle": a state.
     *   bits 13/14 VCMRE/VCMBE, the vertex cache manager in the render and
     *   binning passes: set once a tile's primitives use more vertices than
     *   the cache holds (on the device from about 18 screen-sized triangles;
     *   the NV path sets 13, the GL path both, as the coordinate shader runs
     *   in the binner).  The hardware fetches the vertices again: `v3d
     *   vcmtest 120` checks every pixel of such a frame and finds none wrong,
     *   and no VPACNTL setting changes it. */
    {
        static u32 errstat_seen = (1u << 12) | (1u << 13) | (1u << 14);
        const u32 fresh = g_stats.errstat & ~errstat_seen;
        if (fresh) {
            errstat_seen |= fresh;
            CZ_LOGW("v3d", "ERRSTAT=0x%08x after frame %u (new bits 0x%x; not logged again)",
                    g_stats.errstat, g_frames, fresh);
        }
    }
    return 0;
}

static int v3d_submit(cz_v3d_frame_t *f, cz_v3d_stats_t *stats_out)
{
    return submit_internal(f, stats_out, NULL, NULL);
}

int cz_v3d_submit_frame(cz_v3d_frame_t *f, cz_v3d_stats_t *stats_out)
{
    /* these have no way to say which textures */
    cz_v3d_lock();
    const int rc = f && f->fs_id == CZ_V3D_FS_USER && g_fs_user_lookups ? -CZ_EINVAL : v3d_submit(f, stats_out);
    cz_v3d_unlock();
    return rc;
}

/* A rectangle over all of the picture, in vertices of its own: a GL frame may
 * be in the making in the big buffer.  edge: the varyings at the left, top,
 * right, bottom. */
static int v3d_quad(u32 w, u32 h, const float edge[4])
{
    if (!g_quad && !(g_quad = cz_dma_alloc(6u * sizeof(*g_quad), 32)))
        return -CZ_ENOMEM;
    for (u32 i = 0; i < 6u; i++) {
        const bool right = i == 1u || i == 2u || i == 4u, low = i == 2u || i >= 4u;
        g_quad[i] = (cz_v3d_nv_vertex_t){ .xs = (i16)(right ? w * 16u : 0u), .ys = (i16)(low ? h * 16u : 0u), .zs = .5f, .rhw = 1.f,
                                          .r = edge[right ? 2 : 0], .g = edge[low ? 3 : 1] };
    }
    return 0;
}

#if defined(CZ_V3D_IRQ_PROBE) && !defined(CZ_V3D_HOST_TEST)
#include "irq_probe.inc"
#endif

int cz_v3d_rt_pass(u32 fs_id, u16 *out_rgb565, int w, int h, u16 clear, const float edge[4],
                   const u32 *uniforms, u32 num_uniforms, cz_v3d_stats_t *stats_out)
{
    const u32 need = fs_id == CZ_V3D_FS_RAYTRACE ? (u32)CZ_V3D_RT_UNIF_COUNT : (u32)CZ_V3D_RTH_UNIF_COUNT;
    if ((fs_id != CZ_V3D_FS_RAYTRACE && fs_id != CZ_V3D_FS_RAYTRACE_HEAVY) || !out_rgb565 || !uniforms ||
        num_uniforms < need || w <= 0 || h <= 0 || w > CZ_LCD_WIDTH || h > CZ_LCD_HEIGHT)
        return -CZ_EINVAL;
    cz_v3d_lock();
    int rc = v3d_quad((u32)w, (u32)h, edge);
    if (!rc) {
        cz_v3d_frame_t f = {
            .verts = g_quad, .count = 6u, .mode = CZ_V3D_PRIM_TRIANGLES, .w = w, .h = h, .out_rgb565 = out_rgb565,
            .clear_rgb565 = clear, .store_ms = true, .fs_id = fs_id, .uniforms = uniforms, .num_uniforms = num_uniforms,
        };
        rc = v3d_submit(&f, stats_out);
    }
    cz_v3d_unlock();
    return rc;
}

#ifdef CZ_QPU_REPLAY
/* Little-endian QRP1: magic, byte count, pass count, program count.
 * Records contain eight u32s, optional u64 code and the u32 user inputs.
 * Unaligned code is copied as bytes. No TMU configuration addresses or
 * texture data are exported. QRP2 adds pairs after user inputs, a pass-local
 * alias and the size/filter word. A failed capture cannot publish a prefix. */
#define QREPLAY_PATH "/tmp/qreplay.bin"
static struct {
    u8 data[1u << 20];
    struct { u32 hash, words, offset; } programs[64];
    u32 bytes, count, unique;
    bool active, full, writing, textures;
} replay;

static void replay_pass(const cz_v3d_frame_t *f, bool target)
{
    if (!replay.active) return;
    const u32 size = g_fs_user_words * sizeof(u64);
    u32 id = 0;
    for (; id < replay.unique; ++id)
        if (replay.programs[id].hash == g_fs_user_hash &&
            replay.programs[id].words == g_fs_user_words &&
            !memcmp(replay.data + replay.programs[id].offset, g_fs_user, size))
            break;
    const bool fresh = id == replay.unique;
    const u32 fields[] = {(u32)f->w, (u32)f->h, target, f->count, id,
                          fresh ? g_fs_user_words : 0u, g_fs_user_unif, g_fs_user_lookups};
    const u32 inputs = g_fs_user_unif * sizeof(u32);
    const u32 extra = replay.textures ? 2u * g_fs_user_lookups * sizeof(u32) : 0;
    if (id >= CZ_ARRAY_SIZE(replay.programs) ||
        sizeof(fields) + (fresh ? size : 0u) + inputs + extra > sizeof(replay.data) - replay.bytes) {
        replay.active = false;
        replay.full = true;
        return;
    }
    memcpy(replay.data + replay.bytes, fields, sizeof(fields));
    replay.bytes += sizeof(fields);
    if (fresh) {
        replay.programs[id].hash = g_fs_user_hash;
        replay.programs[id].words = g_fs_user_words;
        replay.programs[id].offset = replay.bytes;
        memcpy(replay.data + replay.bytes, g_fs_user, size);
        replay.bytes += size;
        replay.unique++;
    }
    if (inputs) memcpy(replay.data + replay.bytes, f->uniforms, inputs);
    replay.bytes += inputs;
    if (extra) {
        const u32 *config = f->uniforms + g_fs_user_unif;
        for (u32 i = 0; i < g_fs_user_lookups; i++) {
            /* Equal backing stores share the first lookup's ordinal. Never
             * copy parameter word 0, which contains the bus address. */
            u32 first = 0;
            while (first < i && config[2*first] != config[2*i]) first++;
            const u32 pair[] = {first+1u, config[2*i+1]};
            memcpy(replay.data + replay.bytes, pair, sizeof(pair));
            replay.bytes += sizeof(pair);
        }
    }
    replay.count++;
}

static int qreplay(cz_tty_t *tty, int argc, char **argv)
{
    if (argc != 2) return 1;
    const bool textures = !strcmp(argv[1], "textures");
    const bool start = textures || !strcmp(argv[1], "start");
    if (!start && strcmp(argv[1], "dump")) return 1;
    cz_v3d_lock();
    if (replay.writing) {
        cz_v3d_unlock();
        return 1;
    }
    if (start) {
        replay.textures = textures;
        replay.bytes = 16;
        replay.count = replay.unique = 0;
        replay.full = false;
        replay.active = true;
        cz_v3d_unlock();
        cz_tty_printf(tty, "qreplay started\n");
        return 0;
    }
    replay.active = false;
    if (replay.full || !replay.count) {
        cz_v3d_unlock();
        cz_tty_printf(tty, "qreplay dump failed: %s\n", replay.full ? "overflow" : "empty");
        return 1;
    }
    replay.writing = true;
    cz_v3d_unlock();
    const u32 header[] = {replay.bytes, replay.count, replay.unique};
    memcpy(replay.data, replay.textures ? "QRP2" : "QRP1", 4);
    memcpy(replay.data + 4, header, sizeof(header));
    int rc = cz_write_file(QREPLAY_PATH ".part", replay.data, replay.bytes);
    if (!rc) rc = cz_rename(QREPLAY_PATH ".part", QREPLAY_PATH);
    if (rc) {
        cz_unlink(QREPLAY_PATH ".part");
        cz_tty_printf(tty, "qreplay dump failed rc=%d\n", rc);
    } else {
        cz_tty_printf(tty, "qreplay dump passes=%u programs=%u bytes=%u path=" QREPLAY_PATH "\n",
                      replay.count, replay.unique, replay.bytes);
    }
    replay.writing = false;
    return rc ? 1 : 0;
}
CZ_SHELL_CMD(qreplay, "qreplay start|textures|dump - capture fullscreen QPU programs and inputs", qreplay);
#endif

static int v3d_user_pass(const cz_v3d_pass_t *p, cz_v3d_stats_t *stats_out)
{
    if (!p || !g_fs_user_words || p->num_uniforms != g_fs_user_unif || (p->num_uniforms && !p->uniforms))
        return -CZ_EINVAL;
    u32 w = (u32)p->w, h = (u32)p->h;
    const u8 *target = NULL;
    if (p->target ? !(target = cz_v3d_target_memory(p->target, &w, &h)) : !p->out_rgb565)
        return -CZ_EINVAL;
    static u32 in[CZ_V3D_MAX_UNIFORMS];     /* the V3D is one, and so is its caller */
    u32 n = p->num_uniforms;
    if (n + 2u * g_fs_user_lookups > CZ_V3D_MAX_UNIFORMS)
        return -CZ_EINVAL;
    if (n)
        memcpy(in, p->uniforms, n * sizeof(u32));
    for (u32 i = 0; i < g_fs_user_lookups; i++, n += 2u) {
        const u32 k = g_fs_user_unit[i];
        const u32 mode = p->linear[k] ? CZ_V3D_TEX_MODE(CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_LINEAR, false)
                                      : CZ_V3D_TEX_MODE(CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_CLAMP, CZ_V3D_TEX_NEAREST, true);
        if ((p->target && p->tex[k] == p->target) || !cz_v3d_tex_config(p->tex[k], mode, &in[n]))
            return -CZ_EINVAL;
    }
    const float edge[4] = { 0.f, target ? 0.f : (float)h, (float)w, target ? (float)h : 0.f };
    if (v3d_quad(w, h, edge))
        return -CZ_ENOMEM;
    cz_v3d_frame_t f = {
        .verts = g_quad, .count = 6u, .mode = CZ_V3D_PRIM_TRIANGLES, .w = (int)w, .h = (int)h, .out_rgb565 = p->out_rgb565,
        .store_ms = true, .fs_id = CZ_V3D_FS_USER, .uniforms = in, .num_uniforms = n,
    };
    /* One clipped triangle avoids scheduling duplicate groups across the
     * diagonal. Preserve the interpolated pixel coordinates exactly. */
    if (target && !g_fs_user_lookups && g_fs_user_words >= 1024) {
        g_quad[1].xs = (i16)(32u*w);
        g_quad[1].r = (float)(2u*w);
        g_quad[2] = g_quad[0];
        g_quad[2].ys = (i16)(32u*h);
        g_quad[2].g = (float)(2u*h);
        f.count = 3;
    }
    g_target = target;
    const int rc = v3d_submit(&f, stats_out);
    g_target = NULL;
#ifdef CZ_QPU_REPLAY
    if (!rc) replay_pass(&f, target != NULL);
#endif
    return rc;
}

int cz_v3d_user_pass(const cz_v3d_pass_t *p, cz_v3d_stats_t *stats_out)
{
    cz_v3d_lock();
    const int rc = v3d_user_pass(p, stats_out);
    cz_v3d_unlock();
    return rc;
}

/* Diagnostics used by `v3d dump` so a real device can tell us what the binner
 * actually wrote into the tile allocation memory. */
cz_v3d_nv_vertex_t *cz_v3d_vertex_buffer(u32 *max_count)
{
    if (max_count)
        *max_count = g_verts_cap;
    return g_verts;
}

cz_v3d_gl_vertex_t *cz_v3d_gl_vertex_buffer(u32 *max_count)
{
    if (!g_verts && cz_v3d_init() == 0)
        (void)v3d_ensure_memory();     /* before the first frame */
    if (max_count)
        *max_count = g_verts_cap;
    return (cz_v3d_gl_vertex_t *)(void *)g_verts;
}

const u8 *cz_v3d_gl_record(u32 i, u32 *len_out)
{
    if (len_out)
        *len_out = 52u;
    return (g_gl_recs && i < g_gl_draws) ? &g_gl_recs[i * V3D_GL_REC_BYTES] : NULL;
}

const u32 *cz_v3d_gl_draw_uniforms(u32 i, u32 *count_out)
{
    if (!g_gl_unif || i >= g_gl_draws)
        return NULL;
    if (count_out)
        *count_out = g_gl_recs[i * V3D_GL_REC_BYTES + 12u];
    return &g_gl_unif[i * g_gl_stride];
}

const u64 *cz_v3d_gl_code(u32 which, u32 *words_out)
{
    if (which >= V3D_GL_CODES)
        return NULL;
    if (words_out)
        *words_out = g_gl_words[which];
    return g_gl_code[which];
}

u32 cz_v3d_hw_read(u32 off)
{
    return v3d_rd(off);
}

int cz_v3d_reset(void)
{
    if (!g_inited)
        return -CZ_ENODEV;
    cz_v3d_lock();
    v3d_recover();
    cz_v3d_unlock();
    return 0;
}

int cz_v3d_replay_info(cz_v3d_replay_t *r)
{
    if (!r || !g_inited || !g_bcl_len || !g_rcl_len || !g_binpool[0])
        return -CZ_ENODEV;
    r->bcl = V3D_BUS(g_bcl);
    r->bcl_end = r->bcl + g_bcl_len;
    r->rcl = V3D_BUS(g_rcl);
    r->rcl_end = r->rcl + g_rcl_len;
    r->binpool = V3D_BUS(g_binpool[0]);
    r->binpool_bytes = V3D_BINPOOL_BYTES;
    r->unif = g_gl_draws ? g_gl_unif : NULL;
    r->unif_words = g_gl_draws ? g_gl_stride : 0u;
    return 0;
}

u32 cz_v3d_gl_build_uniforms(const cz_v3d_gl_draw_t *d, u32 *u)
{
    return v3d_gl_uniforms(d, u);
}

void cz_v3d_hw_write(u32 off, u32 val)
{
    v3d_wr(off, val);
    v3d_dsb();
}

const u64 *cz_v3d_fs_code_ptr(u32 *words_out)
{
    if (words_out)
        *words_out = g_fs_code_words;
    return g_fs_code;
}

int cz_v3d_user_shader(const u64 *code, u32 words, u32 uniforms) { return cz_v3d_user_shader_tex(code, words, uniforms, NULL, 0); }
static void v3d_user_select(v3d_user_t *u)
{
    u->used = ++g_user_clock;
    g_fs_user = u->code;
    g_fs_user_words = u->words;
    g_fs_user_unif = u->unif;
    g_fs_user_unit = u->unit;
    g_fs_user_lookups = u->lookups;
    g_fs_user_hash = (u32)(u->hash ^ u->hash >> 32);
}

#if defined(CZ_QPU_REPLAY) && defined(CZ_LAB_SWEEP)
/* Lab only. Prefixing preserves relative branches and the aligned DMA base.
 * Include the prefix in validation, replay, cache identity and cycle counts. */
static unsigned g_qalign;
static int qalign(cz_tty_t *tty, int argc, char **argv)
{
    if (argc != 2 || argv[1][0] < '0' || argv[1][0] > '7' || argv[1][1]) return 1;
    unsigned pad = argv[1][0] - '0';
    cz_v3d_lock();
    g_qalign = pad;
    cz_v3d_unlock();
    cz_tty_printf(tty, "qalign pad=%u\n", pad);
    return 0;
}
CZ_SHELL_CMD(qalign, "qalign 0..7 - prefix branching lab fragment programs with NOPs", qalign);
#endif

static int v3d_user_shader(const u64 *code, u32 words, u32 uniforms, const u8 *units, u32 lookups)
{
    if (g_lent)
        return -CZ_EBUSY;
    if (!code || words > CZ_V3D_USER_MAX_WORDS || uniforms > CZ_V3D_MAX_UNIFORMS || lookups > CZ_V3D_USER_MAX_LOOKUPS ||
        (lookups && !units) || uniforms + 2u * lookups > CZ_V3D_MAX_UNIFORMS)
        return -CZ_EINVAL;
    for (u32 i = 0; i < lookups; i++)
        if (units[i] >= CZ_V3D_USER_UNITS)
            return -CZ_EINVAL;
#if defined(CZ_QPU_REPLAY) && defined(CZ_LAB_SWEEP)
    if (g_qalign && words && words <= CZ_V3D_USER_MAX_WORDS - g_qalign) {
        static u64 shifted[CZ_V3D_USER_MAX_WORDS];
        for (u32 i = 0; i < words; i++) {
            if (code[i] >> 60 != 15u) continue;
            for (unsigned k = 0; k < g_qalign; k++) shifted[k] = v3d_qpu_nop(QPU_SIG_NONE);
            memcpy(shifted + g_qalign, code, words * sizeof(u64));
            words += g_qalign;
            code = shifted;
            break;
        }
    }
#endif
    /* Fold upper bits after each word. Signal-only edits (e.g. moving
     * load_tmu0) can otherwise cancel in the high nibble of the hash. */
    u64 hash = 0xcbf29ce484222325ull ^ words;
    for (u32 i = 0; i < words; i++) {
        hash = (hash ^ code[i]) * 0x100000001b3ull;
        hash ^= hash >> 32;
    }
    hash = (hash ^ (uniforms | (u64)lookups << 32)) * 0x100000001b3ull;
    hash ^= hash >> 29;
    v3d_user_t *u = &g_user[0];
    for (u32 i = 0; i < V3D_USER_SLOTS; i++) {
        v3d_user_t *k = &g_user[i];
        if (k->words && k->hash == hash && k->words == words && k->unif == uniforms && k->lookups == lookups &&
            (!lookups || !memcmp(k->unit, units, lookups)) &&
            !memcmp(k->code, code, words * sizeof(*code))) {
            v3d_user_select(k);         /* checked when it came, and not changed since */
            return 0;
        }
        if (k->used < u->used)
            u = k;
    }
    const u32 bad = v3d_user_check(code, words, uniforms, lookups);
    if (bad) {
        CZ_LOGE("v3d", "shader word %u is not allowed: 0x%016llx", bad - 1u, (unsigned long long)(words ? code[bad - 1u] : 0));
        return -CZ_EINVAL;
    }
    /* The oldest makes room.  Nothing of the V3D runs now: every job is waited
     * for before its function returns, and the DMA chain was refused above. */
    if (u->room < words) {
        const u32 room = CZ_MIN((words + 127u) & ~127u, CZ_V3D_USER_MAX_WORDS);
        u64 *mem = cz_dma_alloc(room * sizeof(u64), 64);
        if (!mem)
            return -CZ_ENOMEM;
        if (g_fs_user == u->code) {     /* the program that was to run next goes */
            g_fs_user = NULL;
            g_fs_user_words = 0;
        }
        if (u->code)
            cz_dma_free(u->code);
        u->code = mem;
        u->room = room;
    }
    u->words = 0;                       /* not to be found while it is half there */
    memcpy(u->code, code, words * sizeof(u64));
    v3d_cache_clean_invalidate(u->code, words * sizeof(u64));
    u->words = words;
    u->unif = uniforms;
    u->lookups = lookups;
    u->hash = hash;
    if (lookups)
        memcpy(u->unit, units, lookups);
    g_user_loads++;
    v3d_user_select(u);
    return 0;
}

int cz_v3d_user_shader_tex(const u64 *code, u32 words, u32 uniforms, const u8 *units, u32 lookups)
{
    cz_v3d_lock();              /* the oldest program goes: not one that runs */
    const int rc = v3d_user_shader(code, words, uniforms, units, lookups);
    cz_v3d_unlock();
    return rc;
}

u32 cz_v3d_user_loads(void) { return g_user_loads; }

u32 cz_v3d_pack(u64 *code, u32 n) { return v3d_qpu_pack_program(code, n); }

const u64 *cz_v3d_fs_code_for(u32 fs_id, u32 *words_out)
{
    if (fs_id >= CZ_V3D_FS_RINGS && fs_id <= CZ_V3D_FS_LENS) {
        if (words_out) *words_out = g_lab_words[fs_id - CZ_V3D_FS_RINGS];
        return g_lab ? g_lab[fs_id - CZ_V3D_FS_RINGS] : NULL;
    }
    if (fs_id == CZ_V3D_FS_USER) {
        if (words_out) *words_out = g_fs_user_words;
        return g_fs_user;
    }
    if (fs_id == CZ_V3D_FS_DUMMY) {
        if (words_out) *words_out = V3D_FS_DUMMY_WORDS;
        return g_fs_dummy;
    }
    if (fs_id == CZ_V3D_FS_RAYTRACE) {
        if (words_out) *words_out = g_fs_raytrace_words;
        return g_fs_raytrace;
    }
    if (fs_id == CZ_V3D_FS_RAYTRACE_HEAVY) {
        if (words_out) *words_out = g_fs_rth_words;
        return g_fs_rth;
    }
    if (words_out) *words_out = g_fs_code_words;
    return g_fs_code;
}

const u32 *cz_v3d_uniforms_ptr(u32 *count_out)
{
    if (count_out)
        *count_out = g_uniforms_count;
    return g_uniforms;
}

const u8 *cz_v3d_shader_record(u32 *len_out)
{
    if (len_out)
        *len_out = 256u;
    return g_shader_rec;
}

const u8 *cz_v3d_bcl_bytes(u32 *len_out)
{
    if (len_out)
        *len_out = g_bcl_len;
    return g_bcl;
}

const u8 *cz_v3d_rcl_bytes(u32 *len_out)
{
    if (len_out)
        *len_out = g_rcl_len;
    return g_rcl;
}

const u8 *cz_v3d_tile_memory(u32 *len_out, u32 *alloc_off_out)
{
    if (len_out)
        *len_out = g_tiles_bytes;
    if (alloc_off_out)
        *alloc_off_out = g_tile_alloc_off;
    return g_tiles;
}

#define PERF_CLEAR  0x670u
#define PERF_ENABLE 0x674u
#define PERF_GLOBAL (1u << 31)
#define PERF_COUNT(i)  (0x680u + 8u * (i))
#define PERF_SELECT(i) (0x684u + 8u * (i))

typedef struct {
    u32 previous[CZ_PERF_SLOTS];
    u8 sources[CZ_PERF_SLOTS];
} perf_saved_t;

/* Call only inside gpu_busy. Leave other clients' active counters alone. */
static int perf_begin(cz_v3d_perf_t *p, perf_saved_t *saved)
{
    if (!p) return 0;
    if (p->group != CZ_PERF_CORE && p->group != CZ_PERF_RASTER) return -CZ_EINVAL;
    if (cz_platform() != CZ_PLATFORM_HW || !cz_v3d_available()) return -CZ_ENODEV;
    if (v3d_rd(PERF_ENABLE) & (PERF_GLOBAL | 0xffffu)) return -CZ_EBUSY;
    for (unsigned i = 0; i < CZ_PERF_SLOTS; i++) {
        saved->sources[i] = v3d_rd(PERF_SELECT(i)) & 31u;
        saved->previous[i] = v3d_rd(PERF_COUNT(i));
        v3d_wr(PERF_SELECT(i), cz_perf_source(p->group, i));
    }
    v3d_wr(PERF_CLEAR, 0xffffu);
    v3d_dsb();
    v3d_wr(PERF_ENABLE, PERF_GLOBAL | 0xffffu);
    v3d_dsb();
    return 0;
}

static void perf_end(cz_v3d_perf_t *p, const perf_saved_t *saved, bool complete)
{
    if (!p) return;
    v3d_wr(PERF_ENABLE, 0);
    v3d_dsb();
    for (unsigned i = 0; i < CZ_PERF_SLOTS; i++) {
        if (complete)
            p->totals[cz_perf_source(p->group, i)] += v3d_rd(PERF_COUNT(i));
        v3d_wr(PERF_SELECT(i), saved->sources[i]);
        v3d_wr(PERF_COUNT(i), saved->previous[i]);
    }
    v3d_dsb();
    if (complete) p->samples++;
}


bool cz_v3d_busy(void)
{
    if (gpu_busy || g_lent) return true;
#ifndef CZ_V3D_HOST_TEST
    if (!cz_mutex_trylock(&g_mx)) return true;
    cz_mutex_unlock(&g_mx);
#endif
    return false;
}

/* Cooperative threads cannot switch between the busy check and acquisition.
 * A timeout poisons the guard, but must not leave a dead thread as owner. */
static void compute_acquire(void)
{
    cz_v3d_lock();
    gpu_busy = true;
    v3d_dsb();
}

static void compute_release(bool completed)
{
    if (completed) {
        v3d_dsb();
        gpu_busy = false;
    }
    cz_v3d_unlock();
}

int cz_v3d_submit_profiled(cz_v3d_frame_t *f, cz_v3d_stats_t *stats, cz_v3d_perf_t *p)
{
    if (!p) return cz_v3d_submit_frame(f, stats);
    if (cz_v3d_busy() || g_perf_on) return -CZ_EBUSY;
    cz_v3d_lock();
    perf_saved_t saved;
    int rc = perf_begin(p, &saved);
    if (!rc) {
        rc = cz_v3d_submit_frame(f, stats);
        perf_end(p, &saved, !rc);
    }
    cz_v3d_unlock();
    return rc;
}

/* Both LT and T formats store a 4x4 RGBA microtile in one cache line.
 * The tiled layout is non-linear, so clean each touched line explicitly. */
static bool patch_image(const cz_v3d_batch_t *b, u64 cached, u32 *dst, unsigned pitch, bool lt)
{
    const cz_v3d_dirty_t *d = &b->dirty;
    if (!cached || d->base != cached || !b->serial || b->bytes != 4 ||
        d->x0 >= d->x1 || d->y0 >= d->y1 || d->x1 > b->width || d->y1 > b->height)
        return false;
    /* Large bounding boxes are cheaper with one cache maintenance pass. */
    if (4u * (d->x1 - d->x0) * (d->y1 - d->y0) > b->width * b->height)
        return false;
    for (unsigned y = d->y0 & ~3u; y < d->y1; y += 4) {
        unsigned start = CZ_MAX(y, (unsigned)d->y0), end = CZ_MIN(y+4, (unsigned)d->y1);
        for (unsigned x = d->x0 & ~3u; x < d->x1; x += 4) {
            u32 *tile = dst + batch_pixel(x, y, pitch, lt);
            unsigned left = CZ_MAX(x, (unsigned)d->x0), right = CZ_MIN(x+4, (unsigned)d->x1);
            for (unsigned row = start; row < end; ++row)
                memcpy(tile + (row-y)*4 + (left-x), b->pixels + 4*(row*b->width + left), 4*(right-left));
            cz_dcache_clean(tile, 64);
        }
    }
    return true;
}

/* The V3D mutex serializes this single tiled copy across contexts. Grow
 * on demand, with an independent ceiling for POT and face padding. */
static int reserve_atlas(unsigned bytes)
{
    if (bytes > LINKED_LIMIT) return -CZ_ENOSYS;
    bytes = CZ_MAX(bytes, (unsigned)BATCH_BYTES);
    if (batch_capacity >= bytes) return 0;
    cz_free(batch_atlas);
    batch_capacity = 0;
    batch_serial = 0;
    memset(linked_serial, 0, sizeof(linked_serial));
    batch_atlas = cz_memalign(4096, bytes);
    if (!batch_atlas) return -CZ_ENOMEM;
    batch_capacity = bytes;
    return 0;
}

typedef struct {
    unsigned pitch, bytes;
    bool lt;
} linked_tile_t;

static linked_tile_t linked_tile(unsigned w, unsigned h)
{
    bool lt = w <= 16 || h <= 16;
    unsigned align = lt ? 4 : 32;
    unsigned pitch = roundup(w, align);
    return (linked_tile_t){pitch, pitch * roundup(h, align) * sizeof(u32), lt};
}

static int prepare_image(const cz_v3d_batch_t *b, unsigned offset, bool multi, u64 cached,
                         linked_tile_t tile)
{
    const bool lt = tile.lt;
    unsigned pitch = tile.pitch, size = tile.bytes;
    if (offset > batch_capacity || size > batch_capacity - offset || g_rec_variant != SHADER_REC_NV ||
        g_shader_flags_override != 0xffffffffu)
        return -CZ_ENOSYS;
    if (!batch_code) {
        batch_code = cz_dma_alloc(4 * BATCH_WORDS * sizeof(u64), 64);
        if (!batch_code) return -CZ_ENOMEM;
        for (unsigned i = 0; i < 3; i++)
            batch_shader(batch_code + i * BATCH_WORDS, i);
        batch_stencil_shader(batch_code + 3 * BATCH_WORDS);
    }
    if (!multi) memset(linked_serial, 0, sizeof(linked_serial));
    if (b->stencil) {
        batch_serial = 0;
        /* Never expose stale atlas content through an incomplete tile store. */
        memset(batch_atlas, 0, BATCH_BYTES);
        cz_dcache_clean_invalidate(batch_atlas, BATCH_BYTES);
        return 0;
    }
    if (!multi && b->serial && b->serial == batch_serial)
        return 0;
    u32 *dst = batch_atlas + offset / sizeof(u32);
    if (patch_image(b, cached, dst, pitch, lt)) {
        batch_serial = multi ? 0 : b->serial;
        return 0;
    }
    memset(dst, 0, size);
    const u8 *src = b->pixels;
    unsigned work = 0;
    for (unsigned y = 0; y < b->height; y++) {
        if (work >= 65536u) {
            cz_yield();
            work = 0;
        }
        work += b->width;
        for (unsigned x = 0; x < b->width; x++, src += b->bytes) {
            u32 colour;
            if (b->bytes == 1)
                colour = ((u32)*src << 24) | 0xffffffu;
            else
                memcpy(&colour, src, sizeof(colour));
            dst[batch_pixel(x, y, pitch, lt)] = colour;
        }
    }
    cz_dcache_clean(dst, size);
    batch_serial = multi ? 0 : b->serial;
    return 0;
}

static int prepare_batch(const cz_v3d_batch_t *b)
{
    linked_tile_t tile = linked_tile(b->width, b->height);
    int rc = reserve_atlas(tile.bytes);
    return rc ? rc : prepare_image(b, 0, false, batch_serial, tile);
}

/* AG100-R pp40-42. Level zero starts on a page boundary. Smaller
 * levels precede it in reverse order and use a power-of-two container.
 * Each face repeats this layout at a page-aligned stride. */
static unsigned linked_pot(unsigned n)
{
    unsigned p = 1;
    while (p < n) p *= 2;
    return p;
}

static linked_tile_t linked_level(const cz_v3d_batch_t *b, unsigned l)
{
    if (!l) return linked_tile(b->width, b->height);
    return linked_tile(CZ_MAX(1u, linked_pot(b->width) >> l),
                       CZ_MAX(1u, linked_pot(b->height) >> l));
}

static int prepare_linked(const cz_v3d_batch_t *t, unsigned count)
{
    if (count == 1 && !t->cube && !t->last_level) {
        linked_offset[0] = 0;
        return prepare_batch(t);
    }
    unsigned next = 0;
    unsigned duplicate[SL_NATIVE_TEXTURES];
    for (unsigned i = 0; i < count; ++i) {
        const cz_v3d_batch_t *b = t + i;
        unsigned j = 0;
        while (j < i && (t[j].pixels != b->pixels || t[j].width != b->width ||
               t[j].height != b->height || t[j].bytes != b->bytes || t[j].cube != b->cube ||
               t[j].object != b->object || t[j].last_level != b->last_level)) ++j;
        duplicate[i] = j;
        unsigned base, stride, bytes;
        if (j < i) {
            base = linked_offset[j];
            stride = linked_stride[j];
            bytes = 0;
        } else {
            unsigned prefix = 0;
            for (unsigned l = 1; l <= b->last_level; ++l) prefix += linked_level(b, l).bytes;
            prefix = roundup(prefix, 4096);
            base = next + prefix;
            stride = prefix + roundup(linked_level(b, 0).bytes, 4096);
            bytes = stride * (b->cube ? 6 : 1);
            if (bytes > LINKED_LIMIT - next) return -CZ_ENOSYS;
            next += bytes;
        }
        unsigned shape = (b->width << 16) | (b->height << 4) | b->last_level;
        if (linked_offset[i] != base || linked_size[i] != bytes || linked_stride[i] != stride ||
            linked_shape[i] != shape)
            memset(linked_serial + i, 0, (SL_NATIVE_TEXTURES - i) * sizeof(linked_serial[0]));
        linked_shape[i] = shape;
        linked_offset[i] = base;
        linked_stride[i] = stride;
        linked_size[i] = bytes;
    }
    int rc = reserve_atlas(next);
    if (rc) return rc;
    for (unsigned i = 0; i < count; ++i) {
        if (duplicate[i] != i) continue;
        for (unsigned f = 0; f < (t[i].cube ? 6u : 1u); ++f) {
            unsigned pos = linked_offset[i] + f * linked_stride[i];
            cz_v3d_batch_t image = t[i];
            for (unsigned l = 0; l <= image.last_level; ++l) {
                linked_tile_t tile = linked_level(t + i, l);
                if (l) {
                    pos -= tile.bytes;
                    image.width = CZ_MAX(1u, t[i].width >> l);
                    image.height = CZ_MAX(1u, t[i].height >> l);
                }
                if (f || l) {
                    image.dirty.base = 0;
                    image.pixels = image.image(image.object, f, l, &image.serial);
                    if (!image.pixels) return -CZ_EINVAL;
                }
                u64 *serial = &linked_serial[i][f * LINKED_LEVELS + l];
                if (image.serial && *serial == image.serial) continue;
                rc = prepare_image(&image, pos, true, *serial, tile);
                if (rc) return rc;
                *serial = image.serial;
            }
        }
    }
    return 0;
}

int cz_v3d_submit_linked(const cz_v3d_linked_draw_t *d)
{
    if (!d || !d->program || d->program->vary > 8 || !d->vertices || !d->out ||
        !d->width || (d->width & 7u) || !d->height || d->width > 512 || d->height > 512 ||
        !(d->line_width >= 0 && d->line_width <= 64) ||
        !d->count || d->count % (d->line_width ? 2u : 3u) || d->count > g_verts_cap ||
        ((uintptr_t)d->vertices & 3u) || ((uintptr_t)d->out & 15u) ||
        (d->depth && ((uintptr_t)d->depth_out & 15u)))
        return -CZ_EINVAL;
    if ((d->clip_x || d->clip_y || d->clip_w || d->clip_h) &&
        (!d->clip_w || !d->clip_h || (u32)d->clip_x + d->clip_w > d->width ||
         (u32)d->clip_y + d->clip_h > d->height)) return -CZ_EINVAL;
    if (d->range_count) {
        if (!d->ranges || d->range_count > cz_v3d_linked_range_limit(d->program)) return -CZ_EINVAL;
        unsigned remaining = d->count;
        for (unsigned i = 0; i < d->range_count; ++i) {
            unsigned n = d->ranges[i].count;
            if (!n || n > remaining || n % (d->line_width ? 2u : 3u)) return -CZ_EINVAL;
            remaining -= n;
        }
        if (remaining) return -CZ_EINVAL;
    }
    if (d->indices) {
        if (((uintptr_t)d->indices & 1u) || !d->vertex_count || d->vertex_count > 65536u)
            return -CZ_EINVAL;
        /* Sharing vertices across uniform changes would let a transformed
         * vertex stand in for one computed with different inputs. */
        unsigned first = 0, lower = 0;
        for (unsigned i = 0; i < (d->range_count ? d->range_count : 1); ++i) {
            unsigned end = first + (d->range_count ? d->ranges[i].count : d->count);
            unsigned highest = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
            /* Both limits are constant inside this uniform range. */
            if (end - first >= 8) {
                uint16x8_t lo = vld1q_u16(d->indices + first), hi = lo;
                first += 8;
                while (end - first >= 8) {
                    uint16x8_t ids = vld1q_u16(d->indices + first);
                    lo = vminq_u16(lo, ids);
                    hi = vmaxq_u16(hi, ids);
                    first += 8;
                }
                highest = vmaxvq_u16(hi);
                if (vminvq_u16(lo) < lower || highest >= d->vertex_count) return -CZ_EINVAL;
            }
#endif
            for (; first < end; ++first) {
                unsigned id = d->indices[first];
                if (id < lower || id >= d->vertex_count) return -CZ_EINVAL;
                if (id > highest) highest = id;
            }
            lower = highest + 1;
        }
    } else if (d->vertex_count) return -CZ_EINVAL;
    if (d->program->attribute_words > 32 || (d->vertex_stride & 3u) ||
        d->vertex_stride > 255 ||
        (d->vertex_stride ? d->vertex_stride : 32u) < linked_bytes(d->program)) return -CZ_EINVAL;
    const cz_v3d_batch_t *t = d->texture;
    if (d->depth_func > 8 || d->stencil_words > 3 || d->sample_index > 4 ||
        (d->stencil_words && !d->reload_depth) ||
        (d->msaa4 && (d->sample_index || d->retain || d->source_over || d->depth_out ||
                      d->reload_depth || d->stencil_words))) return -CZ_EINVAL;
    if (d->faces > 3 || (d->reload_depth && (!d->depth || !d->depth_out || !d->packed_depth)))
        return -CZ_EINVAL;
    if ((d->vp_x || d->vp_y || d->vp_w || d->vp_h) &&
        (!d->vp_w || !d->vp_h || d->vp_x + d->vp_w > d->width ||
         d->vp_y + d->vp_h > d->height)) return -CZ_EINVAL;
    if (d->texture_count > SL_NATIVE_TEXTURES || (!t && d->texture_count)) return -CZ_EINVAL;
    unsigned textures = d->texture_count ? d->texture_count : !!t;
    for (unsigned i = 0; i < textures; ++i) {
        const cz_v3d_batch_t *b = t + i;
        if (!b->pixels || b->stencil || !b->width || !b->height ||
            b->width > 1024 || b->height > 1024 || (b->bytes != 1 && b->bytes != 4) ||
            ((b->mode >> 4) & 7u) > 5 || b->last_level >= LINKED_LEVELS ||
            (b->cube && b->width != b->height) ||
            ((b->last_level || b->cube) && !b->image)) return -CZ_EINVAL;
    }
    if (cz_platform() != CZ_PLATFORM_HW) return -CZ_ENODEV;
    if (cz_v3d_busy()) return -CZ_EBUSY;
    int rc = cz_v3d_init();
    if (rc) return rc;
    /* The FX raster state disables early Z, including for discard. */
    cz_v3d_gl_draw_t draw = {
        .mode = d->line_width ? 1 : CZ_V3D_PRIM_TRIANGLES, .count = d->count, .how = CZ_V3D_HOW_FX,
        .vp = {d->vp_x, d->vp_y, d->vp_w ? d->vp_w : d->width, d->vp_h ? d->vp_h : d->height},
        .fx = {.faces = d->faces ? d->faces : 3, .zfunc = !d->depth ? 7 :
                   d->depth_func ? d->depth_func - 1 : d->lequal ? 3 : 1,
               .zwrite = d->depth && !d->depth_read_only,
               .clip = {(i16)d->clip_x, (i16)d->clip_y,
                        (i16)(d->clip_w ? d->clip_w : d->width),
                        (i16)(d->clip_h ? d->clip_h : d->height)}}
    };
    /* A quarter-pixel viewport shift evaluates coverage and interpolants
     * at the same four positions as the retained software sample planes. */
    if (d->sample_index) {
        unsigned j = d->sample_index - 1;
        draw.vp[0] += (j & 1) ? -.25f : .25f;
        draw.vp[1] += (j & 2) ? -.25f : .25f;
    }
    cz_v3d_frame_t f = {
        .draws = &draw, .num_draws = 1, .w = (int)d->width, .h = (int)d->height,
        .out_rgb565 = d->out, .clear_rgb565 = d->clear, .store_ms = true, .msaa4 = d->msaa4
    };
    const unsigned pixels = d->width * d->height;
    cz_v3d_lock();
    if (t) rc = prepare_linked(t, textures);
    if (!rc) {
        if (d->depth && d->depth_out)
            v3d_cache_clean_invalidate(d->depth_out, pixels * sizeof(*d->depth_out));
        rc = submit_internal(&f, NULL, NULL, d);
    }
    cz_v3d_unlock();
    if (!rc && d->depth && d->depth_out) {
        /* Reuse the caller's depth plane as the DMA target. No per-draw
         * allocation and no Z/S traffic through the TMU atlas. */
        if (v3d_cached(d->depth_out))
            cz_dcache_invalidate(d->depth_out, pixels * sizeof(*d->depth_out));
        if (d->packed_depth) return 0;
        for (unsigned i = 0; i < pixels; i++) {
            u32 zs;
            memcpy(&zs, &d->depth_out[i], sizeof(zs));
            /* The tile store writes S in bits 7:0, Z in 31:8. */
            d->depth_out[i] = (float)(zs >> 8) * (1.0f / 16777215.0f);
        }
    }
    return rc;
}

int cz_v3d_submit_batch(const cz_v3d_frame_t *frame, const cz_v3d_batch_t *b)
{
    if (!frame || !b || !b->vertices || !frame->out_rgb565 ||
        (b->retain && (b->stencil || frame->msaa4 || ((uintptr_t)frame->out_rgb565 & 15u))) ||
        (!b->stencil && (!b->pixels || !b->width || !b->height ||
         b->width > 1024 || b->height > 1024 || (b->bytes != 1 && b->bytes != 4))) ||
        (b->stencil && (frame->msaa4 || frame->w > CZ_LCD_WIDTH || frame->h > CZ_LCD_HEIGHT ||
                        b->op > 7 || b->width || b->height)) ||
        !b->w || !b->h || b->x + b->w > frame->w || b->y + b->h > frame->h ||
        frame->count < 3 || frame->count > g_verts_cap || frame->count % 3 ||
        b->blend > CZ_V3D_BATCH_STRAIGHT || (b->mode & 0x60u))
        return -CZ_EINVAL;
    if (cz_platform() != CZ_PLATFORM_HW || !g_verts)
        return -CZ_ENODEV;
    if (cz_v3d_busy()) return -CZ_EBUSY;
    cz_v3d_lock();
    int rc = prepare_batch(b);
    if (!rc) {
        u32 p[] = { V3D_BUS(batch_atlas), (b->height << 20) | (b->width << 8) | b->mode };
        if (b->stencil)
            p[0] = 0xf0000000u | (1u << 25) | ((u32)b->op << 22) | (1u << 19) |
                   (7u << 16) | ((u32)b->ref << 8) | 255u;
        cz_v3d_frame_t f = {.verts = g_verts, .mode = CZ_V3D_PRIM_TRIANGLES,
            .w = frame->w, .h = frame->h, .count = frame->count,
            .out_rgb565 = frame->out_rgb565, .clear_rgb565 = frame->clear_rgb565,
            .store_ms = true, .msaa4 = frame->msaa4, .uniforms = p, .num_uniforms = b->stencil ? 1u : 2u};
        cz_dcache_clean(b->vertices, (size_t)f.count * 36);
        rc = submit_internal(&f, NULL, b, NULL);
        if (!rc && b->stencil) {
            unsigned pixels = (unsigned)(f.w * f.h);
            cz_dcache_invalidate(batch_atlas, pixels * sizeof(u32));
            for (unsigned i = 0; i < pixels; i++) {
                /* All 24 depth bits are zero. Collapse the stencil byte
                 * independently of the Z24/S8 byte order. */
                u32 z = batch_atlas[i];
                b->stencil[i] = (u8)(z | (z >> 8) | (z >> 16) | (z >> 24));
            }
        }
    }
    cz_v3d_unlock();
    return rc;
}

int cz_vc_launch_one(const u32 *control)
{
    return cz_vc_launch_profiled(control, NULL);
}

/* AG100-R tables 33 and 69: 4 horizontal vectors per reservation unit.
 * Use only the reserved rows. The submission mutex still excludes draws. */
unsigned cz_vc_worker_limit(unsigned rows)
{
    if (!rows || rows > 64 || cz_platform()!=CZ_PLATFORM_HW || !g_info.present)
        return 0;
    unsigned reserved = firmware_vpm * 4u;
    unsigned available = CZ_MIN(64u,CZ_MIN(reserved,g_info.vpm_kb*16u));
    return CZ_MIN(12u,CZ_MIN(g_info.qpus_total,available/rows));
}

/* AG100-R tables 65-68. The queue is reserved for one built-in group
 * at a time. Never reset firmware counters, including across wrap. */
enum { SRQPC = 0x430, SRQUA = 0x434, SRQUL = 0x438, SRQCS = 0x43c };
static struct {
    vc_srq_ticket *owner;
    u64 generation, start;
    unsigned work;
    u8 expected;
    bool shared;
} srq;

static int begin_srq(vc_srq_ticket *ticket, const u32 *control, unsigned words,
                     bool shared, unsigned workers, unsigned reserved_rows)
{
    if (!ticket || !control || !words || words > 128 || !workers || workers > VC_ADD_WORKERS)
        return -CZ_EINVAL;
    if (workers > cz_vc_worker_limit(reserved_rows))
        return -CZ_ENODEV;
    if (cz_v3d_busy())
        return -CZ_EBUSY;
    u32 status = v3d_rd(SRQCS);
    u8 before = (u8)(status >> 16);
    if ((status & 0xbf) || (u8)(status >> 8) != before)
        return -CZ_EBUSY;
    compute_acquire();
    v3d_flush_caches();
    for (unsigned w = 0; w < workers; ++w) {
        v3d_wr(SRQUA, control[2*w]);
        v3d_wr(SRQUL, words);
        v3d_dsb();
        v3d_wr(SRQPC, control[2*w+1]);
        v3d_dsb();
    }
    srq.start = cz_time_us();
    srq.work = words * workers;
    srq.expected = (u8)(before + workers);
    srq.shared = shared;
    srq.owner = ticket;
    ticket->generation = ++srq.generation;
    return 0;
}

static int begin_group(vc_srq_ticket *ticket, const u32 *control, unsigned words,
                       bool shared, unsigned workers, unsigned rows)
{
    if (!rows || rows > 8 || words % (shared ? 3u : 2u)) return -CZ_EINVAL;
    return begin_srq(ticket,control,words,shared,workers,2*rows);
}

int cz_vc_group_begin(vc_srq_ticket *ticket, const u32 *control, unsigned words,
                      unsigned workers, unsigned rows)
{
    return begin_group(ticket, control, words, true, workers, rows);
}

/* Use absolute offsets from the last launch so CPU preparation and
 * scheduler latency both count towards the original wait windows. */
static u32 srq_wait_until(u32 status, unsigned offset)
{
    if ((u8)(status >> 16) == srq.expected) return status;
    u64 elapsed = cz_time_us() - srq.start;
    if (elapsed >= offset) return status;
    cz_sleep_us(offset - elapsed);
    return v3d_rd(SRQCS);
}

int cz_vc_group_finish(vc_srq_ticket *ticket)
{
    if (!ticket || ticket != srq.owner || ticket->generation != srq.generation)
        return -CZ_EINVAL;
    srq.owner = NULL;          /* consume before any sleep, retaining gpu_busy */
    u32 status = v3d_rd(SRQCS);
    unsigned offset = 8 + srq.work;
    status = srq_wait_until(status, offset);
    if (srq.shared) {
        unsigned extra = srq.work / 4 + 1;
        status = srq_wait_until(status, offset += extra);
        status = srq_wait_until(status, offset += extra);
    }
    status = srq_wait_until(status, offset += 60);
    status = srq_wait_until(status, offset += 300);
    status = srq_wait_until(status, offset + 25000);
    if ((status & 0xbf) || (u8)(status >> 16) != srq.expected ||
        (u8)(status >> 8) != srq.expected) {
        compute_release(false);
        CZ_LOGE("v3d", "SRQ quarantine: SRQCS=%08x ERRSTAT=%08x", status, v3d_rd(R_ERRSTAT));
        return -CZ_ETIMEDOUT;
    }
    v3d_dsb();
    compute_release(true);
    return 0;
}

/* Standalone vertex capture. A timeout can leave DMA outstanding. Keep
 * all GPU-visible addresses in private static storage under the same
 * quarantine as SRQ, never in a caller stack or deletable GL object.
 * No cooperative yield occurs between the busy check and begin_srq. */
int cz_v3d_feedback(const sl_native_code_t *s, const u32 *values, unsigned count,
                    const float *inputs, unsigned in_rows, float *outputs, unsigned out_rows)
{
    static struct {
        _Alignas(64) u64 code[SL_NATIVE_WORDS];
        _Alignas(64) u32 fifo[128];
        _Alignas(64) float in[32*16], out[37*16];
    } tf;
    if (!s || !s->words || s->words > SL_NATIVE_WORDS || s->count > 124 ||
        count > SL_NATIVE_VERTEX_WORDS || (count && !values) ||
        !inputs || !in_rows || in_rows > 32 || !outputs || !out_rows || out_rows > 37)
        return -CZ_EINVAL;
    if (cz_platform() != CZ_PLATFORM_HW) return -CZ_ENODEV;
    int rc = cz_v3d_init();
    if (rc) return rc;
    unsigned rows = CZ_MAX(in_rows,out_rows);
    if (!cz_vc_worker_limit(rows)) return -CZ_ENOSYS;
    if (cz_v3d_busy()) return -CZ_EBUSY;
    unsigned words = 0;
    for (unsigned i=0; i<in_rows; i+=V3D_TF_BLOCK)
        tf.fifo[words++] = V3D_BUS(tf.in+16*i);
    u64 io[13];
    qpu_asm_t check = {io,0,CZ_ARRAY_SIZE(io),-1,-1,0};
    v3d_tf_load(&check,in_rows);
    unsigned prefix = check.n;
    v3d_tf_store(&check,out_rows);
    if (s->words < prefix+7 || memcmp(s->code,io,prefix*8) ||
        memcmp(s->code+s->words-7,io+prefix,4*8)) return -CZ_EINVAL;
    for (unsigned i=0; i<s->count; ++i) {
        unsigned src = s->input[i];
        u32 *dst = tf.fifo + words++;
        if (src < count) *dst = values[src];
        else if (src >= SL_NATIVE_INDEXED && src < SL_NATIVE_INDEXED+SL_NATIVE_PICKS) {
            if (!cz_v3d_linked_pick(&s->pick[src-SL_NATIVE_INDEXED],values,count,dst))
                return -CZ_EINVAL;
        } else return -CZ_ENOSYS;
    }
    tf.fifo[words++] = V3D_BUS(tf.out);
    memcpy(tf.in,inputs,in_rows*64);
    memcpy(tf.code,s->code,s->words*8);
    cz_dcache_clean(tf.code,s->words*8);
    cz_dcache_clean(tf.fifo,words*4);
    cz_dcache_clean(tf.in,in_rows*64);
    cz_dcache_clean_invalidate(tf.out,out_rows*64);
    u32 control[2] = {V3D_BUS(tf.fifo),V3D_BUS(tf.code)};
    vc_srq_ticket ticket;
    rc = begin_srq(&ticket,control,words,false,1,rows);
    if (!rc) rc = cz_vc_group_finish(&ticket);
    if (!rc) {
        cz_dcache_invalidate(tf.out,out_rows*64);
        memcpy(outputs,tf.out,out_rows*64);
    }
    return rc;
}

int cz_vc_submit_vadd(const u32 *control, unsigned words, bool shared)
{
    vc_srq_ticket ticket;
    int rc = begin_group(&ticket, control, words, shared, 1, 1);
    return rc < 0 ? rc : cz_vc_group_finish(&ticket);
}

int cz_vc_submit_group(const u32 *control, unsigned words, unsigned workers, unsigned rows)
{
    vc_srq_ticket ticket;
    int rc = cz_vc_group_begin(&ticket, control, words, workers, rows);
    return rc < 0 ? rc : cz_vc_group_finish(&ticket);
}

static int launch(const u32 *control, unsigned workers, unsigned rows, cz_v3d_perf_t *p)
{
    if (cz_platform() != CZ_PLATFORM_HW || !cz_v3d_available())
        return -CZ_ENODEV;
    if (!workers || !control || ((uintptr_t)control & 15u))
        return -CZ_EINVAL;
    if (cz_v3d_busy())
        return -CZ_EBUSY;
    if (rows && workers > cz_vc_worker_limit(rows)) return -CZ_ENODEV;
    compute_acquire();
    perf_saved_t saved;
    int rc = perf_begin(p, &saved);
    if (rc < 0) {
        compute_release(true);
        return rc;
    }
    /* One [uniform bus, program bus] pair per worker, flush caches, timeout in ms. */
    u32 args[4] = {workers, CZ_DMA_BUS(control), 0, 250};
    v3d_dsb();
    int n = cz_mbox_call_tag(0x00030011u, args, sizeof(args), sizeof(args));
    v3d_dsb();
    perf_end(p, &saved, n == 4 && !args[0]);
    /* An unrecognised tag did not start work. For ambiguous failures keep
     * the job and its VPM reservation quarantined until reboot. */
    compute_release(n == -CZ_ENOSYS || (n == 4 && !args[0]));
    if (n < 0)
        return n;
    if (n != 4)
        return -CZ_EPROTO;
    return args[0] ? -CZ_ETIMEDOUT : 0;
}

#ifdef CZ_LAB_SWEEP
/* Single worker, two uniform addresses, at most nine VPM rows. */
int cz_vc_sweep_profiled(const u32 *control, cz_v3d_perf_t *p)
{
    if (!p || !control || ((uintptr_t)control & 15u)) return -CZ_EINVAL;
    if (cz_v3d_busy() || !cz_vc_worker_limit(9)) return -CZ_EBUSY;
    perf_saved_t saved;
    int rc = perf_begin(p, &saved);
    if (rc < 0) return rc;
    vc_srq_ticket ticket;
    rc = begin_group(&ticket, control, 2, false, 1, 5);
    if (!rc) rc = cz_vc_group_finish(&ticket);
    perf_end(p, &saved, !rc);
    return rc;
}
#endif

int cz_vc_launch_profiled(const u32 *control, cz_v3d_perf_t *p)
{
    return launch(control,1,0,p);
}

int cz_vc_launch_group(const u32 *control, unsigned workers, unsigned rows)
{
    if (!rows || !workers || workers>12) return -CZ_EINVAL;
    return launch(control,workers,rows,NULL);
}
