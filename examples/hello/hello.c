/* Hello: the smallest useful user app, to copy from.  Built into hello.app by
 * `tools/buildapp.py -B build/<dir> examples/hello`; nothing here differs from a built-in app.
 * Up / Down count, R resets, Esc leaves.  Shell: hello [TEXT]              */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <stdio.h>

static int count;                       /* kept while the app is not in front */

static void draw(void)
{
    const cz_theme_t *t = cz_theme();
    char line[48];
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H, t->bg);
    cz_gfx_text_center(44, "Hello from the SD card", &cz_font_8x16, t->fg, t->bg);
    snprintf(line, sizeof(line), "Count: %d", count);
    cz_gfx_round_rect(100, 76, 120, 32, 8, t->accent, true);
    cz_gfx_text_center(84, line, &cz_font_8x16, CZ_WHITE, t->accent);
    cz_gfx_text_center(156, "Up/Down count   R reset   Esc back", &cz_font_6x8, t->dim, t->bg);
    cz_gfx_present();
}

static void hello_main(void *arg)
{
    cz_ui_event_t ev;
    draw();
    while (cz_ui_get_event(&ev, -1) != CZ_UI_EV_QUIT) {
        if (cz_ui_key_down(&ev)) {
            if (ev.key.code == CZ_KEY_ESC)
                return;
            if (ev.key.code == CZ_KEY_UP)
                count++;
            else if (ev.key.code == CZ_KEY_DOWN)
                count--;
            else if (ev.key.code == CZ_KEY_R)
                count = 0;
        } else if (ev.type != CZ_UI_EV_REDRAW) {
            continue;
        }
        draw();
    }
}
CZ_APP(hello, .title = "Hello", .main = hello_main, .glyph = 'H', .color = CZ_RGB(52, 199, 89), .order = 50);

static int cmd_hello(cz_tty_t *tty, int argc, char **argv)
{
    cz_tty_printf(tty, "Hello, %s! count=%d\n", argc > 1 ? argv[1] : "world", count);
    return 0;
}
CZ_SHELL_CMD(hello, "hello [NAME] - greeting from a user app", cmd_hello);
