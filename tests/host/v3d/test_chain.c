/* drivers/vc/v3d_chain.c and `v3d dmaloop` on a simulated board: DMA control
 * blocks are executed one by one against the V3D's list registers, SPI0, the
 * LCD's DC pin and the PWM pacer, in simulated time.  The simulation refuses
 * what the hardware would get silently wrong (a pass started while one runs,
 * uniforms changed under a running pass, SPI set up during a transfer, DC
 * moved during a transfer) and records which frame's uniforms every
 * picture on the panel was drawn with. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/tty.h>
#include <cz/v3d_chain.h>
#include <cz/display_lcd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "v3d_chain_priv.h"
void cz_v3d_lock(void) {}
void cz_v3d_unlock(void) {}

static int checks, failures, verbose;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

int cz_v3d_dma_loop(cz_tty_t *tty, int seconds, const char *mode);

/* ---- memory: 30-bit addresses, as the DMA engines see them ------------------ */
#define POOL      0x10000000ul
#define POOL_SIZE (64ul << 20)
typedef struct { u32 at, size; } block_t;
static block_t blocks[64];
static u32 nblocks, pool_top;
static long live, fail_dma = -1;
void *cz_dma_alloc(size_t n, size_t align)
{
    if (fail_dma >= 0 && fail_dma-- == 0) return NULL;
    if (!live) { nblocks = 0; pool_top = 0; }                  /* all given back */
    if (align < 64) align = 64;
    pool_top = (u32)((pool_top + align - 1) & ~(align - 1));
    if (pool_top + n > POOL_SIZE || nblocks == 64) abort();
    blocks[nblocks++] = (block_t){ pool_top, (u32)n };
    void *p = (void *)(POOL + pool_top);
    memset(p, 0xA5, n);                                        /* the pool is not zeroed */
    pool_top += (u32)n + 64;
    live++;
    return p;
}
void cz_dma_free(void *p) { live -= p != NULL; }
static long heap;
void *cz_calloc(size_t n, size_t s) { heap++; return calloc(n, s); }
void *cz_malloc(size_t n) { heap++; return malloc(n); }
void cz_free(void *p) { heap -= p != NULL; free(p); }
/* A whole range inside one allocation? */
static u8 *ram(u32 addr, u32 len)
{
    const u32 a = (addr & 0x3FFFFFFFu) - (u32)POOL;
    for (u32 i = 0; i < nblocks; i++)
        if (a >= blocks[i].at && a + len <= blocks[i].at + blocks[i].size) return (u8 *)(POOL + a);
    return a >= POOL_SIZE && a + len <= POOL_SIZE + (1u << 17) ? (u8 *)(POOL + a) : NULL;    /* the uniforms */
}

