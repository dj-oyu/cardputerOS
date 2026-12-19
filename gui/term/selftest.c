/* Terminal self test (build with -D CZ_SELFTEST_TERM): without the UI
 * manager, runs a full-screen terminal with the local shell directly on the
 * input HAL, so the emulator can drive it (czrun `type`, `key`, `shot`).
 * Also feeds a few escape-sequence demos on request (shell-less keys):
 *   F1 = colour/attribute demo, F2 = box drawing demo.                    */
#ifdef CZ_SELFTEST_TERM
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/gfx.h>
#include <cz/board.h>
#include <cz/tty.h>
#include <cz/term_vt.h>
#include <string.h>
#include <stdio.h>

static cz_term_t *st_term;

static void demo_colors(cz_term_t *t)
{
    char b[160];
    static const char sgr[] = "\r\n\x1b[1mSGR:\x1b[0m \x1b[1mbold\x1b[0m \x1b[2mdim\x1b[0m \x1b[4munder\x1b[0m "
                    "\x1b[7mrev\x1b[0m \x1b[9mstrike\x1b[0m\r\n";
    cz_term_feed(t, sgr, sizeof sgr - 1);
    for (int i = 0; i < 16; i++) {
        snprintf(b, sizeof b, "\x1b[48;5;%dm  ", i);
        cz_term_feed(t, b, strlen(b));
    }
    cz_term_feed(t, "\x1b[0m\r\n", 6);
    for (int i = 0; i < 16; i++) {
        snprintf(b, sizeof b, "\x1b[%d;%dm%X", i < 8 ? 30 + i : 90 + i - 8, i ? 40 : 47, i);
        cz_term_feed(t, b, strlen(b));
    }
    cz_term_feed(t, "\x1b[0m ", 5);
    for (int i = 0; i < 36; i++) {
        snprintf(b, sizeof b, "\x1b[48;5;%dm ", 16 + i * 6);
        cz_term_feed(t, b, strlen(b));
    }
    cz_term_feed(t, "\x1b[0m\r\n", 6);
    for (int i = 0; i < 53; i++) {
        snprintf(b, sizeof b, "\x1b[48;2;%d;%d;%dm ", i * 255 / 52, 128 - i * 2, 255 - i * 255 / 52);
        cz_term_feed(t, b, strlen(b));
    }
    cz_term_feed(t, "\x1b[0m\r\n", 6);
}

static void demo_boxes(cz_term_t *t)
{
    static const char s[] =
        "\r\n┌──┬──┐ ╔══╦══╗ ┏━━┳━━┓ ╭──╮ ▁▂▃▄▅▆▇█ ⣿⠋⠙⠹ ░▒▓\r\n"
        "│ab│cd│ ║ab║cd║ ┃ab┃cd┃ │ok│ café naïve “q” 中文 😀\r\n"
        "└──┴──┘ ╚══╩══╝ ┗━━┻━━┛ ╰──╯ "
        "\x1b(0lqqwqqk x n x mqqvqqj\x1b(B \x1b[30;42m\ue0b0\x1b[0m\x1b[32m\ue0b0\x1b[0m ±°·£\r\n";
    cz_term_feed(t, s, sizeof s - 1);
}

static void st_shell(void *arg)
{
    cz_shell_run(cz_term_tty(arg));
    cz_printk("term selftest: shell exited\n");
}

static void st_main(void *arg)
{
    (void)arg;
    cz_gfx_clear(CZ_BLACK);
    cz_gfx_present();
    st_term = cz_term_create(0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT);
    if (!st_term) {
        cz_printk("term selftest: create failed\n");
        return;
    }
    int c, r;
    cz_term_size(st_term, &c, &r);
    cz_printk("term selftest: %dx%d ready\n", c, r);
    cz_term_render(st_term);
    cz_thread_create("st-shell", st_shell, st_term, 64 * 1024, CZ_PRIO_NORMAL);
    for (;;) {
        cz_key_event_t ev;
        if (cz_input_get(&ev, -1) <= 0)
            continue;
        if (ev.action == CZ_KEY_RELEASED)
            continue;
        if (ev.code == CZ_KEY_F1) {
            demo_colors(st_term);
            cz_term_request_render(st_term);
            continue;
        }
        if (ev.code == CZ_KEY_F2) {
            demo_boxes(st_term);
            cz_term_request_render(st_term);
            continue;
        }
        char out[8];
        int n = cz_term_handle_key(st_term, &ev, out);
        if (n > 0)
            cz_term_input(st_term, out, n);
    }
}

static int term_selftest_init(void)
{
    cz_thread_create("term-st", st_main, NULL, 16 * 1024, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(term_selftest_init, CZ_INIT_APP);
#endif
