/* The page as a file on the card: Markdown or JPEG.  Key S and `web markdown`, `web jpeg`.  Runs on the app's thread. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include "appkit.h"
#include "load.h"
#include "strips.h"

#define ROWS    512                      /* MAX_ROWS in blood/save.blood */
#define FOLDER  "/sd/web"
#define NO_TEXT (-1000)                  /* beside -CZ_E* and WEB_DOM_LOST */

/* What the shell asks of the app: one thing at a time. */
static struct {
    enum { IDLE, ASKED, RUNNING } state;
    int what;
    char path[CZ_PATH_MAX], err[80];
    cz_sem_t done;
} S;

static int to_file(void *f, const void *p, size_t n)
{
    ssize_t did = cz_write(f, p, n);
    return did < 0 ? (int)did : did != (ssize_t)n ? -CZ_ENOSPC : 0;
}

/* FOLDER/TITLE.EXT, or "TITLE 2.EXT" ... : nothing is written over. */
static int name_for(const char *title, const char *ext, char *out, size_t len)
{
    char name[64];
    size_t n = 0;
    for (const char *p = title; *p && n < sizeof name - 1; p++)
        if (!(n == 0 && (*p == ' ' || *p == '.')))
            name[n++] = (u8)*p < ' ' || *p == 127 || strchr("\\/:*?\"<>|", *p) ? '_' : *p;
    if (n == sizeof name - 1) {                      /* not inside a character */
        while (n && ((u8)name[n - 1] & 0xc0) == 0x80)
            n--;
        if (n && (u8)name[n - 1] >= 0xc0)
            n--;
    }
    while (n && (name[n - 1] == ' ' || name[n - 1] == '.'))
        n--;
    name[n] = 0;
    int rc = cz_mkdir_p(FOLDER);
    cz_stat_t st;
    for (int i = 1; rc >= 0 && i < 1000; i++) {
        char number[8] = "";
        if (i > 1)
            snprintf(number, sizeof number, " %d", i);
        snprintf(out, len, FOLDER "/%s%s.%s", n ? name : "page", number, ext);
        rc = cz_stat(out, &st);
        if (rc == -CZ_ENOENT)
            return 0;
    }
    return rc < 0 ? rc : -CZ_EEXIST;
}

static bool stopped(bool *quit)
{
    cz_ui_event_t ev;
    int type = cz_ui_get_event(&ev, 0);
    if (type == CZ_UI_EV_QUIT)
        *quit = true;
    return *quit || (type == CZ_UI_EV_KEY && ak_key_down(&ev) && ak_key_is_back(&ev.key));
}

static int markdown(cz_file_t *f, bool main_part)
{
    char *text;
    size_t n;
    ak_busy("Saving", "Markdown", -1, 0);
    int rc = web_engine_save(WEB_SAVE_MARKDOWN, main_part, 0, &text, &n);
    if (rc >= 0)
        rc = n ? to_file(f, text, n) : NO_TEXT;
    cz_free(text);
    return rc;
}

/* rows from top on, 0: to the end.  *cut: it is longer than a JPEG can be. */
static int jpeg(cz_file_t *f, u32 top, u32 rows, u32 height, bool *cut, bool *quit)
{
    web_strips_t s;
    bool view = rows > 0;                /* what is shown, not the whole page */
    *cut = !rows && height > WEB_STRIPS_MAX;
    rows = rows ? rows : CZ_MAX(1, CZ_MIN(height, WEB_STRIPS_MAX));
    web_strips_start(&s, to_file, f, ROWS, rows);
    int frame = 0;
    for (u32 at = 0; at < rows; at += ROWS) {
        char *strip;
        size_t n;
        if (rows > ROWS)
            ak_busy("Saving", "JPEG", (int)((u64)at * 100 / rows), frame++);
        if (stopped(quit))
            return -CZ_ECANCELED;
        web_engine_left(view ? web_app_left() : 0);
        int rc = web_engine_save(WEB_SAVE_JPEG, top + at, CZ_MIN(ROWS, rows - at), &strip, &n);
        if (rc >= 0 && web_strips_add(&s, (const u8 *)strip, n) < 0)
            rc = -CZ_EIO;
        cz_free(strip);
        if (rc < 0)
            return rc;
    }
    return web_strips_end(&s);
}

static const char *why(int rc)
{
    return rc == -CZ_ECANCELED ? "Stopped" : rc == WEB_DOM_LOST ? "This page is too much for the browser." :
           rc == NO_TEXT ? "There is no text on this page." : strerror(-rc);
}

