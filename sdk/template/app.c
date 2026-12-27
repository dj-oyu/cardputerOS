/* My App: a CardputerOS app, made from the SDK's template.
 *
 *   make        builds myapp.elf
 *   make run    copies it to /sd/apps on the device and starts it
 *
 * The API is that of the built-in apps: include/cz/ (gfx.h draws, ui.h is the app's event loop, keys.h)
 * and include/appkit.h (footers, dialogs, lists, as the built-in apps draw them). The rules for
 * apps loaded from the card are in the SDK's README.md. */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/elfapp.h>
#include <stdio.h>
#include "appkit.h"

#define TITLE "My App"

static int count;               /* globals start afresh each time the app starts */

static void draw(void)
{
    const cz_theme_t *t = cz_theme();
    char line[48];
    cz_gfx_clear(t->bg);
    cz_gfx_text_center(CZ_UI_APP_Y + 34, TITLE, &cz_font_8x16, t->fg, t->bg);
    snprintf(line, sizeof line, "Enter pressed %d time%s", count, count == 1 ? "" : "s");
    cz_gfx_text_center(CZ_UI_APP_Y + 62, line, &cz_font_6x8, t->dim, t->bg);
    ak_draw_footer("Enter count  Esc back");
    cz_gfx_present();
}

static void app_main(void *arg)
{
    (void)arg;
    draw();
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);        /* sleeps until there is something to do */
        if (type == CZ_UI_EV_QUIT)
            return;
        if (type == CZ_UI_EV_REDRAW) {
            draw();
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        if (ak_key_is_back(&ev.key))
            return;                                 /* back to the launcher; the app is unloaded */
        if (ev.key.code == CZ_KEY_ENTER) {
            count++;
            draw();
        }
    }
}

/* The launcher's entry: the id (also the file's name and `app myapp`), the tile and main().  For the network, the
 * user's files, the microphone, the camera or the clipboard add e.g. .perms = CZ_PERM_NET | CZ_PERM_FILES_READ */
CZ_ELF_APP("myapp", .title = TITLE, .glyph = 'M', .main = app_main);
