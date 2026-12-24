/* GUI demo / self test, built with -D CZ_SELFTEST_GUI.
 *
 * Launches the hidden app "guidemo" after boot.  Pages advance with Enter;
 * every step logs "guidemo: ..." so tools/emu/czrun.py scripts can wait for
 * it and take screenshots.  The last step measures that an idle UI does not
 * flush anything (battery: the CPU must be able to sleep).
 *
 *   python3 tools/build.py -B build/gui -j4 -D CZ_SELFTEST_GUI
 *   tests/host/gui/emu_demo.sh            (screenshots in build/gui/demo/)
 */
#ifdef CZ_SELFTEST_GUI
#include "ui_priv.h"
#include <cz/gfx.h>
#include <string.h>
#include <stdio.h>

#define TAG "guidemo"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; CZ_LOGE(TAG, "FAIL %s:%d %s", __FILE__, __LINE__, #c); } } while (0)

static bool wait_enter(void)
{
    cz_ui_event_t ev;
    for (;;) {
        int t = cz_ui_get_event(&ev, -1);
        if (t == CZ_UI_EV_QUIT)
            return false;
        if (cz_ui_key_down(&ev) && (ev.key.code == CZ_KEY_ENTER || ev.key.code == CZ_KEY_RIGHT))
            return true;
    }
}

static void header(const char *title, int page)
{
    const cz_theme_t *t = cz_theme();
    char buf[48];
    cz_gfx_set_clip(NULL);
    cz_gfx_clear(t->bg);
    snprintf(buf, sizeof(buf), "GUI demo %d/4: %s", page, title);
    cz_ui_set_title(buf);
}

/* ---- page 1: primitives ---------------------------------------------------- */
static const u8 smiley[] = {   /* 16x16 1bpp */
    0x07, 0xE0, 0x18, 0x18, 0x20, 0x04, 0x40, 0x02, 0x4C, 0x32, 0x8C, 0x31, 0x80, 0x01, 0x80, 0x01,
    0x80, 0x01, 0x90, 0x09, 0x48, 0x12, 0x47, 0xE2, 0x20, 0x04, 0x18, 0x18, 0x07, 0xE0, 0x00, 0x00,
};

static void page_primitives(void)
{
    const cz_theme_t *t = cz_theme();
    header("primitives", 1);
    int y0 = CZ_UI_APP_Y;
    /* line fan */
    for (int i = 0; i <= 8; i++)
        cz_gfx_line(8, y0 + 70, 8 + i * 9, y0 + 6, cz_color_blend(t->accent, CZ_RED, (u8)(i * 30)));
    cz_gfx_line_w(8, y0 + 80, 80, y0 + 100, 3, t->ok);
    /* rectangles */
    cz_gfx_rect(96, y0 + 6, 40, 28, t->fg);
    cz_gfx_fill_rect(100, y0 + 10, 32, 20, t->warn);
    cz_gfx_round_rect(144, y0 + 6, 48, 28, 8, t->accent, true);
    cz_gfx_round_rect(200, y0 + 6, 48, 28, 8, t->fg, false);
    /* circles */
    cz_gfx_circle(116, y0 + 60, 18, t->ok, true);
    cz_gfx_circle(160, y0 + 60, 18, t->fg, false);
    cz_gfx_circle(160, y0 + 60, 10, CZ_MAGENTA, false);
    /* gradient + alpha */
    cz_gfx_fill_gradient(256, y0 + 6, 56, 60, t->accent, CZ_RGB(10, 10, 40));
    cz_gfx_fill_rect_alpha(240, y0 + 40, 40, 40, CZ_YELLOW, 120);
    /* colour-keyed blit: 12x12 diamond, magenta transparent */
    static u16 spr[12 * 12];
    for (int y = 0; y < 12; y++)
        for (int x = 0; x < 12; x++) {
            int d = (x < 6 ? 5 - x : x - 6) + (y < 6 ? 5 - y : y - 6);
            spr[y * 12 + x] = d <= 5 ? CZ_RGB(255, 200 - d * 30, 40) : 0xF81F;
        }
    for (int i = 0; i < 4; i++)
        cz_gfx_blit_key(196 + i * 10, y0 + 50 + (i & 1) * 6, 12, 12, spr, 0xF81F);
    /* 1bpp bitmaps */
    cz_gfx_bitmap1(96, y0 + 90, 16, 16, smiley, CZ_YELLOW, t->bg, true);
    cz_gfx_bitmap1(116, y0 + 90, 16, 16, smiley, CZ_BLACK, CZ_YELLOW, false);
    /* clipping: text and circle clipped to a box */
    cz_rect_t box = cz_rect_xywh(150, y0 + 90, 90, 40);
    cz_gfx_rect(box.x0 - 1, box.y0 - 1, 92, 42, t->dim);
    cz_gfx_set_clip(&box);
    cz_gfx_circle(150, y0 + 90, 30, t->accent, true);
    cz_gfx_text(160, y0 + 118, "clipped text!", &cz_font_8x16, t->fg, t->fg);
    cz_gfx_set_clip(NULL);
    /* scroll a strip */
    for (int i = 0; i < 6; i++)
        cz_gfx_fill_rect(250, y0 + 90 + i * 8, 60, 8, i & 1 ? t->panel : t->border);
    cz_gfx_scroll(250, y0 + 90, 60, 48, -4, CZ_RED);
    cz_gfx_text(8, y0 + 140, "lines rects circles gradient alpha blit 1bpp clip scroll", &cz_font_5x7, t->dim, t->dim);
    cz_gfx_present();
}

