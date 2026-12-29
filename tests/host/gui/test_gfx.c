/* Host unit tests for gui/gfx: clipping, dirty rectangles, present/flush
 * merging, overlays, primitives, text measuring/wrapping. */
#include <cz/gfx.h>
#include "../../../gui/ui/wallpaper.h"
#include "../../../gui/ui/scaler.h"
#include <cz/kernel.h>
#include <cz/board.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- stubs for the kernel / HAL ------------------------------------------- */
static int flushes;
static cz_rect_t last_flush;
static const u16 *last_src;
static bool disp_on = true;
static u16 panel[CZ_LCD_WIDTH * CZ_LCD_HEIGHT];   /* what the "display" shows */

int cz_display_flush(const u16 *fb, const cz_rect_t *r)
{
    flushes++;
    last_flush = *r;
    last_src = fb;
    for (int y = r->y0; y < r->y1; y++)
        for (int x = r->x0; x < r->x1; x++)
            panel[y * CZ_LCD_WIDTH + x] = fb[y * CZ_LCD_WIDTH + x];
    return 0;
}
static int shows, show_rc;
static const u16 *last_show;
static void (*while_waiting)(void);
int cz_display_show(const u16 *p)
{
    if (show_rc) return show_rc;
    if (while_waiting) while_waiting();
    shows++;
    last_show = p;
    memcpy(panel, p, sizeof(panel));
    return 0;
}
bool cz_display_is_on(void) { return disp_on; }
void cz_display_wait_idle(void) {}
void cz_mutex_lock(cz_mutex_t *m) { (void)m; }
void cz_mutex_unlock(cz_mutex_t *m) { (void)m; }
/* one thread: its thread-local slots */
static void *tls[CZ_TLS_SLOTS];
void *cz_thread_local(int slot) { return tls[slot]; }
void cz_thread_set_local(cz_thread_t *t, int slot, void *v) { (void)t; tls[slot] = v; }
int cz_thread_local_replace(int slot, void *old, void *v)
{
    if (tls[slot] != old)
        return 0;
    tls[slot] = v;
    return 1;
}
cz_thread_t *cz_thread_self(void) { return NULL; }
void *cz_malloc(size_t n) { return malloc(n); }
void cz_free(void *p) { free(p); }

/* ---- scalable font mock: a face whose glyphs are solid boxes --------------- */
#include <cz/vfont.h>
static bool vfont_on;
static int vglyph_calls;
static u8 vbox[64 * 64];
cz_vfont_t *cz_vfont_get(int role) { return vfont_on && role == CZ_VFONT_MONO ? (cz_vfont_t *)vbox : NULL; }
void cz_vfont_metrics(cz_vfont_t *f, int px, int *a, int *d, int *lh)
{
    (void)f;
    *a = (px * 93 + 50) / 100;
    *d = (px * 24 + 50) / 100;
    *lh = *a + *d;
}
i32 cz_vfont_advance64(cz_vfont_t *f, u32 cp, int px) { (void)f; (void)cp; return px * 602 * 64 / 1000; }
bool cz_vfont_glyph(cz_vfont_t *f, u32 cp, int px, cz_vglyph_t *g)
{
    vglyph_calls++;
    memset(g, 0, sizeof(*g));
    g->adv64 = cz_vfont_advance64(f, cp, px);
    if (cp == ' ')
        return true;
    if (cp > 0x7F)
        return false;                    /* "missing": the bitmap is used */
    memset(vbox, 255, sizeof(vbox));
    g->alpha = vbox;
    g->w = (u16)(px / 2);
    g->h = (u16)(px * 7 / 10);
    g->left = 1;
    g->top = (i16)(px * 7 / 10);
    g->glyph_index = cp;
    return true;
}

/* ---- tiny test framework ---------------------------------------------------- */
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RECT_EQ(r, a, b, c, d) ((r).x0 == (a) && (r).y0 == (b) && (r).x1 == (c) && (r).y1 == (d))

static u16 px(int x, int y) { return cz_gfx()->fb[y * CZ_LCD_WIDTH + x]; }

static void reset(void)
{
    cz_gfx_set_target(NULL);
    cz_gfx_set_limit(NULL);
    cz_gfx_set_clip(NULL);
    cz_gfx_set_overlay(NULL, NULL);
    cz_gfx_clear(0);
    cz_gfx()->dirty = cz_rect_xywh(0, 0, 0, 0);
    flushes = 0;
    disp_on = true;
}

static int count_color(int x0, int y0, int x1, int y1, u16 c)
{
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            n += px(x, y) == c;
    return n;
}

/* ---- tests ---------------------------------------------------------------------- */
static void test_rect_helpers(void)
{
    cz_rect_t a = { 0, 0, 10, 10 }, b = { 5, 5, 20, 20 }, r;
    CHECK(cz_rect_intersect(&r, &a, &b) && RECT_EQ(r, 5, 5, 10, 10));
    cz_rect_t c = { 10, 0, 20, 10 };
    CHECK(!cz_rect_intersect(&r, &a, &c) && cz_rect_empty(&r));     /* touching edges: no overlap */
    cz_rect_t u = { 0, 0, 0, 0 };
    cz_rect_union(&u, &b);
    CHECK(RECT_EQ(u, 5, 5, 20, 20));
    cz_rect_union(&u, &a);
    CHECK(RECT_EQ(u, 0, 0, 20, 20));
    cz_rect_t e = { 3, 3, 3, 9 };
    cz_rect_union(&u, &e);                                             /* empty: identity */
    CHECK(RECT_EQ(u, 0, 0, 20, 20));
    CHECK(cz_rect_area(&u) == 400);
}

static void test_fill_clipping(void)
{
    reset();
    cz_gfx_fill_rect(-10, -10, 20, 20, 0xFFFF);
    CHECK(count_color(0, 0, 320, 170, 0xFFFF) == 100);
    CHECK(RECT_EQ(cz_gfx()->dirty, 0, 0, 10, 10));
    cz_gfx_fill_rect(315, 165, 50, 50, 0x1234);
    CHECK(count_color(0, 0, 320, 170, 0x1234) == 25);
    CHECK(RECT_EQ(cz_gfx()->dirty, 0, 0, 320, 170));
    /* fully outside / degenerate: no pixels, no damage */
    reset();
    cz_gfx_fill_rect(400, 10, 10, 10, 0xFFFF);
    cz_gfx_fill_rect(10, 10, 0, 10, 0xFFFF);
    cz_gfx_fill_rect(10, 10, 10, -3, 0xFFFF);
    cz_gfx_pixel(-1, 5, 0xFFFF);
    cz_gfx_pixel(320, 5, 0xFFFF);
    CHECK(count_color(0, 0, 320, 170, 0xFFFF) == 0);
    CHECK(cz_rect_empty(&cz_gfx()->dirty));
}

static void test_clip_rect(void)
{
    reset();
    cz_rect_t c = { 50, 50, 60, 60 };
    cz_gfx_set_clip(&c);
    cz_gfx_clear(0xAAAA);
    cz_gfx_line(0, 55, 319, 55, 0xBBBB);
    cz_gfx_circle(55, 55, 30, 0xCCCC, true);
    CHECK(count_color(0, 0, 320, 170, 0xAAAA) + count_color(0, 0, 320, 170, 0xBBBB) +
          count_color(0, 0, 320, 170, 0xCCCC) == 100);
    CHECK(count_color(0, 0, 50, 170, 0xCCCC) == 0);
    CHECK(RECT_EQ(cz_gfx()->dirty, 50, 50, 60, 60));
    cz_rect_t got;
    cz_gfx_get_clip(&got);
    CHECK(RECT_EQ(got, 50, 50, 60, 60));
    /* clip is intersected with the screen */
    cz_rect_t big = { -100, -100, 1000, 1000 };
    cz_gfx_set_clip(&big);
    cz_gfx_get_clip(&got);
    CHECK(RECT_EQ(got, 0, 0, 320, 170));
}

