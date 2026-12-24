/* Host unit tests for gui/gfx: clipping, dirty rectangles, present/flush
 * merging, overlays, primitives, text measuring/wrapping. */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/board.h>
#include <stdio.h>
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
    CHECK(!cz_font_has(&cz_font_6x8, 0x6F22));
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
    printf("gui host tests: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
