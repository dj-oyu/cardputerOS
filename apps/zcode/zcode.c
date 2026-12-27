/* Optional front end. Only the foreground app owns drawing and input. */
#ifdef CZ_ZCODE
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <string.h>

extern void cz_zcode_run(const char *path, bool from_zclaw);
#ifdef CZ_ZCLAW
#include <cz/zclaw.h>
/* The launch argument survives the caller's UI thread. Its identity tags
 * this invocation only, including Ctrl+O without a selected file. */
static char zclaw_path[CZ_PATH_MAX];
int cz_zcode_from_zclaw(const char *path)
{
    strlcpy(zclaw_path, path, sizeof zclaw_path);
    return cz_app_launch("zcode", zclaw_path);
}
#endif
static void editor_main(void *arg)
{
#ifdef CZ_ZCLAW
    if (arg == zclaw_path) {
        cz_zcode_run(*zclaw_path ? zclaw_path : NULL, true);
        return;
    }
#endif
    cz_zcode_run(arg, false);
}

void cz_zcode_back(bool from_zclaw)
{
    if (from_zclaw && cz_app_launch("zclaw", NULL))
        cz_ui_toast("ZClawを開けません", 1200);
    /* Normal app exit falls back to the launcher. */
}

CZ_APP(zcode, .title = "zcode", .glyph = 'Z', .color = CZ_RGB(25, 119, 182),
       .main = editor_main, .order = 35,
       .flags = CZ_APP_F_FULLSCREEN | CZ_APP_F_TEXT_INPUT);

void cz_zcode_panic(void) { cz_panic("zcode"); }

#ifdef CZ_ZCLAW
#include <stdio.h>
int cz_zcode_generated(const char *tree, const char *name, bool jsx)
{
    // Launch is asynchronous. The editor copies this before yielding.
    static char path[64];
    if (cz_ui_foreground() == &__cz_app_zcode) return -1;
    const char *allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    if (!*tree || !*name || strlen(tree) > 16 || strlen(name) > 16 ||
        strspn(tree, allowed) != strlen(tree) || strspn(name, allowed) != strlen(name)) return -1;
    snprintf(path, sizeof(path), "/wt/%s/%s.js%s", tree, name, jsx ? "x" : "");
    return cz_app_launch("zcode", path);
}
#endif

#ifdef CZ_OXIDE_SHELL
extern void cz_zcode_check(void *request);
static cz_sem_t wake;
static void *pending;
static bool alive, closing, working;

static void check_worker(void *unused)
{
    for (;;) {
        if (cz_sem_wait(&wake, 60000) || (closing && !pending)) break;
        if (!pending) continue;
        void *request = pending;
        pending = NULL;
        working = true;
#ifdef CZ_OXIDE_CZC
        bool measured = cz_heap_window_begin();
        u64 start = cz_time_us();
#endif
        cz_zcode_check(request);
#ifdef CZ_OXIDE_CZC
        u64 elapsed = cz_time_us()-start;
        size_t peak = measured ? cz_heap_window_end() : 0;
        CZ_LOGI("zcode","Query us=%lu heap=%lu measured=%d",elapsed,peak,measured);
#endif
        working = false;
        CZ_LOGI("zcode", "TypeScript check complete");
        if (cz_ui_foreground() == &__cz_app_zcode) cz_ui_request_redraw();
    }
    alive = closing = false;
}

void cz_zcode_check_close(void)
{
    if (!alive || closing) return;
    closing = true;
    cz_sem_post(&wake);
}

int cz_zcode_check_async(void *request)
{
    if (working || pending || closing) return -1;
    if (!alive) {
        cz_sem_init(&wake, 0);
        if (!cz_thread_create("zcode-ts", check_worker, NULL, 2u << 20, CZ_PRIO_NORMAL))
            return -1;
        alive = true;
    }
    pending = request;
    cz_sem_post(&wake);
    return 0;
}
#endif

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

/* Native 1-bit cells. The layout only submits complete rows. */
int cz_zcode_bitmap(u32 cp, int x, int y, u16 fg, int paint)
{
    const cz_font_t *font = &cz_font_6x8;
    if (cp > 0xff && !cz_font_has(font, cp) && &cz_font_ja12)
        font = &cz_font_ja12;
    if (paint)
        cz_gfx_glyph(x, y + (13 - font->height) / 2, cp, font, fg, fg);
    return font->width;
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
#ifdef CZ_OXIDE_SHELL
        if (k.code == CZ_KEY_F8) return *shift ? -36 : -35;
#endif
        if (k.code == CZ_KEY_F5 && k.action == CZ_KEY_PRESSED) return -37;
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
            case CZ_KEY_M: return -40;
#ifdef CZ_ZCLAW
            case CZ_KEY_L: return -39;
#endif
#ifdef CZ_CZGITFS
            case CZ_KEY_K: return -38;
#endif
            case CZ_KEY_F: return -26;
            case CZ_KEY_G: return -27;
            case CZ_KEY_J: return -28;
            case CZ_KEY_E: return -29;
            case CZ_KEY_H: return -30;
            case CZ_KEY_SPACE: return -34;
#ifdef CZ_OXIDE_SHELL
            case CZ_KEY_D: return -31;
            case CZ_KEY_R: return -32;
            case CZ_KEY_T: return -33;
#endif
            default: break;
            }
            continue;
        }
        switch (k.code) {
        case CZ_KEY_HENKAN: if (k.action == CZ_KEY_PRESSED) return -28; break;
        case CZ_KEY_MENU: if (k.action == CZ_KEY_PRESSED) return -40; break;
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