static void test_limit(void)
{
    reset();
    cz_rect_t app = { 0, 12, 320, 170 };
    cz_gfx_set_limit(&app);
    cz_gfx_set_clip(NULL);                      /* "whole screen" = limit */
    cz_gfx_clear(0x5555);
    CHECK(count_color(0, 0, 320, 12, 0x5555) == 0);
    CHECK(count_color(0, 12, 320, 170, 0x5555) == 320 * 158);
    cz_rect_t bar = { 0, 0, 320, 12 };
    cz_gfx_set_clip(&bar);                      /* cannot escape the limit */
    cz_gfx_fill_rect(0, 0, 320, 20, 0x7777);
    CHECK(count_color(0, 0, 320, 12, 0x7777) == 0);
    /* save/restore lifts the limit temporarily (status bar drawing) */
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_limit(NULL);
    cz_gfx_set_clip(&bar);
    cz_gfx_fill_rect(0, 0, 320, 20, 0x7777);
    cz_gfx_restore(&st);
    CHECK(count_color(0, 0, 320, 12, 0x7777) == 320 * 12);
    cz_rect_t lim;
    cz_gfx_get_limit(&lim);
    CHECK(RECT_EQ(lim, 0, 12, 320, 170));
    cz_gfx_set_limit(NULL);
}

static void test_present(void)
{
    reset();
    cz_gfx_present();
    CHECK(flushes == 0);                        /* nothing dirty: no flush */
    cz_gfx_fill_rect(10, 20, 5, 5, 0xFFFF);
    cz_gfx_fill_rect(100, 120, 10, 2, 0xFFFF);
    cz_gfx_present();
    CHECK(flushes == 1);                        /* one flush per present */
    CHECK(RECT_EQ(last_flush, 10, 20, 110, 122));
    CHECK(cz_rect_empty(&cz_gfx()->dirty));
    CHECK(panel[20 * 320 + 10] == 0xFFFF && panel[121 * 320 + 109] == 0xFFFF);
    cz_gfx_present();
    CHECK(flushes == 1);
    u32 n0 = cz_gfx_flush_count();
    /* display off: keep the damage, flush on wake */
    disp_on = false;
    cz_gfx_pixel(5, 5, 0x1111);
    cz_gfx_present();
    CHECK(flushes == 1 && cz_gfx_pending());
    disp_on = true;
    cz_gfx_present();
    CHECK(flushes == 2 && RECT_EQ(last_flush, 5, 5, 6, 6));
    CHECK(cz_gfx_flush_count() == n0 + 1);
    /* invalidate */
    cz_gfx_invalidate(NULL);
    cz_gfx_present();
    CHECK(RECT_EQ(last_flush, 0, 0, 320, 170));
    cz_rect_t part = { 300, 160, 400, 400 };
    cz_gfx_invalidate(&part);
    CHECK(RECT_EQ(cz_gfx()->dirty, 300, 160, 320, 170));
}

static int overlay_calls;
static void ov_draw(const cz_rect_t *region)
{
    overlay_calls++;
    cz_gfx_fill_rect(100, 100, 20, 20, 0xF800);   /* clipped to region by gfx */
}

static void test_overlay(void)
{
    reset();
    cz_gfx_fill_rect(0, 0, 320, 170, 0x0010);
    cz_gfx_present();
    cz_rect_t b = { 100, 100, 120, 120 };
    overlay_calls = 0;
    cz_gfx_set_overlay(ov_draw, &b);
    CHECK(RECT_EQ(cz_gfx()->dirty, 100, 100, 120, 120));
    cz_gfx_present();
    CHECK(overlay_calls == 1);
    CHECK(panel[110 * 320 + 110] == 0xF800);      /* composited on the panel */
    CHECK(px(110, 110) == 0x0010);                /* app frame buffer untouched */
    CHECK(last_src != cz_gfx()->fb);
    /* app draws elsewhere: direct flush, no compositing */
    cz_gfx_pixel(5, 5, 0x1111);
    cz_gfx_present();
    CHECK(overlay_calls == 1 && last_src == cz_gfx()->fb);
    /* app draws under the overlay: overlay stays on top */
    cz_gfx_fill_rect(90, 90, 40, 40, 0x07E0);
    cz_gfx_present();
    CHECK(overlay_calls == 2);
    CHECK(panel[110 * 320 + 110] == 0xF800 && panel[95 * 320 + 95] == 0x07E0);
    /* removing it repaints the app pixels */
    cz_gfx_set_overlay(NULL, NULL);
    cz_gfx_present();
    CHECK(panel[110 * 320 + 110] == 0x07E0);
    CHECK(overlay_calls == 2);
}

static void test_lines(void)
{
    reset();
    cz_gfx_line(10, 10, 20, 10, 0xFFFF);          /* inclusive endpoints */
    CHECK(count_color(0, 0, 320, 170, 0xFFFF) == 11);
    reset();
    cz_gfx_line(0, 0, 9, 9, 0xFFFF);
    CHECK(count_color(0, 0, 320, 170, 0xFFFF) == 10 && px(9, 9) == 0xFFFF);
    CHECK(RECT_EQ(cz_gfx()->dirty, 0, 0, 10, 10));
    reset();
    cz_gfx_line(-50, -50, 50, 50, 0xFFFF);        /* partially clipped */
    CHECK(px(0, 0) == 0xFFFF && px(50, 50) == 0xFFFF && count_color(0, 0, 320, 170, 0xFFFF) == 51);
    reset();
    cz_gfx_line(-50, -10, -5, -100, 0xFFFF);      /* fully outside */
    CHECK(count_color(0, 0, 320, 170, 0xFFFF) == 0 && cz_rect_empty(&cz_gfx()->dirty));
    reset();
    cz_gfx_rect(10, 10, 5, 4, 0xFFFF);
    CHECK(count_color(0, 0, 320, 170, 0xFFFF) == 14);
}

static void test_shapes(void)
{
    reset();
    cz_gfx_circle(50, 50, 10, 0xFFFF, true);
    CHECK(RECT_EQ(cz_gfx()->dirty, 40, 40, 61, 61));
    CHECK(count_color(0, 0, 40, 170, 0xFFFF) == 0 && count_color(61, 0, 320, 170, 0xFFFF) == 0);
    CHECK(px(50, 40) == 0xFFFF && px(40, 50) == 0xFFFF && px(60, 50) == 0xFFFF && px(50, 60) == 0xFFFF);
    CHECK(px(41, 41) == 0);                       /* corner outside the disc */
    int disc = count_color(0, 0, 320, 170, 0xFFFF);
    if (!(disc > 300 && disc < 350)) printf("disc=%d\n", disc);
    CHECK(disc > 300 && disc < 350);              /* pi*10^2 .. pi*10.5^2 */
    reset();
    cz_gfx_round_rect(10, 10, 40, 20, 6, 0xFFFF, true);
    CHECK(px(10, 10) == 0 && px(49, 29) == 0);    /* rounded corners */
    CHECK(px(30, 10) == 0xFFFF && px(10, 20) == 0xFFFF && px(49, 20) == 0xFFFF && px(30, 29) == 0xFFFF);
    CHECK(count_color(0, 0, 10, 170, 0xFFFF) == 0 && count_color(50, 0, 320, 170, 0xFFFF) == 0);
    CHECK(count_color(0, 30, 320, 170, 0xFFFF) == 0);
    reset();
    cz_gfx_round_rect(10, 10, 40, 20, 6, 0xFFFF, false);
    CHECK(px(30, 20) == 0 && px(30, 10) == 0xFFFF && px(10, 20) == 0xFFFF);
}

/* grey level (0..31 in the red channel) of a white-on-black pixel */
static int grey(int x, int y) { return px(x, y) >> 11; }

