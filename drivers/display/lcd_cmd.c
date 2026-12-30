/* `lcd` shell command: display status, backlight, panel power, test images.
 * Goes through the display HAL, so it works with the ST7789 and PV backends. */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/board.h>
#include <cz/display_lcd.h>
#include <stdlib.h>
#include <string.h>

static const char *state_name(int s) { return s == 0 ? "init" : s == 1 ? "on" : "off"; }

static void test_pattern(u16 *fb)
{
    static const u16 bars[8] = { 0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000 };
    for (int y = 0; y < CZ_LCD_HEIGHT; y++)
        for (int x = 0; x < CZ_LCD_WIDTH; x++) {
            u16 c;
            if (y < 100)
                c = bars[x * 8 / CZ_LCD_WIDTH];
            else if (y < 135) {   /* grey ramp */
                int v = x * 255 / (CZ_LCD_WIDTH - 1);
                c = (u16)(((v >> 3) << 11) | ((v >> 2) << 5) | (v >> 3));
            } else                /* 1-pixel checker + border to check offsets */
                c = ((x + y) & 1) ? 0xFFFF : 0x0000;
            if (x == 0 || y == 0 || x == CZ_LCD_WIDTH - 1 || y == CZ_LCD_HEIGHT - 1)
                c = 0xF800;
            fb[y * CZ_LCD_WIDTH + x] = c;
        }
}

static int cmd_lcd(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2) {
        cz_display_stats_t st;
        cz_display_get_stats(&st);
        cz_tty_printf(tty, "backend %s, panel %s, backlight %d%% (pwm %d/1000)\n",
                      st.backend ? st.backend : "none", cz_display_is_on() ? "on" : "off",
                      cz_display_get_backlight(), st.backlight_permille);
        cz_tty_printf(tty, "state %s  flushes %u (unchanged %u)  rects %u  pixels %llu\n",
                      state_name(st.state), st.flushes, st.flushes_skipped, st.rects_sent,
                      (unsigned long long)st.pixels_sent);
        cz_tty_printf(tty, "dma chunks %u  busy %llu ms  errors %u  sleeps %u wakes %u  without a copy %u\n",
                      st.dma_chunks, (unsigned long long)(st.busy_us / 1000), st.errors,
                      st.sleeps, st.wakes, cz_st7789_shows());
        return 0;
    }
    if (!strcmp(argv[1], "recover") && cz_platform() == CZ_PLATFORM_HW) {
        int rc = cz_st7789_recover();
        cz_tty_printf(tty, "lcd recovery %s\n", rc ? "unavailable" : "requested");
        return rc ? 1 : 0;
    }
    if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) {
        cz_display_set_power(argv[1][1] == 'n');
        return 0;
    }
    if (!strcmp(argv[1], "bl") && argc > 2) {
        cz_display_set_backlight(atoi(argv[2]));
        return 0;
    }
    if (!strcmp(argv[1], "hz") && cz_platform() == CZ_PLATFORM_HW) {
        const u32 hz = cz_st7789_set_hz(argc > 2 ? (u32)atoi(argv[2]) * 100000u : 0u);
        cz_tty_printf(tty, "pixel clock %u kHz, %u us a full frame\n", hz / 1000u,
                      (u32)((u64)CZ_LCD_WIDTH * CZ_LCD_HEIGHT * 16u * 1000000u / hz));
        return 0;
    }
    if (!strcmp(argv[1], "strips") && cz_platform() == CZ_PLATFORM_HW) {
        const int px = cz_st7789_set_strips(argc > 2 ? atoi(argv[2]) : CZ_ST7789_STRIPS_ASK);
        cz_tty_printf(tty, px ? "strips of %d px, from the %s\n" : "row by row\n", abs(px), px > 0 ? "right" : "left");
        return 0;
    }
    if (!strcmp(argv[1], "splash") || !strcmp(argv[1], "test")) {
        const bool show = argc > 2 && argv[1][0] == 't' && !strcmp(argv[2], "show");
        u16 *fb = cz_dma_alloc(CZ_LCD_WIDTH * CZ_LCD_HEIGHT * 2, 64);
        if (!fb)
            return 1;
        if (argv[1][0] == 's') {
            char text[54] = "";   /* 320 px / 6 px per glyph */
            for (int i = 2; i < argc; i++) {
                if (i > 2)
                    strncat(text, " ", sizeof(text) - strlen(text) - 1);
                strncat(text, argv[i], sizeof(text) - strlen(text) - 1);
            }
            cz_display_splash_render(fb, text[0] ? text : "lcd splash");
        } else {
            test_pattern(fb);
        }
        u64 t0 = cz_time_us();
        const int rc = show ? cz_display_show(fb) : cz_display_flush(fb, NULL);
        u64 t1 = cz_time_us();
        cz_display_wait_idle();
        u64 t2 = cz_time_us();
        cz_dma_free(fb);
        if (rc < 0) {
            cz_tty_printf(tty, "lcd: not possible now (%d)\n", rc);
            return 1;
        }
        cz_tty_printf(tty, "flush returned after %llu us, transfer done after %llu us\n",
                      (unsigned long long)(t1 - t0), (unsigned long long)(t2 - t0));
        return 0;
    }
    cz_tty_printf(tty, "usage: lcd [on|off|recover|bl <0-100>|hz [100 kHz units]|strips [N|-N|0]|splash [text]|test [show]]\n");
    return 1;
}
CZ_SHELL_CMD(lcd, "lcd [on|off|recover|bl N|hz [N]|strips [N]|splash|test [show]] - display status and control", cmd_lcd);