/* ---- the board ------------------------------------------------------------------ */
enum { BIN_US = 900, RENDER_US = 6000 };
#define R_V3D 0x7EC00000u
#define R_SPI 0x7E204000u
static struct {
    u64 now;
    struct { u32 cb; u64 at; bool on; cz_dma_irq_fn fn; void *arg; } ch[15];
    u32 used, lite;
    u64 bin_done, render_done;         /* 0: idle                            */
    bool bfc, rfc, hang;
    u32 ca[2], cs, clk, dlen, sent;
    u64 spi_done;
    bool dc, tx, pacer, raw, lease, lent;
    bool raw_fails, lease_fails, submit_fails;
    u8  *out;                          /* what the V3D draws into             */
    u32 *unif;
    u32  drawing, shown[4096], nshown, irqs, resets, submits, pixels;
    bool ramwr, woken;
    const void *spi_from;
    char err[160];
} S;
static void bad(const char *fmt, ...)
{
    if (*S.err) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(S.err, sizeof(S.err), fmt, ap);
    va_end(ap);
}
static void settle(void)               /* what has finished by now            */
{
    if (S.bin_done && S.now >= S.bin_done && !S.hang) { S.bin_done = 0; S.bfc = true; }
    if (S.render_done && S.now >= S.render_done && !S.hang) {
        S.render_done = 0;
        S.rfc = true;
        for (u32 i = 0; i < 320 * 170 * 2; i += 4) memcpy(S.out + i, &S.drawing, 4);
    }
    if (S.tx && S.now >= S.spi_done && S.sent == S.dlen) S.tx = false;
}
static u32 rd(u32 r)
{
    settle();
    if (r == R_V3D + 0x134) return S.bfc;
    if (r == R_V3D + 0x138) return S.rfc;
    if (r == 0x7E003004u) return (u32)S.now;
    /* as measured on the device: DONE is up from the first byte on, and only TA
     * going down (ADCS) tells that the last bit has left */
    if (r == R_SPI) return (S.cs & ~(1u << 7)) | 1u << 16 | (u32)S.tx << 7;
    bad("read of register %08x", r);
    return 0;
}
static void wr(u32 r, u32 v, u32 len)
{
    settle();
    if (r >= 0x7E007000u && r < 0x7E007F00u) {             /* another channel  */
        const u32 c = (r >> 8) & 15, off = r & 0xFF;
        if (!(S.used >> c & 1)) bad("channel %u is not ours", c);
        if (off == 4) S.ch[c].cb = v;
        if (off == 0 && (v & 1)) { if (S.ch[c].on) bad("channel %u started twice", c); S.ch[c].on = true; S.ch[c].at = S.now; }
        return;
    }
    if (r == 0x7E20C018u) { if (!S.pacer) bad("the pacer is off"); return; }
    if (len != 4) { bad("%u bytes to register %08x", len, r); return; }
    switch (r) {
    case R_V3D + 0x134: S.bfc = false; break;
    case R_V3D + 0x138: S.rfc = false; break;
    case R_V3D + 0x20: case R_V3D + 0x24: case R_V3D + 0x308: case R_V3D + 0x30C: break;
    case R_V3D + 0x110: S.ca[0] = v; break;
    case R_V3D + 0x114: S.ca[1] = v; break;
    case R_V3D + 0x108:
        if (S.bin_done || S.render_done) bad("binning started during a pass");
        if (S.ca[0] != 0xC0001000u || v != 0xC0001100u) bad("bin list");
        S.bin_done = S.now + BIN_US;
        S.drawing = S.unif[0];
        break;
    case R_V3D + 0x10C:
        if (S.bin_done || S.render_done) bad("rendering started during a pass");
        if (S.ca[1] != 0xC0002000u || v != 0xC0002200u) bad("render list");
        if (S.tx && (const u8 *)S.spi_from >= S.out && (const u8 *)S.spi_from < S.out + 320 * 170 * 2)
            bad("rendering into a frame that is being sent");
        S.render_done = S.now + RENDER_US;
        break;
    case R_SPI:
        if (S.tx) bad("SPI set up during a transfer");
        S.cs = v;
        if (v & 1u << 7) { S.tx = true; S.sent = 0; S.spi_done = ~0ull; }
        break;
    case R_SPI + 8: if (S.tx) bad("SPI clock changed"); S.clk = v; break;
    case R_SPI + 12: if (S.tx) bad("SPI length changed"); S.dlen = v; S.sent = v + 1; break;
    case 0x7E20001Cu: case 0x7E200028u:
        if (S.tx) bad("DC moved during a transfer");
        if (v != 1u << CZ_LCD_GPIO_DC) bad("another pin");
        S.dc = r == 0x7E20001Cu;
        break;
    default: bad("write of register %08x", r);
    }
}
static void to_spi(const u8 *p, u32 len)
{
    if (!S.tx || S.sent + len > S.dlen) { bad("%u bytes to an idle SPI", len); return; }
    S.sent += len;
    S.spi_done = S.now + (S.dc ? len / 8 : 5);             /* about 64 MHz    */
    if (!S.dc) {
        if (len != 4 || p[3] != 0x2C) bad("command");
        if (S.clk != 111) bad("command clock");
        S.ramwr = true;
        S.pixels = 0;
        return;
    }
    if (S.render_done && p >= S.out && p < S.out + 320 * 170 * 2) bad("sending a frame that is being drawn");
    if (S.clk != 22) bad("data clock");
    if (!S.ramwr) bad("pixels without RAMWR");
    if (S.pixels == 0) S.spi_from = p; else if ((const u8 *)S.spi_from + S.pixels != p) bad("the parts do not join");
    S.pixels += len;
    if (S.pixels == 320 * 170 * 2) {
        S.ramwr = false;
        u32 v;
        memcpy(&v, p, 4);
        if (S.nshown < 4096) S.shown[S.nshown] = v;
        S.nshown++;
    }
}
static void step(int c)                                  /* one control block */
{
    const cz_dma_cb_t *cb = (const cz_dma_cb_t *)(const void *)ram(S.ch[c].cb, 32);
    if (!cb || (S.ch[c].cb & 31)) { bad("channel %d: block at %08x", c, S.ch[c].cb); S.ch[c].on = false; return; }
    const cz_dma_cb_t b = *cb;
    u32 cost = 1;
    if (b.ti & CZ_DMA_TI_SRC_DREQ) { S.ch[c].at = ~0ull; return; }      /* the RX drain */
    if (b.ti & CZ_DMA_TI_TDMODE) {
        if (S.lite >> c & 1) bad("2D on a lite channel");
        const u32 rows = (b.txfr_len >> 16) + 1;
        const u8 *s = ram(b.source_ad, rows * 2 - 1);
        u8 *d = ram(b.dest_ad, rows * 2 - 1);
        if (!s || !d || (b.txfr_len & 0xFFFF) != 1 || b.stride != 0x10001) { bad("2D block"); return; }
        for (u32 i = 0; i < rows; i++) d[i * 2] = s[i * 2];
        cost = rows / 8;
    } else {
        static u8 tmp[65536];
        const bool sp = b.source_ad >> 24 == 0x7E, dp = b.dest_ad >> 24 == 0x7E;
        const u32 len = b.txfr_len;
        if (len > 65535) { bad("%u bytes in a block", len); return; }
        if (sp) { const u32 v = rd(b.source_ad); memcpy(tmp, &v, 4); if (len != 4) bad("register length"); }
        else {
            const u8 *s = ram(b.source_ad, len);
            if (!s) { bad("read of %u bytes at %08x", len, b.source_ad); return; }
            memcpy(tmp, s, len);
        }
        if (dp && b.dest_ad == R_SPI + 4) to_spi(sp ? tmp : ram(b.source_ad, len), len);
        else if (dp) { u32 v; memcpy(&v, tmp, 4); if (b.dest_ad == 0x7E20C018u) cost = 50; wr(b.dest_ad, v, len); }
        else {
            u8 *d = ram(b.dest_ad, len);
            if (!d) { bad("write of %u bytes at %08x", len, b.dest_ad); return; }
            settle();
            if ((S.bin_done || S.render_done) && d < (u8 *)S.unif + 4096 && d + len > (u8 *)S.unif)
                bad("uniforms changed under a pass");
            memcpy(d, tmp, len);
        }
        if (len > 4 && !(b.ti & CZ_DMA_TI_SRC_INC)) bad("source does not move");
    }
    S.ch[c].cb = cb->nextconbk;                          /* loaded after the copy */
    S.ch[c].on = S.ch[c].cb != 0;
    S.ch[c].at = S.now + cost;
    /* seen only when the next block keeps the line up for a while, as on the device */
    if (b.ti & CZ_DMA_TI_INTEN) {
        const cz_dma_cb_t *next = S.ch[c].on ? (const cz_dma_cb_t *)(const void *)ram(S.ch[c].cb, 32) : NULL;
        if (!next || ((next->ti & CZ_DMA_TI_INTEN) && next->dest_ad == 0x7E20C018u)) { S.irqs++; if (S.ch[c].fn) S.ch[c].fn(c, S.ch[c].arg); }
    }
}
static void run(u64 until, bool wake)
{
    while (S.now < until && !(wake && S.woken) && !*S.err) {
        int next = -1;
        for (int c = 0; c < 15; c++)
            if (S.ch[c].on && (next < 0 || S.ch[c].at < S.ch[next].at)) next = c;
        if (next < 0 || S.ch[next].at > until) { S.now = until; break; }
        if (S.ch[next].at > S.now) S.now = S.ch[next].at;
        step(next);
    }
}