static void test_antialias(void)
{
    /* filled corner: edge pixels are blends between the colour and the
     * background, the ramp is symmetric (corner of a 40x20 box, r = 6) */
    reset();
    cz_gfx_round_rect(10, 10, 40, 20, 6, 0xFFFF, true);
    int partial = 0;
    for (int y = 10; y < 16; y++)
        for (int x = 10; x < 16; x++)
            partial += px(x, y) != 0 && px(x, y) != 0xFFFF;
    CHECK(partial >= 4 && partial <= 12);
    CHECK(grey(11, 12) == grey(12, 11));                 /* mirror symmetric along the diagonal */
    CHECK(px(11, 12) == px(48, 12) && px(11, 12) == px(11, 27) && px(11, 12) == px(48, 27));
    CHECK(grey(10, 13) > 0 && grey(10, 13) < 31);        /* where the arc meets the straight edge */
    CHECK(px(10, 16) == 0xFFFF && px(16, 10) == 0xFFFF); /* straight edges stay solid */
    /* blending uses what is underneath: same shape over a grey background */
    reset();
    cz_gfx_fill_rect(0, 0, 60, 40, CZ_RGB(128, 128, 128));
    cz_gfx_round_rect(10, 10, 40, 20, 6, 0xFFFF, true);
    CHECK(px(10, 10) == CZ_RGB(128, 128, 128));
    CHECK(grey(11, 12) >= 16 && grey(11, 12) <= 31);
    /* outline: 1 px ring, partial coverage at the corners, empty inside */
    reset();
    cz_gfx_round_rect(10, 10, 40, 20, 6, 0xFFFF, false);
    CHECK(px(30, 11) == 0 && px(11, 20) == 0 && px(15, 15) == 0);
    CHECK(px(49, 20) == 0xFFFF && px(30, 29) == 0xFFFF);
    CHECK(grey(11, 12) > 0 && grey(11, 12) < 31);
    /* circle: same bounding box and centre as before, symmetric, soft edge */
    reset();
    cz_gfx_circle(100, 50, 8, 0xFFFF, true);
    CHECK(px(100, 42) == 0xFFFF && px(92, 50) == 0xFFFF && px(108, 50) == 0xFFFF && px(100, 58) == 0xFFFF);
    CHECK(px(91, 50) == 0 && px(100, 41) == 0 && px(109, 50) == 0 && px(100, 59) == 0);
    CHECK(px(94, 44) == px(106, 56) && px(94, 56) == px(106, 44) && px(94, 44) == px(94, 56));
    CHECK(grey(94, 44) > 0 && grey(94, 44) < 31);
    CHECK(RECT_EQ(cz_gfx()->dirty, 92, 42, 109, 59));
    /* clipped drawing never writes outside the clip */
    reset();
    cz_rect_t c = cz_rect_xywh(20, 20, 5, 5);
    cz_gfx_set_clip(&c);
    cz_gfx_circle(20, 20, 6, 0xFFFF, true);
    cz_gfx_round_rect(18, 18, 12, 12, 6, 0xFFFF, false);
    cz_gfx_set_clip(NULL);
    CHECK(count_color(0, 0, 320, 20, 0) == 320 * 20 && count_color(0, 25, 320, 170, 0) == 320 * 145);
    CHECK(count_color(0, 20, 20, 25, 0) == 100 && count_color(25, 20, 320, 25, 0) == 295 * 5);
    /* tiny and degenerate sizes */
    reset();
    cz_gfx_circle(5, 5, 0, 0xFFFF, true);
    CHECK(px(5, 5) == 0xFFFF && count_color(0, 0, 20, 20, 0xFFFF) == 1);
    cz_gfx_round_rect(30, 30, 3, 2, 1, 0xFFFF, true);
    cz_gfx_round_rect(40, 30, 1, 1, 5, 0xFFFF, false);
    CHECK(px(40, 30) == 0xFFFF);
}

static void test_blits(void)
{
    reset();
    u16 img[4 * 3];
    for (int i = 0; i < 12; i++)
        img[i] = (u16)(i + 1);
    cz_gfx_blit(-1, -1, 4, 3, img);               /* top-left clipped */
    CHECK(px(0, 0) == 6 && px(2, 0) == 8 && px(0, 1) == 10 && px(2, 1) == 12);
    CHECK(RECT_EQ(cz_gfx()->dirty, 0, 0, 3, 2));
    reset();
    img[5] = 0xF81F;
    cz_gfx_fill_rect(0, 0, 10, 10, 0x0101);
    cz_gfx_blit_key(0, 0, 4, 3, img, 0xF81F);
    CHECK(px(1, 1) == 0x0101 && px(2, 1) == 7);
    reset();
    u16 wide[2 * 71];
    for (int i = 0; i < 142; ++i) wide[i] = i % 3 ? i+1 : 0xf81f;
    cz_gfx_blit_key(-2, 1, 71, 2, wide, 0xf81f);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 69; ++x) {
            int i = 71*y + x + 2;
            CHECK(px(x, y+1) == (i % 3 ? i+1 : 0));
        }
    CHECK(px(69, 1) == 0);
    /* Successive 32-pixel transparent, opaque and mixed blocks with
     * unaligned edges. Exercise both halves of the 64-pixel loop. */
    u16 spans[163];
    for (int pass = 0; pass < 2; ++pass) {
        u16 key = pass ? 0xf81f : 0;
        reset();
        cz_gfx_fill_rect(0, 0, 165, 1, 0xaaaa);
        for (int i = 0; i < 163; ++i) {
            int type = (i / 32 + pass) % 3;
            spans[i] = type == 0 || (type == 2 && i % 7) ? key : i + 1;
        }
        cz_gfx_blit_key(1, 0, 163, 1, spans, key);
        for (int i = 0; i < 163; ++i)
            CHECK(px(i+1, 0) == (spans[i] == key ? 0xaaaa : spans[i]));
        CHECK(px(0, 0) == 0xaaaa && px(164, 0) == 0xaaaa);
    }
    /* Forward aliasing propagates each write into the next source. */
    reset();
    cz_gfx_pixel(0, 0, 7);
    cz_gfx_blit_key(1, 0, 129, 1, cz_gfx()->fb, 0);
    for (int i = 1; i <= 129; ++i)
        CHECK(px(i, 0) == 7);
    reset();
    static const u8 bits[] = { 0x81, 0x80, 0x40, 0x00 };  /* 9 wide: row0 X......XX, row1 .X....... */
    cz_gfx_bitmap1(0, 0, 9, 2, bits, 0xFFFF, 0x1111, false);
    CHECK(px(0, 0) == 0xFFFF && px(1, 0) == 0x1111 && px(7, 0) == 0xFFFF && px(8, 0) == 0xFFFF);
    CHECK(px(1, 1) == 0xFFFF && px(0, 1) == 0x1111);
    reset();
    cz_gfx_bitmap1(0, 0, 9, 2, bits, 0xFFFF, 0x1111, true);
    CHECK(px(1, 0) == 0);
    /* read back */
    u16 out[4] = { 9, 9, 9, 9 };
    cz_gfx_read(-1, 0, 2, 2, out);
    CHECK(out[0] == 9 && out[1] == 0xFFFF && out[2] == 9 && out[3] == 0);
}

static void test_scroll(void)
{
    reset();
    for (int y = 0; y < 10; y++)
        cz_gfx_hline(0, y, 10, (u16)(y + 1));
    cz_gfx_scroll(0, 0, 10, 10, -3, 0xEEEE);     /* up by 3 */
    CHECK(px(0, 0) == 4 && px(9, 6) == 10 && px(0, 7) == 0xEEEE && px(0, 9) == 0xEEEE);
    cz_gfx_scroll(0, 0, 10, 10, 2, 0xDDDD);      /* down by 2 */
    CHECK(px(0, 0) == 0xDDDD && px(0, 2) == 4 && px(0, 9) == 0xEEEE);
    CHECK(px(10, 0) == 0);                        /* outside the rect untouched */
}

