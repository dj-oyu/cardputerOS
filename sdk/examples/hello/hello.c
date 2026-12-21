/* Hello: the example ELF app.  tools/build.py builds it (module.json
 * "elfapp") into build/<v>/elfapps/hello.elf and tools/mkimage.py puts it
 * in /sd/apps; the launcher lists it like a built-in app.  Apart from the
 * CZ_ELF_APP line at the end it is an ordinary app: the same headers, the
 * same event loop, the appkit for the look (docs/modules/elf.md).
 *
 * The arrows (or the mouse) move a dot, Space changes its colour, Enter
 * opens a dialog, Esc goes back. */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/elfapp.h>
#include <stdio.h>
#include <string.h>
#include "appkit.h"

#define FIELD_X 8
#define FIELD_Y (CZ_UI_APP_Y + 60)
#define FIELD_W (CZ_LCD_WIDTH - 16)
#define FIELD_H (AK_FOOTER_Y - FIELD_Y - 4)
#define DOT     10
#define STEP    6

/* globals start at zero every time: the app is loaded afresh for each start */
static struct {
    int  x, y, colour, keys;
    u64  start_ms;
    char last[16];
} st;

static const cz_theme_t *T(void) { return cz_theme(); }

static void draw_info(void)
{
    const cz_theme_t *t = T();
    char l[80];
    cz_gfx_fill_rect(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, FIELD_Y - CZ_UI_APP_Y, t->bg);
    cz_gfx_text_center(CZ_UI_APP_Y + 6, "Hello from the SD card!", &cz_font_8x16, t->fg, t->bg);
    snprintf(l, sizeof l, "/sd/apps/hello.elf, loaded at %p", (void *)&st);
    cz_gfx_text_center(CZ_UI_APP_Y + 26, l, &cz_font_6x8, t->dim, t->bg);
    snprintf(l, sizeof l, "running %u s, %d key%s%s%s", (unsigned)((cz_time_ms() - st.start_ms) / 1000), st.keys,
             st.keys == 1 ? "" : "s", st.last[0] ? ", last " : "", st.last);
    cz_gfx_text_center(CZ_UI_APP_Y + 38, l, &cz_font_6x8, t->dim, t->bg);
}

static void draw_field(void)
{
    const cz_theme_t *t = T();
    cz_gfx_fill_rect(FIELD_X - 2, FIELD_Y - 2, FIELD_W + 4, FIELD_H + 4, t->bg);
    cz_gfx_round_rect(FIELD_X, FIELD_Y, FIELD_W, FIELD_H, 6, t->panel, true);
    cz_color_t c = cz_theme_accent(st.colour % cz_theme_accent_count());
    cz_gfx_circle(FIELD_X + st.x + DOT / 2, FIELD_Y + st.y + DOT / 2, DOT / 2, c, true);
}

static void draw_all(void)
{
    cz_gfx_clear(T()->bg);
    draw_info();
    draw_field();
    ak_draw_footer("Arrows move  Space colour  Enter hello  Esc back");
    cz_gfx_present();
}

static void move(int dx, int dy)
{
    st.x = CZ_CLAMP(st.x + dx, 0, FIELD_W - DOT);
    st.y = CZ_CLAMP(st.y + dy, 0, FIELD_H - DOT);
}

static void key_name(const cz_key_event_t *k, char *out, size_t n)
{
    switch (k->code) {
    case CZ_KEY_UP: snprintf(out, n, "Up"); break;
    case CZ_KEY_DOWN: snprintf(out, n, "Down"); break;
    case CZ_KEY_LEFT: snprintf(out, n, "Left"); break;
    case CZ_KEY_RIGHT: snprintf(out, n, "Right"); break;
    case CZ_KEY_ENTER: snprintf(out, n, "Enter"); break;
    case CZ_KEY_SPACE: snprintf(out, n, "Space"); break;
    default:
        if (k->ch > ' ' && k->ch < 127)
            snprintf(out, n, "'%c'", (char)k->ch);
        else
            snprintf(out, n, "#%d", k->code);
    }
}