/* ---- the kernel ------------------------------------------------------------------- */
void cz_log(int level, const char *tag, const char *fmt, ...) { }
cz_platform_t cz_platform(void) { return CZ_PLATFORM_HW; }
u64 cz_time_us(void) { return S.now; }
void cz_delay_us(u32 us) { S.now += us; }
void cz_sleep_ms(u32 ms) { run(S.now + ms * 1000ull, false); }
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { }
void cz_waitq_init(cz_waitq_t *w) { }
void cz_waitq_wake_all(cz_waitq_t *w) { S.woken = true; }
int cz_waitq_wait_until(cz_waitq_t *w, u64 dl)
{
    S.woken = false;
    run(dl, true);
    return S.woken ? 0 : -CZ_ETIMEDOUT;
}
void cz_sched_stats(cz_sched_stats_t *s) { memset(s, 0, sizeof(*s)); s->idle_us = S.now; }
static char text[4096];
int cz_tty_printf(cz_tty_t *t, const char *f, ...)
{
    const size_t n = strlen(text);
    va_list ap;
    va_start(ap, f);
    vsnprintf(text + n, sizeof(text) - n, f, ap);
    va_end(ap);
    return 0;
}
int cz_dma_channel_alloc(void)
{
    for (int c = 14; c >= 0; c--)                        /* lite ones first, as drivers/soc/dma.c */
        if (!(S.used >> c & 1)) { S.used |= 1u << c; return c; }
    return -CZ_EBUSY;
}
void cz_dma_channel_free(int c) { if (!(S.used >> c & 1) || S.ch[c].on) bad("free of channel %d", c); S.used &= ~(1u << c); }
bool cz_dma_is_lite(int c) { return S.lite >> c & 1; }
int cz_dma_set_callback(int c, cz_dma_irq_fn fn, void *arg) { S.ch[c].fn = fn; S.ch[c].arg = arg; return 0; }
static u32 first_cb;
void cz_dma_start(int c, cz_dma_cb_t *cb)
{
    S.ch[c].cb = CZ_PHYS_TO_BUS(cb);
    S.ch[c].on = true;
    S.ch[c].at = S.now;
    if (!(cb->ti & CZ_DMA_TI_SRC_DREQ)) first_cb = S.ch[c].cb;
}
void cz_dma_stop(int c) { S.ch[c].on = false; }
u32 cz_dma_current_cb(int c) { return S.ch[c].cb; }
int cz_dma_wait(int c, int ms)
{
    const u64 dl = S.now + (u64)ms * 1000;
    while (S.ch[c].on && S.now < dl && !*S.err) run(S.now + 100 < dl ? S.now + 100 : dl, false);
    return S.ch[c].on ? -CZ_ETIMEDOUT : 0;
}
int cz_mbox_get_clock_rate_measured(u32 clk, u32 *hz) { *hz = 300000000; return 0; }
u32 cz_soc_core_clock(void) { return 400000000; }
u32 cz_spi_actual_hz(u32 hz) { return 64000000; }
int cz_clk_set(int id, u32 hz, u32 *got) { *got = hz; return 0; }
void cz_clk_stop(int id) { S.pacer = false; }
void test_pwm_wr(u32 off, u32 v) { if (off == 0) S.pacer = (v & 0x21) == 0x21; }
void cz_st7789_raw_spi(cz_spi_cfg_t *d, u32 *hz) { memset(d, 0, sizeof(*d)); *hz = 10000000; }
int cz_st7789_raw_begin(void) { if (S.raw_fails) return -CZ_EAGAIN; S.raw = true; return 0; }
void cz_st7789_raw_end(void) { if (!S.raw || S.lease) bad("raw_end"); S.raw = false; }
int cz_spi_lease(const cz_spi_cfg_t *c, u32 hz, cz_spi_lease_t *o)
{
    if (S.lease_fails) return -CZ_EBUSY;
    *o = (cz_spi_lease_t){ .cs_base = 3, .cdiv_data = 22, .cdiv_cmd = 111 };
    S.lease = true;
    return 0;
}
void cz_spi_lease_end(void) { if (!S.lease) bad("lease_end"); S.lease = false; }