static void test_targets(void)
{
    reset();
    u16 buf[16 * 8];
    cz_gfx_t s;
    cz_gfx_surface_init(&s, buf, 16, 8);
    cz_gfx_t *prev = cz_gfx_set_target(&s);
    CHECK(prev == cz_gfx());
    cz_gfx_clear(0x4242);
    cz_gfx_fill_rect(10, 4, 20, 20, 0x1111);
    cz_gfx_set_target(NULL);
    CHECK(buf[0] == 0x4242 && buf[7 * 16 + 15] == 0x1111 && buf[3 * 16 + 15] == 0x4242);
    CHECK(RECT_EQ(s.dirty, 0, 0, 16, 8));
    CHECK(cz_rect_empty(&cz_gfx()->dirty));       /* screen untouched */
    cz_gfx_blit(0, 0, 16, 8, buf);
    CHECK(px(15, 7) == 0x1111);
}

static void test_text(void)
{
    /* the UI font is monospaced: ProggyClean, W = 7 (the name says 8x16) */
    const int W = cz_font_8x16.width;
    reset();
    CHECK(W == 7 && cz_font_8x16.height == 16);
    CHECK(cz_gfx_text_width("abc", &cz_font_8x16) == 3 * W);
    CHECK(cz_gfx_text_width("abc", &cz_font_6x8) == 18);
    CHECK(cz_gfx_text_width("abc", &cz_font_5x7) == 15);
    CHECK(cz_gfx_text_width("", &cz_font_8x16) == 0);
    CHECK(cz_gfx_text_width("a\xCC\x81", &cz_font_8x16) == W);            /* NFD a + acute */
    CHECK(cz_gfx_text_width("\xE3\x81\xAF\xE3\x82\x9A", &cz_font_8x16) == 12);   /* ha + handakuten -> pa */
    CHECK(cz_font_has(&cz_font_8x16, 0x3071));
    CHECK(cz_font_has(&cz_font_8x16, 0x6F22));        /* kanji via fallback */
    CHECK(cz_font_has(&cz_font_6x8, 0x6F22));         /* kanji via Misaki 8x8 */
    {
        cz_glyph_t k;
        CHECK(cz_font_lookup(&cz_font_6x8, 0x6F22, &k) && k.adv == 8 && k.h == 8 && k.dy == 0);
        CHECK(cz_font_lookup(&cz_font_6x8, 0xFF71, &k) && k.adv == 6);       /* half-width katakana */
        CHECK(cz_gfx_text_width("\xE6\xBC\xA2" "a", &cz_font_6x8) == 14);
    }
    CHECK(cz_font_has(&cz_font_6x8, 0x2554) && cz_font_has(&cz_font_6x8, 0x2592) && cz_font_has(&cz_font_6x8, 0x28FF));
    CHECK(cz_font_has(&cz_font_6x8, 0x23BA) && cz_font_has(&cz_font_6x8, 0x25C6) && cz_font_has(&cz_font_6x8, 0x2264));
    CHECK(cz_font_advance(&cz_font_8x16, 0x200B) == 0);  /* zero width space */
    CHECK(cz_font_advance(&cz_font_6x8, 0x0E01) == 6);   /* missing: box, one cell */
    cz_glyph_t g;
    CHECK(!cz_font_lookup(&cz_font_8x16, 0x0E01, &g) && g.adv == W && g.bits == NULL);
    /* kanji: two fallbacks down (Spleen, then ja12), on the same baseline */
    CHECK(cz_font_lookup(&cz_font_8x16, 0x65E5, &g) && g.adv == 12 && g.h == 13 &&
          g.dy == cz_font_8x16.baseline - cz_font_ja12.baseline);
    /* beyond Latin-1: cp1252 punctuation in ProggyClean, the rest from Spleen (8 wide) */
    CHECK(cz_font_lookup(&cz_font_8x16, 0x2026, &g) && g.adv == W && g.dy == 0);
    CHECK(cz_font_lookup(&cz_font_8x16, 0x014D, &g) && g.adv == W && g.dy == 0);   /* o macron */
    CHECK(cz_font_lookup(&cz_font_8x16, 0x2192, &g) && g.adv == 8 && g.h == 16);
    /* rendering returns the end x and damages exactly the text cells */
    int x = cz_gfx_text(10, 20, "Hi!", &cz_font_8x16, 0xFFFF, 0x0001);
    CHECK(x == 10 + 3 * W);
    CHECK(RECT_EQ(cz_gfx()->dirty, 10, 20, 10 + 3 * W, 36));
    CHECK(count_color(10, 20, 10 + 3 * W, 36, 0xFFFF) > 20);
    CHECK(count_color(10, 20, 10 + 3 * W, 36, 0xFFFF) + count_color(10, 20, 10 + 3 * W, 36, 0x0001) ==
          3 * W * 16);
    /* transparent background */
    reset();
    cz_gfx_text(0, 0, "Hi", &cz_font_6x8, 0xFFFF, 0xFFFF);
    CHECK(count_color(0, 0, 12, 8, 0) > 20);
    /* missing glyph draws a box */
    reset();
    cz_gfx_text(0, 0, "\xE0\xB8\x81", &cz_font_8x16, 0xFFFF, 0xFFFF);
    CHECK(count_color(0, 0, 8, 16, 0xFFFF) > 20);
    /* right aligned / centred within the clip */
    reset();
    CHECK(cz_gfx_text_right(100, 0, "abcd", &cz_font_8x16, 0xFFFF, 0xFFFF) == 100 - 4 * W);
    cz_rect_t c = { 100, 0, 200, 20 };
    cz_gfx_set_clip(&c);
    cz_gfx()->dirty = cz_rect_xywh(0, 0, 0, 0);
    cz_gfx_text_center(0, "ab", &cz_font_8x16, 0xFFFF, 0x0002);
    CHECK(RECT_EQ(cz_gfx()->dirty, 150 - W, 0, 150 + W, 16));
}

static void test_fit_wrap(void)
{
    const int W = cz_font_8x16.width;
    reset();
    const char *s = "Hello wonderful world";
    CHECK(cz_gfx_text_fit_len(s, 40, &cz_font_8x16) == 5);
    CHECK(cz_gfx_text_fit_len(s, 1000, &cz_font_8x16) == strlen(s));
    CHECK(cz_gfx_text_fit_len("\xE6\x97\xA5\xE6\x9C\xAC", 13, &cz_font_8x16) == 3);  /* never splits a code point */
    int end = cz_gfx_text_fit(0, 0, s, 64, &cz_font_8x16, 0xFFFF, 0xFFFF);
    CHECK(end <= 64 && end >= 56);                   /* "Hello" + ellipsis */
    CHECK(cz_gfx_text_fit(0, 0, "short", 64, &cz_font_8x16, 0xFFFF, 0xFFFF) == 5 * W);
    CHECK(cz_gfx_text_width_n("abcdef", 3, &cz_font_8x16) == 3 * W);
    cz_rect_t box = { 0, 0, 80, 100 };              /* 11 chars per line */
    CHECK(cz_gfx_text_box(&box, "Hello wonderful world", &cz_font_8x16, 1, 1, 0, 0, false) == 3);
    CHECK(cz_gfx_text_box(&box, "one\ntwo\n\nfour", &cz_font_8x16, 1, 1, 0, 0, false) == 4);
    CHECK(cz_gfx_text_box(&box, "abcdefghijklmnopqrstuvwxy", &cz_font_8x16, 1, 1, 0, 0, false) == 3);  /* hard break */
    CHECK(cz_gfx_text_box(&box, "", &cz_font_8x16, 1, 1, 0, 0, false) == 0);
    /* CJK breaks between characters: 7 kanji x 12 px in 80 px -> 6 + 1 */
    CHECK(cz_gfx_text_box(&box, "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE6\x97\xA5",
                          &cz_font_8x16, 1, 1, 0, 0, false) == 2);
    /* drawing stays inside the box (clipped by lines) */
    reset();
    cz_rect_t small = { 10, 10, 90, 26 };            /* one line only */
    cz_gfx_text_box(&small, "Hello wonderful world", &cz_font_8x16, 0xFFFF, 0xFFFF, CZ_ALIGN_CENTER, 0, true);
    CHECK(count_color(0, 26, 320, 170, 0xFFFF) == 0);
    CHECK(count_color(10, 10, 90, 26, 0xFFFF) > 0);
}