/* ---- page 2: fonts ----------------------------------------------------------------- */
static void page_fonts(void)
{
    const cz_theme_t *t = cz_theme();
    header("fonts", 2);
    int y = CZ_UI_APP_Y + 3;
    cz_gfx_text(4, y, "5x7: The quick brown fox jumps over the lazy dog 0123456789 %:/.", &cz_font_5x7, t->dim, t->dim);
    y += 9;
    cz_gfx_text(4, y, "6x8: The quick brown fox jumps over the lazy dog!", &cz_font_6x8, t->fg, t->fg);
    y += 8;
    cz_gfx_text(4, y, "\xC3\x80\xC3\x89\xC3\x8E\xC3\x95\xC3\x9C \xC3\xA0\xC3\xA9\xC3\xAE\xC3\xB5\xC3\xBC \xC3\x9F\xC3\xB1\xC3\xA7 "
                "\xC2\xA3\xC2\xB1\xC2\xB0 \xCE\xB1\xCE\xB2\xCE\xB3\xCE\xA9 \xD0\x96\xD0\xB8\xD0\xB7\xD0\xBD\xD1\x8C "
                "\xE2\x89\xA4\xE2\x89\xA5\xE2\x89\xA0\xCF\x80 \xE2\x97\x86", &cz_font_6x8, t->fg, t->fg);
    y += 10;
    /* box drawing + blocks + braille (6x8 tiles seamlessly) */
    static const char *const boxes[] = {
        "\xE2\x94\x8C\xE2\x94\x80\xE2\x94\x80\xE2\x94\xAC\xE2\x94\x80\xE2\x94\x80\xE2\x94\x90 "
        "\xE2\x95\x94\xE2\x95\x90\xE2\x95\x90\xE2\x95\xA6\xE2\x95\x90\xE2\x95\x90\xE2\x95\x97 "
        "\xE2\x95\xAD\xE2\x94\x80\xE2\x94\x80\xE2\x95\xAE \xE2\x96\x91\xE2\x96\x91\xE2\x96\x92\xE2\x96\x92\xE2\x96\x93\xE2\x96\x93\xE2\x96\x88\xE2\x96\x88 "
        "\xE2\x96\x81\xE2\x96\x82\xE2\x96\x83\xE2\x96\x84\xE2\x96\x85\xE2\x96\x86\xE2\x96\x87\xE2\x96\x88",
        "\xE2\x94\x82" "ab\xE2\x94\x82" "cd\xE2\x94\x82 \xE2\x95\x91" "ef\xE2\x95\x91" "gh\xE2\x95\x91 "
        "\xE2\x94\x82xy\xE2\x94\x82 \xE2\xA3\xBF\xE2\xA1\x87\xE2\xA2\xB8\xE2\xA0\xBF\xE2\xA3\x80\xE2\xA0\x89 "
        "\xE2\x96\x96\xE2\x96\x97\xE2\x96\x98\xE2\x96\x99\xE2\x96\x9A\xE2\x96\x9B\xE2\x96\x9C\xE2\x96\x9D\xE2\x96\x9E\xE2\x96\x9F",
        "\xE2\x94\x94\xE2\x94\x80\xE2\x94\x80\xE2\x94\xB4\xE2\x94\x80\xE2\x94\x80\xE2\x94\x98 "
        "\xE2\x95\x9A\xE2\x95\x90\xE2\x95\x90\xE2\x95\xA9\xE2\x95\x90\xE2\x95\x90\xE2\x95\x9D "
        "\xE2\x95\xB0\xE2\x94\x80\xE2\x94\x80\xE2\x95\xAF \xE2\x8E\xBA\xE2\x8E\xBB\xE2\x94\x80\xE2\x8E\xBC\xE2\x8E\xBD "
        "\xE2\x90\x89\xE2\x90\x8C\xE2\x90\x8D\xE2\x90\x8A\xE2\x90\xA4\xE2\x90\x8B",
    };
    for (int i = 0; i < 3; i++, y += 8)
        cz_gfx_text(4, y, boxes[i], &cz_font_6x8, t->accent, t->accent);
    y += 4;
    cz_gfx_text(4, y, "8x16: Settings \xE2\x80\xA2 Music \xE2\x86\x92 \xC3\x89t\xC3\xA9 \xE2\x80\xA6", &cz_font_8x16, t->fg, t->fg);
    y += 17;
    /* Japanese via the ja12 fallback, NFD kana composed (\xE3\x81\x8B + U+3099 = \xE3\x81\x8C) */
    cz_gfx_text(4, y, "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E: \xE3\x81\x8B\xE3\x82\x99\xE3\x81\xA3\xE3\x81\x93\xE3\x81\x86"
                "\xE3\x81\xAE\xE3\x82\xA6\xE3\x82\xBF.mp3 \xE6\x9D\xB1\xE4\xBA\xAC\xE9\x9F\xB3\xE6\xA5\xBD",
                &cz_font_8x16, t->ok, t->ok);
    y += 17;
    cz_gfx_text(4, y, "missing \xE0\xB8\x81 \xF0\x9F\x98\x80 -> box; e\xCC\x81 = \xC3\xA9", &cz_font_8x16, t->dim, t->dim);
    y += 17;
    cz_gfx_text_fit(4, y, "A very long file name that does not fit into the space available.flac", 200,
                    &cz_font_8x16, t->fg, t->fg);
    cz_gfx_text_right(316, y, "right", &cz_font_8x16, t->warn, t->warn);
    cz_gfx_present();

    CHECK(cz_font_has(&cz_font_8x16, 0x65E5));          /* 日 via fallback */
    CHECK(!cz_font_has(&cz_font_8x16, 0x0E01));         /* Thai: box */
    CHECK(cz_gfx_text_width("\xE3\x81\x8B\xE3\x82\x99", &cz_font_8x16) == 12);   /* composed, one wide glyph */
    CHECK(cz_gfx_text_width("e\xCC\x81", &cz_font_8x16) == 8);
}

