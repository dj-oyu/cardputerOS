/* Optional front end. Only the foreground app owns drawing and input. */
#ifdef CZ_ZCODE
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/kernel.h>
#include <string.h>

extern void cz_zcode_run(void);
static void editor_main(void *arg) { cz_zcode_run(); }

CZ_APP(zcode, .title = "zcode", .glyph = 'Z', .color = CZ_RGB(25, 119, 182),
       .main = editor_main, .order = 35,
       .flags = CZ_APP_F_FULLSCREEN | CZ_APP_F_TEXT_INPUT);

void cz_zcode_panic(void) { cz_panic("zcode"); }

extern void cz_zcode_write(void *request);

static void save_worker(void *request)
{
    cz_zcode_write(request);
    /* HOME may already have switched to another application. The result
     * stays with the draft, so no event is needed until zcode resumes. */
    if (cz_ui_foreground() == &__cz_app_zcode) cz_ui_request_redraw();
}

int cz_zcode_submit(void *request)
{
    return cz_thread_create("zcode-save", save_worker, request, 0, CZ_PRIO_NORMAL) ? 0 : -1;
}

int cz_zcode_text(int x, int y, const char *p, size_t n, u16 fg, u16 bg, int tiny)
{
    return cz_gfx_text_n(x, y, p, n, tiny ? &cz_font_6x8 : &cz_font_8x16, fg, bg);
}

/* Positive values are Unicode scalars. Negative values are editor actions. */
int cz_zcode_wait(u8 *shift)
{
    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT) return -1;
        if (type == CZ_UI_EV_REDRAW) return -2;
        if (!cz_ui_key_down(&ev)) continue;
        cz_key_event_t k = ev.key;
        *shift = !!(k.mods & CZ_MOD_SHIFT);
        if ((k.mods & CZ_MOD_ALT) && k.action == CZ_KEY_PRESSED) {
            if (k.code == CZ_KEY_B) return -21;
            if (k.code == CZ_KEY_I) return -22;
        }
        if (k.mods & CZ_MOD_CTRL) {
            if (k.action == CZ_KEY_REPEAT) continue;
            switch (k.code) {
            case CZ_KEY_V: return *shift ? -3 : -20;
            case CZ_KEY_A: return -17;
            case CZ_KEY_X: return -18;
            case CZ_KEY_C: return -19;
            case CZ_KEY_ENTER: return -4;
            case CZ_KEY_Z: return k.mods & CZ_MOD_SHIFT ? -6 : -5;
            case CZ_KEY_Y: return -6;
            case CZ_KEY_S: return *shift ? -23 : -7;
            case CZ_KEY_N: return -24;
            case CZ_KEY_O: return -25;
            case CZ_KEY_F: return -26;
            case CZ_KEY_G: return -27;
            case CZ_KEY_J: return -28;
            default: break;
            }
            continue;
        }
        switch (k.code) {
        case CZ_KEY_ESC: if (k.action == CZ_KEY_PRESSED) return -8; break;
        case CZ_KEY_UP: return -9;
        case CZ_KEY_DOWN: return -10;
        case CZ_KEY_LEFT: return -11;
        case CZ_KEY_RIGHT: return -12;
        case CZ_KEY_HOME: return -13;
        case CZ_KEY_END: return -14;
        case CZ_KEY_BACKSPACE: return -15;
        case CZ_KEY_DELETE: return -16;
        case CZ_KEY_ENTER: return '\n';
        default: if (k.ch >= 32 && !(k.mods & CZ_MOD_ALT)) return (int)k.ch;
        }
    }
}
#endif