/* ---- drivers/vc/v3d.c: uniforms that name their frame and draw ------------------------ */
static cz_v3d_gl_vertex_t vbuf[64];
static u32 unif_mem_words;
cz_v3d_gl_vertex_t *cz_v3d_gl_vertex_buffer(u32 *n) { *n = 64; return vbuf; }
u32 cz_v3d_gl_build_uniforms(const cz_v3d_gl_draw_t *d, u32 *u)
{
    const u32 n = d->lit ? 37 : 23;
    for (u32 i = 0; i < n; i++) memcpy(&u[i], &d->mvp[i % 16], 4);
    return n;
}
int cz_v3d_submit_frame(cz_v3d_frame_t *f, cz_v3d_stats_t *st)
{
    if (S.lent || S.submit_fails) return -CZ_EBUSY;
    S.submits++;
    S.out = (u8 *)f->out_rgb565;
    unif_mem_words = f->num_draws * 40;
    for (u32 i = 0; i < f->num_draws; i++) cz_v3d_gl_build_uniforms(&f->draws[i], S.unif + i * 40);
    memset(S.out, 0, 320 * 170 * 2);
    return 0;
}
int cz_v3d_lend(bool on) { if (on && S.lent) return -CZ_EBUSY; S.lent = on; return 0; }
int cz_v3d_reset(void) { S.resets++; S.bin_done = S.render_done = 0; S.hang = false; return 0; }
int cz_v3d_replay_info(cz_v3d_replay_t *r)
{
    *r = (cz_v3d_replay_t){ 0xC0001000u, 0xC0001100u, 0xC0002000u, 0xC0002200u, 0xC0003000u, 4096, S.unif, 40 };
    return 0;
}
const char *cz_v3d_last_stage(void) { return ""; }
u32 cz_v3d_hw_read(u32 off) { return rd(R_V3D + off); }
u32 cz_v3d_count_pixels(const u16 *fb, int w, int h, u16 bg) { return 0; }

/* ---- the tests -------------------------------------------------------------------------- */
static void board(u32 channels)
{
    memset(&S, 0, sizeof(S));
    S.used = ~channels & 0x7FFF;
    S.lite = 0x7F80;
    /* the uniform area lies behind the pool */
    S.unif = (u32 *)(POOL + POOL_SIZE);
    memset(S.unif, 0, 1 << 17);
    S.now = 1000;
}
static cz_v3d_gl_draw_t *pose(u32 n, u32 draws, bool lit)
{
    static cz_v3d_gl_draw_t d[CZ_V3D_GL_MAX_DRAWS];
    memset(d, 0, sizeof(d));
    for (u32 i = 0; i < draws; i++) {
        d[i].lit = lit;
        for (u32 k = 0; k < 16; k++) { const u32 v = n + (i << 12) + (k << 24); memcpy(&d[i].mvp[k], &v, 4); }
    }
    return d;
}
static bool unif_is(u32 n, u32 draws, bool lit)
{
    const cz_v3d_gl_draw_t *d = pose(n, draws, lit);
    for (u32 i = 0; i < draws; i++) {
        u32 u[40];
        const u32 k = cz_v3d_gl_build_uniforms(&d[i], u);
        if (memcmp(u, S.unif + i * 40, k * 4)) return false;
    }
    return true;
}
static void closed(const char *what, u32 channels)
{
    CHECK(!*S.err, "%s: %s", what, S.err);
    CHECK(!live && !heap, "%s: %ld DMA blocks, %ld heap blocks left", what, live, heap);
    CHECK(!S.raw && !S.lease && !S.lent && !S.pacer, "%s: raw %d lease %d lent %d pacer %d", what, S.raw, S.lease, S.lent, S.pacer);
    CHECK(S.used == (~channels & 0x7FFF), "%s: channels %x", what, S.used);
}

