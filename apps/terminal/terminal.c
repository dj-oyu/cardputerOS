/* Terminal app: a local CardputerOS shell on the on-screen VT100 terminal.
 *
 * The shell (cz_shell_run) runs in its own thread on the terminal's tty;
 * this app thread turns UI key events into terminal input bytes.  HOME quits
 * (the tty is closed, the shell sees EOF and ends its background jobs);
 * `exit` in the shell quits too.  Copy and paste: gui/term/copy.c.
 * Settings: term.cursor_blink (0/1, default 0 = steady, saves battery),
 *           term.fullscreen (0/1, default 0: keep the status bar),
 *           term.reflow (0/1, default 1: a larger desktop window has more
 *           columns and rows; 0: larger text).                            */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/tty.h>
#include <cz/term_vt.h>
#include <cz/services.h>
#include <stdlib.h>

#define TAG "terminal"

typedef struct {
    cz_term_t   *term;
    cz_tty_t    *tty;
    cz_thread_t *thread;
    volatile bool shell_done;
    int          refs;          /* app thread + shell thread */
} session_t;

static void session_put(session_t *s)
{
    if (--s->refs > 0)
        return;
    cz_term_destroy(s->term);
    free(s);
}

static void shell_thread(void *arg)
{
    session_t *s = arg;
    cz_shell_run(s->tty);
    s->shell_done = true;
    /* wake the app loop (no-op if we are no longer in the foreground) */
    if (s->refs > 1)
        cz_ui_request_redraw();
    session_put(s);
}

/* the screen may be a desktop window of any size (cz_ui_set_reflow) */
static void fit(session_t *s, int y)
{
    int r = cz_term_resize(s->term, 0, y, cz_gfx()->width, cz_gfx()->height - y);
    if (r < 0)
        CZ_LOGW(TAG, "cannot resize the terminal: %d", r);
}

static void terminal_main(void *arg)
{
    (void)arg;
    bool fullscreen = cz_setting_get_int("term.fullscreen", 0);
    bool blink = cz_setting_get_int("term.cursor_blink", 0);
    if (fullscreen)
        cz_ui_set_fullscreen(true);
    cz_ui_set_title("Terminal");
    int y = fullscreen ? 0 : CZ_UI_APP_Y;
    cz_ui_set_reflow(cz_setting_get_int("term.reflow", 1) != 0);
    session_t *s = calloc(1, sizeof(*s));
    if (s)
        s->term = cz_term_create_text(0, y, cz_gfx()->width, cz_gfx()->height - y);
    if (!s || !s->term) {
        free(s);
        cz_ui_message("Terminal", "Not enough memory");
        return;
    }
    s->tty = cz_term_tty(s->term);
    s->refs = 2;
    cz_term_set_cursor_blink(s->term, blink);
    cz_term_invalidate(s->term);
    cz_term_render(s->term);
    s->thread = cz_thread_create("term-sh", shell_thread, s, 64 * 1024, CZ_PRIO_NORMAL);
    if (!s->thread) {
        s->refs = 1;
        session_put(s);
        cz_ui_message("Terminal", "Cannot start the shell");
        return;
    }
    if (blink)
        cz_ui_set_tick(500);
    cz_ui_set_pointer(true);

    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (s->shell_done || type == CZ_UI_EV_QUIT)
            break;
        switch (type) {
        case CZ_UI_EV_KEY: {
            char out[CZ_TERM_TEXT_CAP];
            int n = cz_term_text_key(s->term, &ev.key, out);
            if (n > 0)
                cz_term_input(s->term, out, n);
            break;
        }
        case CZ_UI_EV_POINTER:
            cz_term_pointer(s->term, ev.ptr.x, ev.ptr.y, ev.ptr.buttons, ev.ptr.pressed, ev.ptr.released,
                            ev.ptr.clicks, ev.ptr.wheel);
            break;
        case CZ_UI_EV_TICK:
            cz_term_blink_tick(s->term);
            break;
        case CZ_UI_EV_REDRAW:
            fit(s, y);
            cz_term_invalidate(s->term);
            cz_term_render(s->term);
            break;
        default:
            break;
        }
    }

    cz_ui_set_tick(0);
    cz_ui_set_pointer(false);
    cz_term_set_active(s->term, false);   /* never draw over the next app */
    cz_term_tty_close(s->term);           /* shell reads EOF and returns */
    for (int i = 0; i < 50 && !s->shell_done; i++)
        cz_sleep_ms(10);
    if (s->shell_done)
        cz_thread_join(s->thread);
    else
        CZ_LOGW(TAG, "shell still busy; it will clean up when its command ends");
    if (fullscreen)
        cz_ui_set_fullscreen(false);
    session_put(s);
}

CZ_APP(terminal, .title = "Terminal", .glyph = '>', .color = CZ_RGB(0x20, 0x30, 0x28),
       .main = terminal_main, .order = 20, .flags = CZ_APP_F_RAW_HOME | CZ_APP_F_TEXT_INPUT);