static void test_blend(void)
{
    CHECK(cz_color_blend(0xFFFF, 0x0000, 255) == 0xFFFF);
    CHECK(cz_color_blend(0xFFFF, 0x0000, 0) == 0x0000);
    cz_color_t m = cz_color_blend(CZ_WHITE, CZ_BLACK, 128);
    CHECK(((m >> 11) & 31) >= 15 && ((m >> 11) & 31) <= 16);
    reset();
    cz_gfx_fill_rect(0, 0, 4, 4, CZ_WHITE);
    cz_gfx_fill_rect_alpha(0, 0, 2, 2, CZ_BLACK, 255);
    CHECK(px(0, 0) == CZ_BLACK && px(3, 3) == CZ_WHITE);
    static const u8 a[4] = { 0, 255, 128, 0 };
    cz_gfx_alpha_mask(2, 2, 2, 2, a, CZ_BLACK);
    CHECK(px(2, 2) == CZ_WHITE && px(3, 2) == CZ_BLACK && px(2, 3) != CZ_WHITE && px(2, 3) != CZ_BLACK);
}

static void ov_blue(const cz_rect_t *r) { cz_gfx_fill_rect(10, 10, 20, 20, 0x001F); }
static const cz_rect_t ov_at = { 10, 10, 30, 30 };
static void ov_up(void) { cz_gfx_set_overlay(ov_blue, &ov_at); }

static void test_direct(void)
{
    static u16 a[CZ_LCD_WIDTH * CZ_LCD_HEIGHT], b[CZ_LCD_WIDTH * CZ_LCD_HEIGHT];
    for (int i = 0; i < CZ_LCD_WIDTH * CZ_LCD_HEIGHT; i++) { a[i] = (u16)(i * 7); b[i] = (u16)(i * 13); }
    reset();
    cz_gfx_fill_rect(0, 0, 5, 5, 0xF800);
    CHECK(!cz_gfx_direct(a) && last_show == a && cz_gfx_direct_active() && !cz_gfx_pending() && !flushes);
    CHECK(!cz_gfx_direct(b) && last_show == b);
    /* an overlay comes up: over the picture, which is refused until it goes */
    ov_up();
    cz_gfx_present();
    CHECK(flushes == 1 && RECT_EQ(last_flush, 0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT) && !cz_gfx_direct_active());
    CHECK(panel[15 * CZ_LCD_WIDTH + 15] == 0x001F && panel[50 * CZ_LCD_WIDTH + 50] == b[50 * CZ_LCD_WIDTH + 50]);
    CHECK(cz_gfx_direct(a) < 0 && shows == 2);
    cz_gfx_set_overlay(NULL, NULL);
    cz_gfx_present();
    CHECK(!memcmp(panel, b, sizeof(b)));
    CHECK(!cz_gfx_direct(a) && shows == 3);
    /* drawing over it */
    cz_gfx_direct_end();
    cz_gfx_fill_rect(0, 0, 5, 5, 0x07E0);
    cz_gfx_present();
    CHECK(panel[0] == 0x07E0 && panel[5] == a[5] && panel[CZ_LCD_WIDTH * CZ_LCD_HEIGHT - 1] == a[CZ_LCD_WIDTH * CZ_LCD_HEIGHT - 1]);
    cz_gfx_direct_end();                /* nothing to do */
    CHECK(!cz_gfx_pending());
    /* an overlay that comes up while the last transfer is waited for */
    while_waiting = ov_up;
    CHECK(!cz_gfx_direct(b) && cz_gfx_pending());
    while_waiting = NULL;
    cz_gfx_present();
    CHECK(panel[15 * CZ_LCD_WIDTH + 15] == 0x001F && panel[0] == b[0] && !cz_gfx_direct_active());
    cz_gfx_set_overlay(NULL, NULL);
    cz_gfx_present();
    /* refusals leave everything as it was */
    show_rc = -CZ_ENOSYS;
    CHECK(cz_gfx_direct(a) == -CZ_ENOSYS && !cz_gfx_direct_active());
    show_rc = 0;
    disp_on = false;
    CHECK(cz_gfx_direct(a) < 0 && cz_gfx_direct(NULL) < 0 && !cz_gfx_direct_active());
    disp_on = true;
}

/* ---- 2x surfaces, contexts ------------------------------------------------ */
static int presents;
static cz_rect_t present_rect;
static void hook(cz_gfx_ctx_t *c, const cz_rect_t *r) { (void)c; presents++; present_rect = *r; }