/* ---- page 3/4: widgets ------------------------------------------------------------------ */
static void draw_app_background(void)
{
    const cz_theme_t *t = cz_theme();
    cz_gfx_set_clip(NULL);
    cz_gfx_clear(t->bg);
    for (int i = 0; i < 10; i++)
        cz_gfx_text(8, CZ_UI_APP_Y + 4 + i * 15, "app content below the dialog", &cz_font_8x16,
                    cz_color_blend(t->accent, t->dim, (u8)(i * 25)), t->bg);
    cz_gfx_present();
}

static void page_widgets(void)
{
    header("widgets", 3);
    draw_app_background();
    static const char *const items[] = { "Wi-Fi", "Bluetooth", "Display", "Sound", "SSH server", "Power",
                                         "Date & time", "Storage", "About" };
    static const char *const vals[] = { "Home-5G", "Off", "60%", "55%", "On", NULL, "UTC+9", "3.2 GiB", NULL };
    CZ_LOGI(TAG, "menu open");
    int sel = cz_ui_menu_ex("Settings", items, vals, 9, 0);
    CZ_LOGI(TAG, "menu -> %d", sel);
    char msg[64];
    snprintf(msg, sizeof(msg), "You picked \"%s\".", sel >= 0 ? items[sel] : "nothing");
    CZ_LOGI(TAG, "message open");
    cz_ui_message("Menu result", msg);

    char name[64] = "cardputer";
    CZ_LOGI(TAG, "input open");
    int n = cz_ui_input("Device name", "Name shown to Bluetooth and Wi-Fi peers:", name, sizeof(name), false);
    CZ_LOGI(TAG, "input -> %d '%s'", n, name);
    char pw[32] = "";
    CZ_LOGI(TAG, "password open");
    n = cz_ui_input("Wi-Fi password", "Home-5G (WPA2)", pw, sizeof(pw), true);
    CZ_LOGI(TAG, "password -> %d", n);
    CZ_LOGI(TAG, "confirm open");
    bool yes = cz_ui_confirm("Delete file?", "song.mp3 will be removed permanently.");
    CZ_LOGI(TAG, "confirm -> %d", yes);

    header("progress & notices", 4);
    draw_app_background();
    for (int p = 0; p <= 100 && !cz_ui_should_quit(); p += 5) {
        cz_ui_progress("Copying", "music/album/track01.flac", p);
        if (p == 50)
            CZ_LOGI(TAG, "progress 50");
        cz_sleep_ms(60);
    }
    cz_ui_progress_done();
    cz_ui_toast("Saved to /sd/notes.txt", 2500);
    cz_ui_notify("Wi-Fi", "Connected to Home-5G (192.168.1.20)");
    CZ_LOGI(TAG, "notices shown");
    {
        /* long menu: scrolling + scroll bar */
        static const char *songs[40];
        static char names[40][24];
        for (int i = 0; i < 40; i++) {
            snprintf(names[i], sizeof(names[i]), "Track %02d - Song", i + 1);
            songs[i] = names[i];
        }
        CZ_LOGI(TAG, "long menu open");
        int s = cz_ui_menu("Playlist (40)", songs, 40, 20);
        CZ_LOGI(TAG, "long menu -> %d", s);
    }
}

