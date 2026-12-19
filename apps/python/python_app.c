/* Python app: the MicroPython REPL (`python` command, lib/python) on the
 * on-screen VT100 terminal, started from the launcher.
 *
 * Same structure as the Terminal app: a worker thread runs `cd /sd; python`
 * on the terminal's tty, this app thread turns key events into terminal
 * input.  Ctrl+D / exit() in Python returns to the launcher; HOME (Fn+Esc)
 * closes the tty, which ends the Python session (KeyboardInterrupt, then
 * EOF) and its heap is freed.  If `python` fails (e.g. it is already running
 * in another session) the message stays on screen until a key is pressed.
 * Settings: term.cursor_blink, term.fullscreen (as the Terminal app).     */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/tty.h>
#include <cz/term_vt.h>
#include <cz/services.h>
#include <stdlib.h>

#define TAG "pyapp"

typedef struct {
    cz_term_t   *term;
    cz_tty_t    *tty;
    cz_thread_t *thread;
    volatile bool done;
    int          refs;          /* app thread + worker thread */
} session_t;

static void session_put(session_t *s)
{
    if (--s->refs > 0)
        return;
    cz_term_destroy(s->term);
    free(s);
}

static void python_thread(void *arg)
{
    session_t *s = arg;
    int rc = cz_shell_exec(s->tty, "cd /sd; python");
    if (rc != 0 && rc != 130) {
        /* keep the error readable; returns at once if the tty was closed */
        cz_tty_printf(s->tty, "\n[python exited with status %d - press any key]", rc);
        cz_tty_getc(s->tty, -1);
    }
    s->done = true;
    if (s->refs > 1)
        cz_ui_request_redraw();     /* wake the app loop */
    session_put(s);
}

static void python_main(void *arg)
{
    (void)arg;
    bool fullscreen = cz_setting_get_int("term.fullscreen", 0);
    bool blink = cz_setting_get_int("term.cursor_blink", 0);
    if (fullscreen)
        cz_ui_set_fullscreen(true);
    cz_ui_set_title("Python");
    int y = fullscreen ? 0 : CZ_UI_APP_Y;
    session_t *s = calloc(1, sizeof(*s));
    if (s)
        s->term = cz_term_create(0, y, CZ_LCD_WIDTH, CZ_LCD_HEIGHT - y);
    if (!s || !s->term) {
        free(s);
        cz_ui_message("Python", "Not enough memory");
        return;
    }
    s->tty = cz_term_tty(s->term);
    s->refs = 2;
    cz_term_set_cursor_blink(s->term, blink);
    cz_term_invalidate(s->term);
    cz_term_render(s->term);
    /* the interpreter runs in its own thread (python.stack_kb); this one only waits */
    s->thread = cz_thread_create("py-app", python_thread, s, 32 * 1024, CZ_PRIO_NORMAL);
    if (!s->thread) {
        s->refs = 1;
        session_put(s);
        cz_ui_message("Python", "Cannot start Python");
        return;
    }
    if (blink)
        cz_ui_set_tick(500);

    for (;;) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (s->done || type == CZ_UI_EV_QUIT)
            break;
        switch (type) {
        case CZ_UI_EV_KEY: {
            char out[8];
            int n = cz_term_handle_key(s->term, &ev.key, out);
            if (n > 0)
                cz_term_input(s->term, out, n);
            break;
        }
        case CZ_UI_EV_TICK:
            cz_term_blink_tick(s->term);
            break;
        case CZ_UI_EV_REDRAW:
            cz_term_invalidate(s->term);
            cz_term_render(s->term);
            break;
        default:
            break;
        }
    }

    cz_ui_set_tick(0);
    cz_term_set_active(s->term, false);   /* never draw over the next app */
    cz_term_tty_close(s->term);           /* Python sees the tty close and ends */
    for (int i = 0; i < 100 && !s->done; i++)
        cz_sleep_ms(10);
    if (s->done)
        cz_thread_join(s->thread);
    else
        CZ_LOGW(TAG, "python still ending; it cleans up when it is done");
    if (fullscreen)
        cz_ui_set_fullscreen(false);
    session_put(s);
}

CZ_APP(python, .title = "Python", .glyph = 'P', .color = CZ_RGB(0x30, 0x62, 0x98),
       .main = python_main, .order = 25, .flags = CZ_APP_F_RAW_HOME | CZ_APP_F_TEXT_INPUT);