static void test_scaled(void)
{
    enum { LW = 40, LH = 30, S = 2 };
    static u16 pix[LW * S * LH * S];
    static cz_gfx_ctx_t ctx;
    memset(pix, 0, sizeof(pix));
    cz_gfx_ctx_init(&ctx, pix, LW, LH, S, hook, NULL);
    CHECK(cz_gfx_ctx_bind(NULL, &ctx) == cz_gfx_ctx_default());
    CHECK(cz_gfx_ctx_current() == &ctx && cz_gfx() == &ctx.screen);
    CHECK(cz_gfx()->width == LW && cz_gfx_scale_of(cz_gfx()) == S && cz_gfx_stride_of(cz_gfx()) == LW * S);
#define SPX(x, y) pix[(y) * LW * S + (x)]
    cz_gfx_fill_rect(1, 2, 3, 4, 0x1234);
    CHECK(SPX(2, 4) == 0x1234 && SPX(7, 11) == 0x1234 && SPX(1, 4) == 0 && SPX(8, 4) == 0 && SPX(2, 12) == 0);
    CHECK(RECT_EQ(cz_gfx()->dirty, 1, 2, 4, 6));
    cz_gfx_present();
    CHECK(presents == 1 && RECT_EQ(present_rect, 1, 2, 4, 6) && cz_rect_empty(&cz_gfx()->dirty));
    cz_gfx_present();                                  /* nothing new: no call */
    CHECK(presents == 1);
    /* clipping is logical */
    cz_rect_t c = { 10, 10, 12, 12 };
    cz_gfx_set_clip(&c);
    cz_gfx_fill_rect(0, 0, 40, 30, 0xFFFF);
    CHECK(SPX(20, 20) == 0xFFFF && SPX(23, 23) == 0xFFFF && SPX(24, 20) == 0 && SPX(19, 20) == 0);
    cz_gfx_set_clip(NULL);
    /* a pixel is an s x s block; a 1 px outline is s physical pixels wide */
    cz_gfx_clear(0);
    cz_gfx_pixel(5, 5, 0xF800);
    CHECK(SPX(10, 10) == 0xF800 && SPX(11, 11) == 0xF800 && SPX(12, 10) == 0);
    cz_gfx_clear(0);
    cz_gfx_round_rect(2, 2, 20, 16, 4, 0xFFFF, false);
    CHECK(SPX(20, 4) == 0xFFFF && SPX(20, 5) == 0xFFFF && SPX(20, 6) == 0);   /* top edge: 2 px */
    /* images scale up (nearest) */
    static const u16 img[4] = { 1, 2, 3, 4 };
    cz_gfx_clear(0);
    cz_gfx_blit(0, 0, 2, 2, img);
    CHECK(SPX(0, 0) == 1 && SPX(1, 1) == 1 && SPX(2, 0) == 2 && SPX(3, 1) == 2 && SPX(0, 2) == 3 && SPX(3, 3) == 4);
    u16 back[4];
    cz_gfx_read(0, 0, 2, 2, back);
    CHECK(back[0] == 1 && back[1] == 2 && back[2] == 3 && back[3] == 4);
    /* full-resolution save / restore */
    cz_rect_t sr = { 0, 0, 2, 2 };
    cz_gfx_pixels_t *sv = cz_gfx_pixels_save(&sr);
    CHECK(sv != NULL);
    cz_gfx_fill_rect(0, 0, 2, 2, 0x7777);
    CHECK(cz_gfx_pixels_restore(sv) && SPX(1, 1) == 1 && SPX(3, 3) == 4);
    cz_gfx_pixels_free(sv);
    /* scroll by logical rows */
    cz_gfx_clear(0);
    cz_gfx_fill_rect(0, 0, 4, 1, 0x00FF);
    cz_gfx_scroll(0, 0, 4, 4, 2, 0);
    CHECK(SPX(0, 4) == 0x00FF && SPX(0, 5) == 0x00FF && SPX(0, 0) == 0 && SPX(0, 3) == 0);
    /* bitmap text without vector fonts: the 8x16 'I' stem is s px wide */
    cz_gfx_clear(0);
    vfont_on = false;
    cz_gfx_text(0, 0, "H", &cz_font_8x16, 0xFFFF, 0);
    int lit = 0;
    for (int i = 0; i < LW * S * LH * S; i++)
        lit += pix[i] == 0xFFFF;
    CHECK(lit > 0 && lit % 4 == 0);
    /* vector text: glyph inside the 7x16 logical cell, measured widths unchanged */
    vfont_on = true;
    cz_gfx_text(0, 0, "A", &cz_font_8x16, 0xFFFF, 0);   /* fits the face to the cell once */
    cz_gfx_clear(0);
    vglyph_calls = 0;
    int w = cz_gfx_text_width("AB", &cz_font_8x16);
    int x = cz_gfx_text(0, 0, "AB", &cz_font_8x16, 0xFFFF, 0);
    CHECK(x == w && w == 14 && vglyph_calls == 2);
    int minx = 999, maxx = -1, miny = 999, maxy = -1;
    for (int yy = 0; yy < LH * S; yy++)
        for (int xx = 0; xx < LW * S; xx++)
            if (SPX(xx, yy) == 0xFFFF) {
                minx = CZ_MIN(minx, xx); maxx = CZ_MAX(maxx, xx);
                miny = CZ_MIN(miny, yy); maxy = CZ_MAX(maxy, yy);
            }
    CHECK(minx >= 0 && maxx < 14 * S && miny >= 0 && maxy < 16 * S && maxx > 7 * S);
    /* box drawing keeps the tiling bitmap even with vector fonts */
    vglyph_calls = 0;
    cz_gfx_text(0, 0, "\xE2\x94\x80", &cz_font_6x8, 0xFFFF, 0);
    CHECK(vglyph_calls == 0);
    /* a code point the face lacks falls back to the bitmap */
    cz_gfx_text(0, 0, "\xC3\xA9", &cz_font_8x16, 0xFFFF, 0);
    vfont_on = false;
    /* copies between equal-scale surfaces */
    static u16 pix2[10 * S * 10 * S];
    cz_gfx_t s2;
    cz_gfx_surface_init_scaled(&s2, pix2, 10, 10, S);
    memset(pix2, 0, sizeof(pix2));
    cz_gfx_clear(0);
    cz_gfx_fill_rect(3, 3, 2, 2, 0xABCD);
    cz_rect_t cr = { 2, 2, 6, 6 };
    cz_gfx_copy(&s2, 0, 0, cz_gfx(), &cr);
    CHECK(pix2[(2) * 10 * S + 2] == 0xABCD && pix2[(5) * 10 * S + 5] == 0xABCD && pix2[0] == 0 &&
          pix2[6 * 10 * S + 6] == 0 && RECT_EQ(s2.dirty, 0, 0, 4, 4));
    /* 2x -> 1x averages each block */
    static u16 pix1[10 * 10];
    cz_gfx_t s1;
    cz_gfx_surface_init(&s1, pix1, 10, 10);
    memset(pix1, 0, sizeof(pix1));
    cz_gfx_clear(0);
    SPX(0, 0) = 0xF800; SPX(1, 0) = 0xF800; SPX(0, 1) = 0; SPX(1, 1) = 0;   /* half red */
    SPX(2, 0) = 0x07E0; SPX(3, 0) = 0x07E0; SPX(2, 1) = 0x07E0; SPX(3, 1) = 0x07E0;
    cz_rect_t dr = { 0, 0, 2, 1 };
    cz_gfx_copy(&s1, 0, 0, cz_gfx(), &dr);
    CHECK((pix1[0] >> 11) == 16 && pix1[1] == 0x07E0 && pix1[2] == 0);
    /* save/restore across a context switch: the screen follows the context */
    cz_gfx_state_t gst;
    cz_gfx_save(&gst);
    CHECK(gst.target == NULL);
#undef SPX
    cz_gfx_ctx_bind(NULL, NULL);
    cz_gfx_restore(&gst);
    CHECK(cz_gfx_ctx_current()->tgt == &cz_gfx_ctx_current()->screen);
    CHECK(cz_gfx_ctx_current() == cz_gfx_ctx_default());
}

/* ---- shadow contexts: a 2x window with a 1x copy for the LCD ---------------- */
static int shadow_presents;
static cz_rect_t shadow_seen;
static void shadow_hook(cz_gfx_ctx_t *c, const cz_rect_t *r)
{
    (void)r;
    shadow_presents++;
    shadow_seen = c->shadow->screen.dirty;      /* the presenter takes it */
    c->shadow->screen.dirty = cz_rect_xywh(0, 0, 0, 0);
}

/* the same scene, drawn by whatever context is bound */
static void shadow_scene(void)
{
    static const u16 img[6] = { 1, 2, 3, 4, 5, 6 };
    static const u8 mask[4] = { 255, 128, 64, 0 };
    static const u8 bits[2] = { 0xA0, 0x50 };
    cz_gfx_clear(0x1111);
    cz_gfx_fill_rect(2, 3, 10, 5, 0x2222);
    cz_gfx_rect(1, 1, 30, 20, 0x3333);
    cz_gfx_line(0, 0, 39, 29, 0x4444);
    cz_gfx_line_w(5, 25, 35, 20, 3, 0x5555);
    cz_gfx_round_rect(20, 2, 15, 12, 4, 0x6666, true);
    cz_gfx_round_rect(20, 15, 10, 8, 0, 0x7777, true);       /* r 0: nested fill_rect */
    cz_gfx_circle(10, 20, 5, 0x8888, false);
    cz_gfx_blit(30, 25, 3, 2, img);
    cz_gfx_blit_key(34, 25, 3, 2, img, 3);
    cz_gfx_bitmap1(0, 26, 4, 2, bits, 0xFFFF, 0, false);
    cz_gfx_fill_gradient(25, 0, 10, 10, 0xF800, 0x001F);
    cz_gfx_fill_rect_alpha(0, 0, 40, 30, 0x0000, 100);         /* blended once, not twice */
    cz_gfx_alpha_mask(2, 10, 2, 2, mask, 0xFFFF);
    cz_gfx_alpha_mask_scaled(5, 10, 4, 4, mask, 2, 2, 0x07E0);
    cz_gfx_text(1, 12, "Hi", &cz_font_8x16, 0xFFFF, 0x0000);
    cz_gfx_text_center(2, "ok", &cz_font_6x8, 0xFFE0, 0x0000);
    cz_rect_t box = { 15, 14, 39, 29 };
    cz_gfx_text_box(&box, "a b c d", &cz_font_6x8, 0xFFFF, 0x0000, CZ_ALIGN_LEFT, 0, true);
    cz_gfx_text_fit(0, 0, "abcdefghij", 20, &cz_font_6x8, 0x1234, 0x0000);
    cz_gfx_scroll(0, 26, 40, 4, 1, 0x0F0F);
}