static void hello_main(void *arg)
{
    (void)arg;
    st.start_ms = cz_time_ms();
    st.x = (FIELD_W - DOT) / 2;
    st.y = (FIELD_H - DOT) / 2;
    cz_ui_set_title("Hello");
    cz_ui_set_pointer(true);
    cz_ui_set_tick(1000);                       /* the running time */
    draw_all();
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            break;
        if (type == CZ_UI_EV_REDRAW) {
            draw_all();
            continue;
        }
        if (type == CZ_UI_EV_TICK) {
            draw_info();
            cz_gfx_present();
            continue;
        }
        if (type == CZ_UI_EV_POINTER) {
            if (ev.ptr.pressed && ev.ptr.x >= FIELD_X && ev.ptr.x < FIELD_X + FIELD_W && ev.ptr.y >= FIELD_Y &&
                ev.ptr.y < FIELD_Y + FIELD_H) {
                st.x = st.y = 0;
                move(ev.ptr.x - FIELD_X - DOT / 2, ev.ptr.y - FIELD_Y - DOT / 2);
                draw_field();
                cz_gfx_present();
            }
            continue;
        }
        if (!ak_key_down(&ev))
            continue;
        const cz_key_event_t *k = &ev.key;
        if (ak_key_is_back(k))
            break;
        st.keys++;
        key_name(k, st.last, sizeof st.last);
        switch (k->code) {
        case CZ_KEY_UP: move(0, -STEP); break;
        case CZ_KEY_DOWN: move(0, STEP); break;
        case CZ_KEY_LEFT: move(-STEP, 0); break;
        case CZ_KEY_RIGHT: move(STEP, 0); break;
        case CZ_KEY_SPACE: st.colour++; break;
        case CZ_KEY_ENTER:
            ak_message("Hello", "This dialog comes from the kernel's appkit, called by an app that was "
                                "loaded from the SD card a moment ago.");
            draw_all();
            continue;
        default: break;
        }
        draw_info();
        draw_field();
        cz_gfx_present();
    }
    cz_ui_set_tick(0);                          /* nothing of ours may run after main() */
}

CZ_ELF_APP("hello", .title = "Hello", .glyph = 'H', .color = CZ_RGB(255, 120, 60), .main = hello_main);

/* Launcher icon: 32x32 RGB565, 0xF81F = transparent.  Drawn white on the
 * tile colour like the built-in icons; one row per line, 1 = white. */
#define TR 0xF81F
#define B(r, i) ((((r) >> (31 - (i))) & 1u) ? 0xFFFF : TR)
#define ROW(r) B(r, 0), B(r, 1), B(r, 2), B(r, 3), B(r, 4), B(r, 5), B(r, 6), B(r, 7), B(r, 8), B(r, 9), \
    B(r, 10), B(r, 11), B(r, 12), B(r, 13), B(r, 14), B(r, 15), B(r, 16), B(r, 17), B(r, 18), B(r, 19), \
    B(r, 20), B(r, 21), B(r, 22), B(r, 23), B(r, 24), B(r, 25), B(r, 26), B(r, 27), B(r, 28), B(r, 29), \
    B(r, 30), B(r, 31)
CZ_ELF_APP_ICON = {
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000111111111111111111111100000),
    ROW(0b00001111111111111111111111110000),
    ROW(0b00011111111111111111111111111000),
    ROW(0b00111111111111111111111111111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111100011110001111111111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111100000000001100011111100),
    ROW(0b00111111100000000001100011111100),
    ROW(0b00111111100000000001100011111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111100011110001100011111100),
    ROW(0b00111111111111111111111111111100),
    ROW(0b00011111111111111111111111111000),
    ROW(0b00001111111111111111111111110000),
    ROW(0b00000111111111111111111111100000),
    ROW(0b00000000111111100000000000000000),
    ROW(0b00000000011111000000000000000000),
    ROW(0b00000000001110000000000000000000),
    ROW(0b00000000000100000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000),
    ROW(0b00000000000000000000000000000000)
};
