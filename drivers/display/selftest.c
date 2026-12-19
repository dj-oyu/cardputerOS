/* Display self test for the emulator (PV backend), built only with
 *   python3 tools/build.py -B build/display/selftest -D CZ_SELFTEST_DISPLAY
 * and driven by tests/host/display/pv_test.py, which checks the PV display
 * block and frame buffer from the host side after every "dispst: step N".  */
#ifdef CZ_SELFTEST_DISPLAY
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/board.h>
#include <cz/display_lcd.h>

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT

static void step(int n, const char *what)
{
    CZ_LOGI("dispst", "step %d %s", n, what);
    cz_sleep_ms(400);   /* the host inspects the state meanwhile */
}

static void dispst_thread(void *arg)
{
    static u16 fb[W * H];
    cz_sleep_ms(200);
    step(1, "splash");

    for (u32 i = 0; i < W * H; i++)
        fb[i] = (u16)((i * 2654435761u) >> 16);
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    step(2, "full");

    for (int y = 50; y < 70; y++)
        for (int x = 100; x < 140; x++)
            fb[y * W + x] = 0xF800;
    cz_display_flush(fb, NULL);             /* whole screen, only the rect changed */
    step(3, "rect");

    cz_display_flush(fb, NULL);             /* nothing changed */
    step(4, "same");

    fb[W * H - 1] ^= 0xFFFF;
    cz_display_flush(fb, NULL);
    step(5, "pixel");

    fb[0] ^= 0xFFFF;
    cz_rect_t big = { -10, -10, 400, 400 }, empty = { 5, 5, 5, 9 };
    cz_display_flush(fb, &big);
    cz_display_flush(fb, &empty);
    step(6, "clip");

    fb[100 * W + 200] = 0x1234;             /* changed, but outside the flushed rect */
    cz_rect_t corner = { 0, 0, 10, 10 };
    cz_display_flush(fb, &corner);
    step(7, "outside");

    cz_display_set_backlight(25);
    step(8, "bl25");
    cz_display_set_backlight(0);
    step(9, "bl0");
    cz_display_set_backlight(150);          /* HAL clamps */
    step(10, "bl150");
    cz_display_set_backlight(60);

    cz_display_set_power(false);
    step(11, "off");
    fb[10 * W + 10] = 0x0F0F;
    cz_display_flush(fb, NULL);
    step(12, "flush-off");
    cz_display_set_power(true);
    step(13, "on");

    cz_display_splash_render(fb, "display selftest done");
    cz_display_flush(fb, NULL);
    cz_display_wait_idle();
    cz_display_stats_t st;
    cz_display_get_stats(&st);
    CZ_LOGI("dispst", "stats backend=%s flushes=%u skipped=%u rects=%u pixels=%llu sleeps=%u wakes=%u",
            st.backend ? st.backend : "-", st.flushes, st.flushes_skipped, st.rects_sent,
            (unsigned long long)st.pixels_sent, st.sleeps, st.wakes);
    step(14, "done");
}

static int dispst_init(void)
{
    cz_thread_create("dispst", dispst_thread, NULL, 0, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(dispst_init, CZ_INIT_APP);
#endif