static void test_shadow(void)
{
    enum { LW = 40, LH = 30, S = 2 };
    static u16 big[LW * S * LH * S], small[LW * LH], ref[LW * LH];
    static cz_gfx_ctx_t win, sh, plain;
    cz_gfx_ctx_init(&win, big, LW, LH, S, shadow_hook, NULL);
    cz_gfx_ctx_init(&sh, small, LW, LH, 1, NULL, NULL);
    cz_gfx_ctx_init(&plain, ref, LW, LH, 1, NULL, NULL);
    cz_gfx_ctx_set_shadow(&win, &sh);
    vfont_on = true;                       /* the 2x screen gets vector glyphs, the 1x shadow bitmaps */
    cz_gfx_ctx_bind(NULL, &plain);
    shadow_scene();
    cz_gfx_ctx_bind(NULL, &win);
    cz_rect_t lim = { 0, 0, LW, LH };
    cz_gfx_set_limit(&lim);
    shadow_scene();
    CHECK(!memcmp(small, ref, sizeof(ref)));             /* exactly what a 1x screen shows */
    /* the 2x screen got its own drawing, not a scaled copy of the shadow */
    CHECK(big[(10 * S) * LW * S + 22 * S] == small[10 * LW + 22] && small[10 * LW + 22] != ref[0]);
    /* clip follows the screen; the shadow's own clip is left alone */
    cz_rect_t keep = sh.screen.clip;
    cz_rect_t c = { 4, 4, 8, 8 };
    cz_gfx_set_clip(&c);
    cz_gfx_fill_rect(0, 0, LW, LH, 0xBEEF);
    CHECK(small[4 * LW + 4] == 0xBEEF && small[7 * LW + 7] == 0xBEEF && small[3 * LW + 4] != 0xBEEF &&
          small[4 * LW + 8] != 0xBEEF);
    CHECK(RECT_EQ(sh.screen.clip, keep.x0, keep.y0, keep.x1, keep.y1));
    cz_gfx_set_clip(NULL);
    /* the presenter is called for the shadow's damage and sees it */
    shadow_presents = 0;
    cz_gfx_present();
    CHECK(shadow_presents == 1 && RECT_EQ(shadow_seen, 0, 0, LW, LH));
    cz_gfx_present();
    CHECK(shadow_presents == 1);
    /* save / restore covers both */
    cz_rect_t sr = { 0, 0, 10, 10 };
    u16 was_small = small[5 * LW + 5], was_big = big[0];
    cz_gfx_pixels_t *p = cz_gfx_pixels_save(&sr);
    cz_gfx_fill_rect(0, 0, 10, 10, 0xDEAD);
    CHECK(small[5 * LW + 5] == 0xDEAD && big[0] == 0xDEAD);
    CHECK(cz_gfx_pixels_restore(p) && small[5 * LW + 5] == was_small && big[0] == was_big);
    /* a shadow that appeared after the save: restore asks for a repaint */
    cz_gfx_ctx_set_shadow(&win, NULL);
    cz_gfx_pixels_t *q = cz_gfx_pixels_save(&sr);
    cz_gfx_ctx_set_shadow(&win, &sh);
    CHECK(!cz_gfx_pixels_restore(q));
    cz_gfx_pixels_free(q);
    cz_gfx_pixels_free(p);
    /* off-screen targets are not shadowed; copies to the screen are */
    static u16 off[LW * S * LH * S];
    cz_gfx_t o;
    cz_gfx_surface_init_scaled(&o, off, LW, LH, S);
    cz_gfx_set_target(&o);
    cz_gfx_fill_rect(0, 0, 4, 4, 0x0F0F);
    cz_gfx_set_target(NULL);
    CHECK(small[0] != 0x0F0F);
    cz_rect_t cr = { 0, 0, 4, 4 };
    cz_gfx_copy(cz_gfx(), 0, 0, &o, &cr);
    CHECK(small[0] == 0x0F0F && small[3 * LW + 3] == 0x0F0F && big[0] == 0x0F0F);
    /* no shadow: nothing goes there */
    cz_gfx_ctx_set_shadow(&win, NULL);
    cz_gfx_fill_rect(0, 0, 4, 4, 0x1357);
    CHECK(small[0] == 0x0F0F && big[0] == 0x1357);
    vfont_on = false;
    cz_gfx_ctx_bind(NULL, NULL);
}

/* the HDMI desktop's wallpaper (gui/ui/wallpaper.c) */
static void test_wallpaper(void)
{
    ui_wallpaper_t wp;
    CHECK(ui_wallpaper_init(&wp, 0, 100, CZ_RGB(40, 160, 255), CZ_RGB(14, 16, 22)) == -1);
    CHECK(ui_wallpaper_init(&wp, 100, 0, CZ_RGB(40, 160, 255), CZ_RGB(14, 16, 22)) == -1);
    const int W = 480, H = 270;
    static u16 a[480 * 270], b[480 * 270];
    static const cz_color_t accents[] = {
        CZ_RGB(40, 160, 255), CZ_RGB(255, 150, 40), CZ_RGB(60, 210, 120), CZ_RGB(235, 90, 200),
        CZ_RGB(255, 84, 84), CZ_RGB(250, 210, 50), CZ_RGB(40, 210, 200), CZ_RGB(150, 120, 255),
        CZ_WHITE, CZ_BLACK,
    };
    for (unsigned i = 0; i < sizeof accents / sizeof accents[0]; i++) {
        CHECK(ui_wallpaper_init(&wp, W, H, accents[i], CZ_RGB(14, 16, 22)) == 0);
        ui_wallpaper_rows(&wp, a, W, 0, H);
        /* in bands, as the desktop paints it, with rows past the end ignored */
        memset(b, 0, sizeof b);
        for (int y = 0; y < H; y += 16)
            ui_wallpaper_rows(&wp, b + y * W, W, y, y + 16);
        CHECK(!memcmp(a, b, sizeof a));
        /* dark: nothing near white, so window frames and text stay apart from it */
        int bright = 0;
        for (int k = 0; k < W * H; k++)
            bright += ((a[k] >> 11) & 31) > 24 || ((a[k] >> 5) & 63) > 48 || (a[k] & 31) > 24;
        CHECK(bright == 0);
        /* the sky darkens downwards: blue in the top rows above the bottom rows */
        long top = 0, bot = 0;
        for (int y = 0; y < 20; y++)
            for (int x = 0; x < W; x++) {
                top += a[y * W + x] & 31;
                bot += a[(H - 1 - y) * W + x] & 31;
            }
        CHECK(top > bot);
        /* dithered: no bands down a column away from the ribbons (mean run of equal pixels) */
        int runs = 1;
        for (int y = 1; y < H; y++)
            runs += a[y * W + 20] != a[(y - 1) * W + 20];
        CHECK(H / runs < 4);
        ui_wallpaper_free(&wp);
        CHECK(wp.col == NULL);
    }
    /* one pixel, one row */
    CHECK(ui_wallpaper_init(&wp, 1, 1, CZ_RGB(40, 160, 255), CZ_BLACK) == 0);
    u16 one = 0xFFFF;
    ui_wallpaper_rows(&wp, &one, 1, 0, 1);
    CHECK(one != 0xFFFF);
    ui_wallpaper_free(&wp);
}

/* the 4:3 path (1.5 on 1080p: 2560x1440 -> 1920x1080) gives the generic
 * loop's pixels bit for bit, for the whole screen and for odd rectangles */