static void loop(u32 rows, u32 draws, bool lit, u32 channels)
{
    char what[64];
    snprintf(what, sizeof(what), "loop of %u, %u draws, channels %x", rows, draws, channels);
    board(channels);
    cz_v3d_chain_t *c = NULL;
    const cz_v3d_chain_cfg_t cfg = { .draws = pose(0, draws, lit), .num_draws = draws, .rows = rows };
    const int rc = cz_v3d_chain_open(&cfg, &c);
    CHECK(!rc, "%s: open %d", what, rc);
    if (rc) return;
    cz_v3d_chain_t *second;
    CHECK(cz_v3d_chain_open(&cfg, &second) == -CZ_EBUSY, "%s: a second chain", what);
    for (u32 i = 0; i < rows; i++) CHECK(!cz_v3d_chain_set(c, i, pose(i, draws, lit)), "%s: set", what);
    CHECK(cz_v3d_chain_set(c, rows, cfg.draws) == -CZ_EINVAL, "%s: row out of range", what);
    CHECK(cz_v3d_chain_push(c, cfg.draws, 0) == -CZ_EINVAL, "%s: push into a loop", what);
    for (int again = 0; again < 2; again++) {
        S.nshown = 0;
        CHECK(!cz_v3d_chain_start(c), "%s: start", what);
        const u32 irqs = S.irqs;
        for (int s = 0; s < 12; s++) {
            cz_sleep_ms(1000);
            CHECK(!cz_v3d_chain_check(c), "%s: check", what);
        }
        CHECK(S.irqs == irqs, "%s: a loop needs no interrupt", what);
        CHECK(!cz_v3d_chain_stop(c), "%s: stop", what);
        cz_v3d_chain_info_t in;
        cz_v3d_chain_info(c, &in);
        CHECK(in.clean && !in.running && in.frames == S.nshown && S.nshown > 500, "%s: %u frames, %u shown", what, in.frames, S.nshown);
        /* frame 0 is drawn with what is in place, then row 0, 1, ... */
        u32 wrong = 0;
        for (u32 i = 1; i < S.nshown; i++) wrong += S.shown[i] != (i - 1) % rows;
        CHECK(!wrong, "%s: %u frames with the wrong row", what, wrong);
        CHECK(unif_is((S.nshown - 1) % rows, draws, lit), "%s: every draw's uniforms", what);
        if (verbose && !again) printf("  %s: %u blocks, %u branches, %u frames in 12 s\n", what, in.blocks + in.side_blocks, in.branches, in.frames);
    }
    cz_v3d_chain_close(c);
    closed(what, channels);
}