static void demo_main(void *arg)
{
    CZ_LOGI(TAG, "page 1 primitives");
    page_primitives();
    if (!wait_enter())
        return;
    CZ_LOGI(TAG, "page 2 fonts");
    page_fonts();
    if (!wait_enter())
        return;
    CZ_LOGI(TAG, "page 3 widgets");
    page_widgets();
    if (cz_ui_should_quit())
        return;

    /* idle check: nothing may be flushed while nothing changes */
    header("idle", 4);
    cz_gfx_text(8, 40, "Idle: no redraws, CPU sleeps.", &cz_font_8x16, cz_theme()->fg, cz_theme()->fg);
    cz_gfx_present();
    cz_sleep_ms(4000);          /* toast / banner expire */
    u32 f0 = cz_gfx_flush_count();
    u64 idle0 = cz_idle_time_us(), t0 = cz_time_us();
    cz_ui_event_t ev;
    u64 end = cz_time_ms() + 5000;      /* wait 5 s, ignoring stray key releases */
    while (cz_time_ms() < end)
        if (cz_ui_get_event(&ev, (int)(end - cz_time_ms())) == CZ_UI_EV_QUIT)
            return;
    u32 f1 = cz_gfx_flush_count();
    u64 idle_pct = (cz_idle_time_us() - idle0) * 100 / CZ_MAX(cz_time_us() - t0, 1);
    CZ_LOGI(TAG, "idle 5 s: %u flushes, CPU idle %llu%%", (unsigned)(f1 - f0), (unsigned long long)idle_pct);
    CHECK(f1 - f0 <= 1);        /* at most one clock minute change */
    CHECK(idle_pct >= 80);
    CZ_LOGI(TAG, "%s (%d failures)", fails ? "FAIL" : "PASS", fails);
    CZ_LOGI(TAG, "done");
    wait_enter();
}

CZ_APP(guidemo, .title = "GUI demo", .glyph = 'G', .color = CZ_RGB(40, 160, 255), .main = demo_main,
       .flags = CZ_APP_F_HIDDEN);

static int gui_selftest_start(void)
{
    if (cz_ui_running())
        cz_app_launch("guidemo", NULL);
    return 0;
}
CZ_INIT(gui_selftest_start, CZ_INIT_APP);
#endif
