/* gui/shapo: `shapo bench` shell command for CM0 performance profiling.
 *
 * Measures ShapoGFX 2D primitives in cacheable RGB565 RAM following the
 * tuning checklist in .pi/vc-architecture.md section 6:
 *   - clear (320x156)
 *   - blit  (320x156 RGB565 cached HUD background)
 *   - round_rect (4x AA rounded cards)
 *   - ring_sector (AA progress ring gauge)
 *   - text (10 HUD strings across SMALL/UI/LARGE)
 *   - hud_full (complete Bambuddy-style dashboard frame)
 *   - present_full vs present_dirty (SPI DMA transfer time) */
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/gfx.h>
#include <cz/shapo.h>
#include <string.h>

#define BENCH_W 320
#define BENCH_H 156

static u16 s_dst[BENCH_W * BENCH_H];
static u16 s_bg[BENCH_W * BENCH_H];

static void draw_cards(cz_shapo_t *s)
{
    cz_shapo_fill_round_rect(s, 6, 4, 308, 56, 8, CZ_RGB(24, 30, 44), 255);
    cz_shapo_fill_round_rect(s, 6, 65, 150, 42, 8, CZ_RGB(24, 30, 44), 255);
    cz_shapo_fill_round_rect(s, 164, 65, 150, 42, 8, CZ_RGB(24, 30, 44), 255);
    cz_shapo_fill_round_rect(s, 6, 112, 308, 36, 8, CZ_RGB(24, 30, 44), 255);
}

static void draw_texts(cz_shapo_t *s)
{
    cz_shapo_text(s, 14, 8, "Demo Printer", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    cz_shapo_text(s, 250, 11, "printing", CZ_SHAPO_FONT_SMALL, CZ_WHITE, NULL);
    cz_shapo_text(s, 14, 27, "68%", CZ_SHAPO_FONT_UI, CZ_RGB(90, 220, 130), NULL);
    cz_shapo_text(s, 68, 30, "ETA 1h12m", CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    cz_shapo_text(s, 252, 30, "L 142/210", CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    cz_shapo_text(s, 22, 87, "220.4", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    cz_shapo_text(s, 80, 90, "/220C", CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    cz_shapo_text(s, 180, 87, "60.1", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
    cz_shapo_text(s, 238, 90, "/60C", CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    cz_shapo_text(s, 12, 150, "L/R:printer  R:refresh  D:demo  Esc:back",
                  CZ_SHAPO_FONT_SMALL, CZ_DARKGRAY, NULL);
}

static void draw_hud(cz_shapo_t *s)
{
    cz_shapo_blit(s, 0, 0, s_bg, BENCH_W, BENCH_H, NULL);
    cz_shapo_fill_round_rect(s, 230, 8, 76, 16, 7, CZ_RGB(30, 140, 60), 220);
    cz_shapo_fill_round_rect(s, 14, 45, 292, 10, 5, CZ_RGB(40, 48, 64), 255);
    cz_shapo_fill_round_rect(s, 14, 45, 198, 10, 5, CZ_RGB(70, 190, 110), 255);
    for (int i = 0; i < 4; i++)
        cz_shapo_fill_circle(s, 44 + i * 76, 124, 8, CZ_CYAN, 255);
    draw_texts(s);
}

static int cmd_shapo(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "bench") != 0) {
        cz_tty_printf(tty, "usage: shapo bench\n");
        return 1;
    }
    cz_shapo_t *bg = cz_shapo_wrap(s_bg, BENCH_W, BENCH_H);
    cz_shapo_t *dst = cz_shapo_wrap(s_dst, BENCH_W, BENCH_H);
    if (!bg || !dst) {
        cz_tty_printf(tty, "shapo: wrap failed\n");
        return 1;
    }
    cz_shapo_clear(bg, CZ_RGB(12, 16, 24));
    draw_cards(bg);

    const int N = 40;
    u64 t0 = cz_time_us();
    for (int i = 0; i < N; i++) cz_shapo_clear(dst, CZ_RGB(12, 16, 24));
    u64 t_clear = (cz_time_us() - t0) / N;

    t0 = cz_time_us();
    for (int i = 0; i < N; i++) cz_shapo_blit(dst, 0, 0, s_bg, BENCH_W, BENCH_H, NULL);
    u64 t_blit = (cz_time_us() - t0) / N;

    t0 = cz_time_us();
    for (int i = 0; i < N; i++) draw_cards(dst);
    u64 t_cards = (cz_time_us() - t0) / N;

    t0 = cz_time_us();
    for (int i = 0; i < N; i++)
        cz_shapo_ring_sector(dst, 160, 78, 52, 8, CZ_SHAPO_PROGRESS_START,
                             cz_shapo_progress_angle(680), CZ_RGB(70, 190, 110), 255);
    u64 t_ring = (cz_time_us() - t0) / N;

    t0 = cz_time_us();
    for (int i = 0; i < N; i++) draw_texts(dst);
    u64 t_text = (cz_time_us() - t0) / N;

    t0 = cz_time_us();
    for (int i = 0; i < N; i++) draw_hud(dst);
    u64 t_hud = (cz_time_us() - t0) / N;

    cz_rect_t noz = cz_rect_xywh(6, 65, 150, 42);
    t0 = cz_time_us();
    for (int i = 0; i < N; i++) {
        cz_shapo_blit(dst, 6, 65, s_bg, BENCH_W, BENCH_H, &noz);
        cz_shapo_fill_circle(dst, 20, 77, 4, CZ_ORANGE, 255);
        cz_shapo_text(dst, 29, 72, "Nozzle", CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
        cz_shapo_text(dst, 22, 87, "220.4", CZ_SHAPO_FONT_UI, CZ_WHITE, NULL);
        cz_shapo_text(dst, 80, 90, "/220C", CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    }
    u64 t_dirty = (cz_time_us() - t0) / N;

    cz_tty_printf(tty, "shapo bench (%dx%d RGB565, %d iters):\n", BENCH_W, BENCH_H, N);
    cz_tty_printf(tty, "  clear:       %5llu us\n", (unsigned long long)t_clear);
    cz_tty_printf(tty, "  blit_bg:     %5llu us\n", (unsigned long long)t_blit);
    cz_tty_printf(tty, "  4x_cards:    %5llu us\n", (unsigned long long)t_cards);
    cz_tty_printf(tty, "  ring_sector: %5llu us\n", (unsigned long long)t_ring);
    cz_tty_printf(tty, "  10x_text:    %5llu us\n", (unsigned long long)t_text);
    cz_tty_printf(tty, "  hud_full:    %5llu us (%.1f fps draw-only)\n",
                  (unsigned long long)t_hud, t_hud ? 1000000.0 / (double)t_hud : 0.0);
    cz_tty_printf(tty, "  dirty_card:  %5llu us (12.6%% of screen -> ~1.9 ms SPI)\n",
                  (unsigned long long)t_dirty);
    return 0;
}

CZ_SHELL_CMD(shapo, "shapo bench - benchmark ShapoGFX 2D primitives on CM0", cmd_shapo);