/* The CPU pushes every `gap` ms (0: as fast as the chain takes them). */
static void stream(u32 rows, u32 draws, u32 gap)
{
    char what[64];
    snprintf(what, sizeof(what), "stream of %u, %u draws, %u ms apart", rows, draws, gap);
    board(0x7FE0);
    cz_v3d_chain_t *c = NULL;
    const cz_v3d_chain_cfg_t cfg = { .draws = pose(0xFFF, draws, true), .num_draws = draws, .rows = rows, .stream = true };
    const int rc = cz_v3d_chain_open(&cfg, &c);
    CHECK(!rc, "%s: open %d", what, rc);
    if (rc) return;
    CHECK(cz_v3d_chain_set(c, 0, cfg.draws) == -CZ_EINVAL, "%s: set in a stream", what);
    CHECK(cz_v3d_chain_push(c, cfg.draws, 0) == -CZ_EINVAL, "%s: push before start", what);
    for (int again = 0; again < 2; again++) {
        CHECK(!cz_v3d_chain_start(c), "%s: start", what);
        S.nshown = 0;
        cz_sleep_ms(1000);
        CHECK(!S.nshown && !cz_v3d_chain_check(c), "%s: an empty table shows nothing", what);
        const u64 t0 = S.now;
        for (u32 i = 0; i < 700; i++) {
            const int p = cz_v3d_chain_push(c, pose(i, draws, true), 200);
            CHECK(!p, "%s: push %u: %d", what, i, p);
            if (p) break;
            CHECK(i + 1 - S.nshown <= rows + 1, "%s: %u frames ahead", what, i + 1 - S.nshown);
            if (gap) cz_sleep_ms(gap);
        }
        const double each = (double)(S.now - t0) / 700e3;
        CHECK(gap >= 25 ? each < gap + .1 : each < 25, "%s: %.1f ms a frame", what, each);
        cz_sleep_ms(200);
        CHECK(S.nshown == 700, "%s: %u of 700 frames", what, S.nshown);
        u32 wrong = 0;
        for (u32 i = 0; i < S.nshown; i++) wrong += S.shown[i] != i;
        CHECK(!wrong && unif_is(699, draws, true), "%s: %u wrong frames", what, wrong);
        /* full, then stop: the frame on its way ends, the queue is dropped */
        for (u32 i = 0; i < rows + 1; i++) cz_v3d_chain_push(c, pose(1000 + i, draws, true), 200);
        CHECK(!cz_v3d_chain_stop(c), "%s: stop", what);
        CHECK(S.nshown < 700 + rows + 1, "%s: the queue is dropped", what);
        cz_v3d_chain_info_t in;
        cz_v3d_chain_info(c, &in);
        CHECK(in.clean && in.frames == S.nshown, "%s: %u taken, %u shown", what, in.frames, S.nshown);
        if (verbose && !again) printf("  %s: %.2f ms a frame\n", what, each);
    }
    cz_v3d_chain_close(c);
    closed(what, 0x7FE0);
}

static void hangs(void)
{
    for (int mode = 0; mode < 2; mode++) {
        board(0x7FE0);
        cz_v3d_chain_t *c = NULL;
        const cz_v3d_chain_cfg_t cfg = { .draws = pose(1, 1, true), .num_draws = 1, .rows = 4, .stream = mode };
        CHECK(!cz_v3d_chain_open(&cfg, &c), "open");
            cz_v3d_chain_start(c);
        for (int i = 0; mode && i < 3; i++) cz_v3d_chain_push(c, cfg.draws, 200);
        cz_sleep_ms(1000);
        CHECK(!cz_v3d_chain_check(c), "it runs");
        S.hang = true;
        if (mode) {
            int rc = 0;
            for (int i = 0; i < 6 && !rc; i++) rc = cz_v3d_chain_push(c, cfg.draws, 200);
            CHECK(rc == -CZ_ETIMEDOUT, "push into a hanging chain: %d", rc);
        } else {
            cz_sleep_ms(1000);
            cz_v3d_chain_check(c);
            cz_sleep_ms(1000);
            CHECK(cz_v3d_chain_check(c) == -CZ_EIO, "a hanging loop");
        }
        int at;
        CHECK(!strcmp(v3d_chain_where(c, &at), "waiting for binning"), "it hangs in: %s", v3d_chain_where(c, &at));
        CHECK(cz_v3d_chain_stop(c) == -CZ_ETIMEDOUT && S.resets == 1, "cut off, V3D reset");
        S.nshown = 0;
        CHECK(!cz_v3d_chain_start(c), "and again");
        if (mode) cz_v3d_chain_push(c, cfg.draws, 200);
        cz_sleep_ms(1000);
        CHECK(S.nshown, "it draws after the reset");
        cz_v3d_chain_close(c);
        closed("hang", 0x7FE0);
    }
}

static void refusals(void)
{
    cz_v3d_chain_t *c;
    cz_v3d_chain_cfg_t cfg = { .draws = pose(0, 1, true), .num_draws = 1, .rows = 4, .stream = true };
    for (int i = 0; i < 12; i++) {                        /* each allocation in turn */
        board(0x7FE0);
        fail_dma = i;
        const int rc = cz_v3d_chain_open(&cfg, &c);
        CHECK(i < 9 ? rc == -CZ_ENOMEM && !c : !rc, "allocation %d: %d", i, rc);
        fail_dma = -1;
        if (!rc) cz_v3d_chain_close(c);
        closed("no memory", 0x7FE0);
    }
    const u32 few[] = { 0, 1, 0x4000, 0x4001, 3 };
    for (int i = 0; i < 5; i++) {
        board(few[i]);
        const int rc = cz_v3d_chain_open(&cfg, &c);
        CHECK(__builtin_popcount(few[i]) < 2 ? rc == -CZ_EBUSY : !rc, "channels %x: %d", few[i], rc);
        if (!rc) cz_v3d_chain_close(c);
        closed("few channels", few[i]);
    }
    for (int i = 0; i < 3; i++) {
        board(0x7FE0);
        S.raw_fails = i == 0; S.lease_fails = i == 1; S.submit_fails = i == 2;
        const int rc = cz_v3d_chain_open(&cfg, &c);
        CHECK(rc == (i ? -CZ_EBUSY : -CZ_EAGAIN) && !c, "refusal %d: %d", i, rc);
        closed("refused", 0x7FE0);
    }
    board(0x7FE0);
    CHECK(cz_v3d_chain_max_rows(0) == 0 && cz_v3d_chain_max_rows(1) == 256 && cz_v3d_chain_max_rows(2) == 128 &&
          cz_v3d_chain_max_rows(20) == 19 && cz_v3d_chain_max_rows(410) == 0, "max_rows");
    cfg.rows = 257; CHECK(cz_v3d_chain_open(&cfg, &c) == -CZ_EINVAL, "257 rows");
    cfg.rows = 1; CHECK(cz_v3d_chain_open(&cfg, &c) == -CZ_EINVAL, "a stream of one row");
    cz_v3d_chain_close(NULL);
}