static void test_scaler43(void)
{
    enum { OW = 1920, OH = 120, IW = 2560, IH = 160 };
    static u16 src[IW * IH], a[OW * OH], b[OW * OH];
    static ui_taps_t tx[OW], ty[OH];
    CHECK(ui_scaler_taps(tx, OW, IW) == 0 && ui_scaler_taps(ty, OH, IH) == 0);
    u32 seed = 12345;
    for (int i = 0; i < IW * IH; i++) {
        seed = seed * 1103515245u + 12345u;
        src[i] = (u16)(seed >> 16);
    }
    for (int y = 0; y < 40; y++)                     /* a smooth ramp too: the dither matters there */
        for (int x = 0; x < IW; x++)
            src[y * IW + x] = (u16)(((x * 31 / IW) << 11) | ((x * 63 / IW) << 5) | (y * 31 / 40));
    memset(a, 0x55, sizeof a);
    memset(b, 0x55, sizeof b);
    ui_scaler_rect(src, IW, a, OW, tx, ty, 0, 0, OW, OH);
    ui_scaler_rect_ref(src, IW, b, OW, tx, ty, 0, 0, OW, OH);
    CHECK(!memcmp(a, b, sizeof a));
    static const int r[][4] = { { 1, 1, 50, 7 }, { 2, 3, 1919, 119 }, { 100, 10, 101, 11 }, { 30, 0, 1890, 1 },
                                { 1897, 5, 1920, 120 }, { 4, 9, 29, 33 }, { 0, 59, 1920, 61 } };
    for (unsigned k = 0; k < sizeof r / sizeof r[0]; k++) {
        memset(a, 0x55, sizeof a);
        memset(b, 0x55, sizeof b);
        ui_scaler_rect(src, IW, a, OW, tx, ty, r[k][0], r[k][1], r[k][2], r[k][3]);
        ui_scaler_rect_ref(src, IW, b, OW, tx, ty, r[k][0], r[k][1], r[k][2], r[k][3]);
        CHECK(!memcmp(a, b, sizeof a));            /* also: nothing outside the rectangle */
        /* in strips of 3 rows, as the worker cores do it */
        memset(a, 0x55, sizeof a);
        for (int y = r[k][1], i = 0; y < r[k][3]; y += 3, i++)
            ui_scaler_rect_slot(i % UI_SCALER_SLOTS, src, IW, a, OW, tx, ty, r[k][0], y, r[k][2],
                                y + 3 < r[k][3] ? y + 3 : r[k][3]);
        CHECK(!memcmp(a, b, sizeof a));
    }
}

/* shrinking the desktop for fractional scales (gui/ui/scaler.c) */
static void test_scaler(void)
{
    ui_taps_t t[1920];
    CHECK(ui_scaler_taps(t, 3, 2) == -1);          /* growing */
    CHECK(ui_scaler_taps(t, 3, 6) == -1);          /* half or less */
    CHECK(ui_scaler_taps(t, 0, 1) == -1);
    /* 4 -> 3 (1.5x drawn at 2x): areas of 4/3 source pixels */
    CHECK(ui_scaler_taps(t, 3, 4) == 0);
    CHECK(t[0].s0 == 0 && t[0].n == 2 && t[0].w[0] == 192 && t[0].w[1] == 64);
    CHECK(t[1].s0 == 1 && t[1].n == 2 && t[1].w[0] == 128 && t[1].w[1] == 128);
    CHECK(t[2].s0 == 2 && t[2].n == 2 && t[2].w[0] == 64 && t[2].w[1] == 192);
    CHECK(ui_scaler_taps(t, 5, 5) == 0 && t[3].s0 == 3 && t[3].n == 1 && t[3].w[0] == 256);
    /* every ratio the desktop uses: weights sum to 256, taps stay inside */
    static const int pcts[] = { 125, 150, 175, 250, 350 };
    for (unsigned k = 0; k < sizeof pcts / sizeof pcts[0]; k++) {
        int K = (pcts[k] + 99) / 100;
        int outs[2] = { 1920, 1080 };
        for (int a = 0; a < 2; a++) {
            int in = outs[a] * 100 / pcts[k] * K;
            CHECK(ui_scaler_taps(t, outs[a], in) == 0);
            int bad = 0;
            for (int o = 0; o < outs[a]; o++) {
                int sum = 0;
                for (int i = 0; i < t[o].n; i++)
                    sum += t[o].w[i];
                bad += sum != 256 || t[o].n < 1 || t[o].n > 3 || t[o].s0 + t[o].n > in;
            }
            CHECK(bad == 0);
        }
    }
    /* 1.5x of a 160x90 output: a 213x120 drawing at 2x */
    enum { OW = 160, OH = 90, IW = OW * 100 / 150 * 2, IH = OH * 100 / 150 * 2 };
    static u16 src[IW * IH], a[OW * OH], b[OW * OH];
    ui_taps_t tx[OW], ty[OH];
    CHECK(ui_scaler_taps(tx, OW, IW) == 0 && ui_scaler_taps(ty, OH, IH) == 0);
    /* a flat colour stays exactly that colour */
    for (int i = 0; i < IW * IH; i++)
        src[i] = CZ_RGB(40, 160, 255);
    ui_scaler_rect(src, IW, a, OW, tx, ty, 0, 0, OW, OH);
    int off = 0;
    for (int i = 0; i < OW * OH; i++)
        off += a[i] != CZ_RGB(40, 160, 255);
    CHECK(off == 0);
    /* a horizontal ramp: column averages keep rising (the dither does not bias it) */
    for (int y = 0; y < IH; y++)
        for (int x = 0; x < IW; x++)
            src[y * IW + x] = (u16)(((x * 31 / (IW - 1)) << 11) | ((x * 63 / (IW - 1)) << 5));
    ui_scaler_rect(src, IW, a, OW, tx, ty, 0, 0, OW, OH);
    int prev = -1, falls = 0;
    for (int x = 0; x < OW; x += 8) {
        int sum = 0;
        for (int y = 0; y < OH; y++)
            sum += a[y * OW + x] >> 11;
        falls += sum < prev;
        prev = sum;
    }
    CHECK(falls == 0);
    /* a change to a source rectangle: redoing only its span gives the whole result */
    for (int i = 0; i < IW * IH; i++)
        src[i] = (u16)(i * 2654435761u >> 16);
    ui_scaler_rect(src, IW, a, OW, tx, ty, 0, 0, OW, OH);
    memcpy(b, a, sizeof a);
    for (int y = 37; y < 61; y++)
        for (int x = 101; x < 150; x++)
            src[y * IW + x] = (u16)~src[y * IW + x];
    int x0, x1, y0, y1;
    ui_scaler_span(IW, OW, 101, 150, &x0, &x1);
    ui_scaler_span(IH, OH, 37, 61, &y0, &y1);
    CHECK(x0 <= 101 * OW / IW && x1 >= 150 * OW / IW && x1 <= OW && y1 <= OH);
    ui_scaler_rect(src, IW, b, OW, tx, ty, x0, y0, x1, y1);
    ui_scaler_rect(src, IW, a, OW, tx, ty, 0, 0, OW, OH);
    CHECK(!memcmp(a, b, sizeof a));
    ui_scaler_span(IW, OW, 0, IW, &x0, &x1);
    CHECK(x0 == 0 && x1 == OW);
    test_scaler43();
}

int main(void)
{
    test_rect_helpers();
    test_fill_clipping();
    test_clip_rect();
    test_limit();
    test_present();
    test_overlay();
    test_direct();
    test_lines();
    test_shapes();
    test_antialias();
    test_blits();
    test_scroll();
    test_targets();
    test_text();
    test_fit_wrap();
    test_blend();
    test_scaled();
    test_shadow();
    test_wallpaper();
    test_scaler();
    printf("gui host tests: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
