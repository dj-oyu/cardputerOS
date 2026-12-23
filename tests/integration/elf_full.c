/* ELF app for test_elf.py `elf_window_full`: cz_ui_set_reflow, cz_ui_set_window_full and
 * cz_ui_set_lcd_view.  Its screen: a red frame along the edges, a green box at the top left. */
#include <cz/elfapp.h>
#include <cz/gfx.h>
#include <cz/ui.h>
#include <stdio.h>
#include "appkit.h"

static void draw(void)
{
    const cz_gfx_t *g = cz_gfx();
    int y = cz_ui_app_y();
    cz_gfx_clear(CZ_BLACK);
    cz_gfx_rect(0, y, g->width, g->height - y, CZ_RGB(255, 0, 0));
    cz_gfx_fill_rect(10, y + 10, 40, 40, CZ_RGB(0, 255, 0));
    cz_gfx_present();
    printf("full: %dx%d\n", g->width, g->height);
}

static void app(void *arg)
{
    bool full = false, flow = false;
    cz_ui_set_fullscreen(true);
    draw();
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            break;
        if (type == CZ_UI_EV_REDRAW)
            draw();
        if (!ak_key_down(&ev))
            continue;
        if (ak_key_is_back(&ev.key))
            break;
        if (ev.key.ch == 'm') {
            bool was = cz_ui_set_window_full(full = !full);
            printf("full: window %d was %d\n", full, was);
            draw();
        }
        if (ev.key.ch == 'r') {
            bool was = cz_ui_set_reflow(flow = !flow);
            printf("full: reflow %d was %d\n", flow, was);
            draw();
        }
        if (ev.key.ch == 'v')
            cz_ui_set_lcd_view(1 << 20, 1 << 20);
    }
}
CZ_ELF_APP("full", .title = "Full", .main = app);