/* The ring as (block, offset) instead of addresses. */
static u32 fnv(u32 h, const void *p, size_t n) { for (const u8 *b = p; n--; b++) h = (h ^ *b) * 16777619u; return h; }
static u32 place(u32 a)
{
    if (a >> 28 != 0xD) return a;                        /* 0xC0000000 | POOL  */
    const u32 off = (a & 0x3FFFFFFFu) - (u32)POOL;
    static const u32 sizes[] = { 108800, 65536, 8192, 768, 64, 256 };   /* the ring's own memory */
    for (u32 i = 0; i < nblocks; i++)
        if (off >= blocks[i].at && off < blocks[i].at + blocks[i].size) {
            u32 kind = 9, nth = 0;
            for (u32 k = 0; k < 6; k++) if (blocks[i].size == sizes[k]) kind = k;
            for (u32 j = 0; j < i; j++) nth += blocks[j].size == blocks[i].size && kind != 0;
            return 0xF0000000u | kind << 24 | nth << 20 | (off - blocks[i].at);
        }
    return 0xE0000000u;
}
static u32 ring_hash(bool dump)
{
    /* follow every address a block or the branch table can lead to */
    static u8 seen[256];
    memset(seen, 0, sizeof(seen));
    u32 cbs = 0, tab = 0, h = 2166136261u;
    for (u32 i = 0, big = 0; i < nblocks; i++) {
        if (blocks[i].size == 8192) cbs = (u32)POOL + blocks[i].at;
        if (blocks[i].size == 65536 && big++ == 1) tab = (u32)POOL + blocks[i].at;
    }
    const cz_dma_cb_t *cb = (const cz_dma_cb_t *)(uintptr_t)cbs;
    u32 stack[2048], n = 1;
    stack[0] = ((first_cb & 0x3FFFFFFFu) - cbs) / 32;
    while (n) {
        const u32 i = stack[--n];
        if (i >= 256 || seen[i]) continue;
        seen[i] = 1;
        if (cb[i].nextconbk && n < 2000) stack[n++] = ((cb[i].nextconbk & 0x3FFFFFFFu) - cbs) / 32;
        const u32 col = (cb[i].source_ad & 0x3FFFFFFFu) - tab;
        if (col < 65536 && cb[i].txfr_len == 4)
            for (u32 v = 0; v < 256; v++) {
                u32 t;
                memcpy(&t, (const u8 *)(uintptr_t)tab + v * 256 + (col & 255), 4);
                if (n < 2000 && (v < 3 || v == 255)) stack[n++] = ((t & 0x3FFFFFFFu) - cbs) / 32;
            }
    }
    for (u32 i = 0; i < 256; i++) {
        if (!seen[i]) continue;
        u32 w[7] = { i, cb[i].ti, place(cb[i].source_ad), place(cb[i].dest_ad), cb[i].txfr_len, cb[i].stride, place(cb[i].nextconbk) };
        u32 k = 0;                                       /* the constant it sends */
        const u8 *s = cb[i].source_ad >> 28 == 0xD ? ram(cb[i].source_ad, 4) : NULL;
        bool written = false;                            /* scratch: what a wait last saw */
        for (u32 j = 0; j < 256; j++) written |= seen[j] && cb[j].dest_ad == (cb[i].source_ad & ~3u);
        if (s && !written && w[2] >> 24 == 0xF3) memcpy(&k, s, 4);
        k = place(k);
        h = fnv(fnv(h, w, sizeof(w)), &k, 4);
        if (dump) printf("%3u ti %08x %08x -> %08x len %08x stride %x next %08x k %08x\n", w[0], w[1], w[2], w[3], w[4], w[5], w[6], k);
    }
    for (u32 v = 0; v < 256; v++)
        for (u32 c = 0; c < 64; c++) {
            u32 t;
            memcpy(&t, (const u8 *)(uintptr_t)tab + v * 256 + c * 4, 4);
            if (t == 0xA5A5A5A5u) t = 0;
            t = place(t);
            h = fnv(h, &t, 4);
        }
    return h;
}