/* path "": a name after the title, which is put there. */
static int save(const web_view_t *v, int what, u32 top, char *path, size_t len, bool *quit, char *err, size_t errlen)
{
    bool text = what == WEB_SAVE_TEXT || what == WEB_SAVE_MAIN, cut = false;
    int rc = *path ? 0 : name_for(v->title, text ? "md" : "jpg", path, len);
    cz_file_t *f = NULL;
    if (rc >= 0)
        rc = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    if (rc >= 0) {
        rc = text ? markdown(f, what == WEB_SAVE_MAIN) : jpeg(f, what == WEB_SAVE_VIEW ? top : 0, what == WEB_SAVE_VIEW ? WEB_H : 0, (u32)CZ_MAX(0, v->height), &cut, quit);
        int closed = cz_close(f);
        rc = rc < 0 ? rc : closed;
        if (rc < 0)
            cz_unlink(path);
    }
    snprintf(err, errlen, "%s", rc < 0 ? why(rc) : cut ? "The page is longer than a JPEG can be: its end is missing." : "");
    CZ_LOGI("web", "saved as %s: %d", text ? "Markdown" : "JPEG", rc);       /* no titles in the log */
    return rc;
}

bool web_save_menu(int *what)
{
    static const char *const items[] = { "Markdown: the main text", "Markdown: the whole page", "JPEG: the whole page", "JPEG: what is shown" };
    static const int is[] = { WEB_SAVE_MAIN, WEB_SAVE_TEXT, WEB_SAVE_PAGE, WEB_SAVE_VIEW };
    int i = cz_ui_menu("Save this page", items, CZ_ARRAY_SIZE(items), 0);
    if (i >= 0)
        *what = is[i];
    return i >= 0;
}

void web_save(const web_view_t *v, int what, u32 top, bool *quit)
{
    static char path[CZ_PATH_MAX];
    char err[80], say[CZ_PATH_MAX + 16];
    path[0] = 0;
    int rc = save(v, what, top, path, sizeof path, quit, err, sizeof err);
    if (*quit)
        return;
    if (rc < 0 && rc != -CZ_ECANCELED) {
        ak_message("Not saved", err);
        return;
    }
    snprintf(say, sizeof say, "Saved: %s", path);
    cz_ui_toast(rc < 0 || *err ? err : say, 3000);
}

/* ---- the shell ---- */
int web_save_asked(void) { return S.state == ASKED ? S.what : 0; }

void web_save_answer(const web_view_t *v, u32 top, bool *quit)
{
    if (S.state != ASKED)
        return;
    S.state = RUNNING;
    int rc = -CZ_ENOENT;
    if (v && v->loaded)
        rc = save(v, S.what, top, S.path, sizeof S.path, quit, S.err, sizeof S.err);
    else
        snprintf(S.err, sizeof S.err, "no page is open");
    if (rc < 0)
        S.path[0] = 0;
    cz_sem_post(&S.done);
}

int web_save_shell(cz_tty_t *tty, int argc, char **argv)
{
    bool text = !strcmp(argv[1], "markdown");
    int i = 2;
    int what = text ? WEB_SAVE_TEXT : WEB_SAVE_PAGE;
    if (i < argc && !strcmp(argv[i], text ? "main" : "view"))
        what = text ? WEB_SAVE_MAIN : WEB_SAVE_VIEW, i++;
    if (argc > i + 1)
        return 2;
    const cz_app_t *a = cz_ui_foreground();
    if (!a || strcmp(a->id, "web") || S.state != IDLE) {
        cz_tty_printf(tty, "web: %s\n", S.state != IDLE ? "a page is being saved" : "the Web app is not open");
        return 1;
    }
    S.path[0] = S.err[0] = 0;
    if (i < argc && cz_shell_path(tty, argv[i], S.path, sizeof S.path) < 0) {
        cz_tty_printf(tty, "web: bad path\n");
        return 1;
    }
    cz_sem_init(&S.done, 0);
    S.what = what;
    S.state = ASKED;
    cz_ui_request_tick();
    if (cz_sem_wait(&S.done, 30000) < 0) {           /* loading, or a question is open */
        if (S.state == ASKED) {
            S.state = IDLE;
            cz_tty_printf(tty, "web: the app is busy\n");
            return 1;
        }
        cz_sem_wait(&S.done, -1);
    }
    bool ok = S.path[0];
    cz_tty_printf(tty, "%s%s%s\n", ok ? S.path : "web: ", ok && S.err[0] ? "\nweb: " : "", S.err);
    S.state = IDLE;
    return !ok;
}
#endif