/* `v3d dmaloop`, its options, and the ring as it was measured on the device:
 * the hashes come from the code whose picture was seen on the panel (run 59).  A deliberate change of
 * the ring changes them; `test_chain dump` prints the blocks. */
static void command(const char *name, const char *mode, u32 channels, bool dump, u32 want)
{
    const bool swap = !strcmp(mode, "swap") || !strcmp(mode, "one") || !strcmp(mode, "bars");
    board(channels);
    text[0] = 0;
    const int rc = cz_v3d_dma_loop(NULL, 0, mode);
    CHECK(!rc && !*S.err, "dmaloop %s: %d %s\n%s", name, rc, S.err, text);
    CHECK(strstr(text, "stop clean"), "dmaloop %s: %s", name, text);
    CHECK(S.nshown > 200 / (swap ? 2 : 1), "dmaloop %s: %u frames", name, S.nshown);
    if (swap) CHECK(strstr(text, "\n0 swapped"), "dmaloop %s: %s", name, text);
    closed(name, channels);
    const u32 h = ring_hash(dump);                       /* the memory is still there */
    CHECK(!want || h == want, "dmaloop %s: the ring changed: %08x, was %08x", name, h, want);
    if (verbose) printf("  dmaloop %-5s ring %08x, %u frames in 5 s\n", name, h, S.nshown);
}

/* The stage times the ring logs against the times the board really took. */
static void part(const char *mode, const char *name, u32 lo, u32 hi)
{
    char key[24];
    u32 a = 0, b = 0, c = 0;
    snprintf(key, sizeof(key), "\n  %-14s ", name);
    const char *p = strstr(text, key);
    CHECK(p && sscanf(p + strlen(key), "%u %u %u", &a, &b, &c) == 3, "%s: no %s:\n%s", mode, name, text);
    CHECK(a >= lo && c <= hi && a <= b && b <= c, "%s: %s took %u %u %u, not %u..%u", mode, name, a, b, c, lo, hi);
}
static void times(const char *mode, u32 channels)
{
    const bool overlap = !strcmp(mode, "overlap");
    board(channels);
    text[0] = 0;
    const int rc = cz_v3d_dma_loop(NULL, 6, mode);
    CHECK(!rc && strstr(text, "stop clean") && strstr(text, "over 256 frames"), "%s: %d %s\n%s", mode, rc, S.err, text);
    u32 counted = 0;
    const char *fr = strstr(text, "\nframes ");
    CHECK(fr && sscanf(fr, "\nframes %u", &counted) == 1 && counted <= S.nshown && counted + 1 >= S.nshown,
          "%s: %u frames counted, %u shown", mode, counted, S.nshown);
    part(mode, "bin", BIN_US, BIN_US + 60);
    part(mode, "render", RENDER_US, RENDER_US + 60);
    part(mode, "pixels", 108800 / 8, 108800 / 8 + 130);
    if (overlap) part(mode, "whole frame", 13600, 13900);
    else part(mode, "whole frame", 20500, 20900);
    if (verbose) puts(text);
    closed(mode, channels);
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    const bool dump = argc > 1 && !strcmp(argv[1], "dump");
    void *p = mmap((void *)POOL, POOL_SIZE + (1 << 17), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != (void *)POOL) { printf("chain: no memory at %lx, skipped\n", POOL); return 0; }
    command("", "", 0x7FE0, dump, 0x26a18d98);
    command("swap", "swap", 0x7F01, false, 0x46ed6164);
    command("two", "swap", 0x7F03, false, 0x3a642c8d);
    command("one", "one", 0x7F03, false, 0xe3dbd8bb);
    command("bars", "bars", 0x7F01, false, 0x46ed6164);
    if (dump) return 0;
    times("time", 0x7FE0);
    times("empty", 0x6000);
    times("overlap", 0x7F01);        /* the device: lite ones and a full one */
    times("overlap", 0x7000);
    times("overlap", 0x0007);
    board(0x6000);
    text[0] = 0;
    CHECK(cz_v3d_dma_loop(NULL, 1, "overlap") == 1 && strstr(text, "busy"), "overlap takes three channels: %s", text);
    closed("two channels", 0x6000);
    CHECK(cz_v3d_dma_loop(NULL, 1, "tmie") == 1, "a wrong mode");
    loop(256, 1, true, 0x7FE0);
    loop(256, 1, false, 0x6000);
    loop(100, 1, true, 0x7FE0);
    loop(128, 2, true, 0x0003);
    loop(19, 20, true, 0x7FE0);
    loop(1, 400, false, 0x7FE0);
    stream(2, 1, 0);
    stream(3, 20, 0);
    stream(4, 1, 33);
    stream(4, 3, 10);
    hangs();
    refusals();
    printf("chain: checks=%d failures=%d\n", checks, failures);
    return failures != 0;
}
