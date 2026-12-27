/* The Web app.  Scripts run on a thread of their own (js.c); loading and drawing happen on the
 * engine's thread (engine.c); this one has the keys, the history and the
 * links. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/pointer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"
#include "web.h"

#define HISTORY 32
#define STEP    40

static char pending[WEB_URL_MAX];        /* from the shell command */

typedef struct { char *url; int top; } visit_t;
static struct {
    web_view_t *v;
    visit_t past[HISTORY];               /* past[n - 1] is the page shown */
    int n;
    int top, sel;                        /* sel: index into v->links, -1 */
    bool quit;
    bool plain;                          /* open without scripts */
} A;

static const char *link_url(int i) { return A.v->strings + A.v->links[i].url; }
static int max_top(void) { return CZ_MAX(0, A.v->height - WEB_H); }

/* ---- drawing ---- */
static void outline_selection(void)
{
    const cz_theme_t *t = cz_theme();
    u32 id = A.v->links[A.sel].id;
    for (int i = 0; i < A.v->nlinks; i++) {
        const web_link_t *l = &A.v->links[i];
        if (l->id != id)
            continue;
        int x0 = CZ_MAX(0, l->x - 2), x1 = CZ_MIN(WEB_W, l->x + l->w + 2);
        int y0 = l->y - 1 - A.top, y1 = y0 + l->h + 2;
        if (x1 <= x0 || y1 <= 0 || y0 >= WEB_H)
            continue;
        y0 = CZ_MAX(0, y0) + CZ_UI_APP_Y;
        y1 = CZ_MIN(WEB_H, y1) + CZ_UI_APP_Y;
        cz_gfx_fill_rect_alpha(x0, y0, x1 - x0, y1 - y0, t->accent, 50);
        cz_gfx_rect(x0, y0, x1 - x0, y1 - y0, t->accent);
    }
}

/* From the picture the engine left; no layout, no painting of the page. */
static void show(void)
{
    cz_gfx_blit(0, CZ_UI_APP_Y, WEB_W, WEB_H, A.v->frame);
    if (A.sel >= 0)
        outline_selection();
    if (A.v->height > WEB_H) {
        int h = CZ_MAX(8, (int)((i64)WEB_H * WEB_H / A.v->height));
        int y = (int)((i64)(WEB_H - h) * A.top / CZ_MAX(1, max_top()));
        cz_gfx_fill_rect_alpha(WEB_W - 3, CZ_UI_APP_Y + y, 2, h, cz_theme()->accent, 160);
    }
    ak_draw_footer(A.sel >= 0 ? (*link_url(A.sel) ? link_url(A.sel) : "Enter press") : "G address  <> links  Enter open  I images  Esc back");
    cz_gfx_present();
}

static void draw(void)
{
    if (A.v->loaded) {
        web_engine_run(WEB_OP_DRAW, (u32)A.top, NULL);
        web_engine_wait(-1);
    }
    if (!A.v->loaded) {
        for (int i = 0; i < WEB_W * WEB_H; i++)
            A.v->frame[i] = cz_theme()->bg;
        A.sel = -1;
    }
    cz_ui_set_title(A.v->loaded && A.v->title[0] ? A.v->title : "Web");
    show();
}

/* ---- loading ---- */
/* Waits for a command that may load something; Esc stops that. */
static bool wait_for(const char *what)
{
    bool stopping = false;
    for (int frame = 0; !web_engine_wait(0);) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, frame ? 100 : 250);     /* quick ones show no box */
        if (type == CZ_UI_EV_QUIT)
            A.quit = true;
        if (A.quit || (ak_key_down(&ev) && ak_key_is_back(&ev.key))) {
            stopping = true;
            web_engine_cancel();
        }
        if (web_engine_wait(A.quit ? -1 : 0))    /* the next event would be QUIT again, at once */
            break;
        if (type == CZ_UI_EV_REDRAW)
            frame = 0;
        if (type == CZ_UI_EV_NONE || type == CZ_UI_EV_REDRAW)
            ak_busy(stopping ? "Stopping" : what, A.v->doing, -1, frame++);
    }
    if (!A.v->rc)
        return true;
    CZ_LOGI("web", "not loaded: %s", A.v->err);
    if (!A.quit && !stopping) {
        show();
        ak_message("Web", A.v->err);
    }
    return false;
}

static void scroll_to(int top) { A.top = CZ_MAX(0, CZ_MIN(top, max_top())); }

/* Opens url; top < 0: where its fragment leads. */
static bool open_url(const char *url, int top)
{
    const char *hash = strchr(url, '#');
    size_t l = strcspn(url, "#");
    bool here = hash && A.v->loaded && strlen(A.v->url) == l && !strncmp(A.v->url, url, l);
    web_engine_run(here ? WEB_OP_FIND : WEB_OP_FETCH, 0, url);
    bool ok = wait_for("Loading");
    if (ok && !here) {
        web_js_stop();                              /* the old page is left now */
        web_engine_run(WEB_OP_OPEN, 0, NULL);
        ok = wait_for("Loading");
    }
    if (ok) {
        A.sel = -1;
        scroll_to(top >= 0 ? top : A.v->at);
        if (A.v->picture) {                         /* the page is this picture */
            web_engine_run(WEB_OP_IMAGES, 0, NULL);
            wait_for("Loading");
        }
        if (A.v->status >= 400) {
            char msg[32];
            snprintf(msg, sizeof msg, "HTTP %d", A.v->status);
            cz_ui_toast(msg, 1500);
        }
        if (!here) {
            draw();                                 /* the page as it came */
            if (!A.plain)
                web_js_start();
        }
    }
    return ok;
}

/* typed: by a person, who may go anywhere; a page may not */
static void visit(const char *url, bool typed)
{
    if (!typed && A.v->loaded && !web_allowed(A.v->url, url)) {
        ak_message("Web", "This page cannot open that address.");
        return;
    }
    char *u = strdup(url);
    if (!u)
        return;
    if (A.n)
        A.past[A.n - 1].top = A.top;
    if (!open_url(u, -1)) {
        free(u);
        return;
    }
    if (A.n == HISTORY) {
        free(A.past[0].url);
        memmove(A.past, A.past + 1, sizeof A.past[0] * (HISTORY - 1));
        A.n--;
    }
    A.past[A.n++] = (visit_t){ u, A.top };
}

static bool back(void)
{
    if (A.n < 2)
        return false;
    if (open_url(A.past[A.n - 2].url, A.past[A.n - 2].top))
        free(A.past[--A.n].url);
    return true;
}

static void ask_address(void)
{
    static char text[WEB_URL_MAX - 16];
    static char url[WEB_URL_MAX];
    snprintf(text, sizeof text, "%s", A.v->loaded && strncmp(A.v->url, "web:", 4) ? A.v->url : "");
    if (cz_ui_input("Web", "Address", text, sizeof text, false) <= 0)
        return;
    web_url_of_text(text, url, sizeof url);
    visit(url, true);
}

/* ---- links ---- */
static bool in_view(const web_link_t *l) { return l->y + l->h > A.top && l->y < A.top + WEB_H; }

/* The next link (dir 1 or -1): from the chosen one, else the first or last in view. */
static bool choose(int dir)
{
    int n = A.v->nlinks, i;
    if (!n)
        return false;
    if (A.sel >= 0 && in_view(&A.v->links[A.sel])) {
        u32 id = A.v->links[A.sel].id;
        for (i = A.sel; i >= 0 && i < n && A.v->links[i].id == id; i += dir)
            ;
        if (i < 0 || i >= n)
            return false;
    } else {
        for (i = dir > 0 ? 0 : n - 1; i >= 0 && i < n && !in_view(&A.v->links[i]); i += dir)
            ;
        if (i < 0 || i >= n)                         /* none here: the nearest that way */
            for (i = dir > 0 ? 0 : n - 1; i >= 0 && i < n; i += dir)
                if (dir > 0 ? A.v->links[i].y >= A.top : A.v->links[i].y < A.top)
                    break;
        if (i < 0 || i >= n)
            return false;
    }
    while (i > 0 && A.v->links[i - 1].id == A.v->links[i].id)
        i--;                                         /* its first piece */
    A.sel = i;
    const web_link_t *l = &A.v->links[i];
    if (l->y < A.top)
        scroll_to(l->y - 12);
    else if (l->y + l->h > A.top + WEB_H)
        scroll_to(l->y + l->h + 12 - WEB_H);
    return true;
}

/* the innermost, that is the smallest */
static int link_at(int x, int y)
{
    int best = -1;
    for (int i = 0; i < A.v->nlinks; i++) {
        const web_link_t *l = &A.v->links[i];
        if (x >= l->x && x < l->x + l->w && y >= l->y && y < l->y + l->h &&
            (best < 0 || (i64)l->w * l->h < (i64)A.v->links[best].w * A.v->links[best].h))
            best = i;
    }
    return best;
}

static void follow(int i)
{
    if (web_js_click((web_click_t){ (int)A.v->links[i].id, 0, 0 }) || !*link_url(i))
        return;                                      /* its scripts first; they ask for the link then */
    char *u = strdup(link_url(i));                   /* the engine reuses the strings */
    if (u)
        visit(u, false);
    free(u);
}

/* What the scripts did since the last look. */
static void look(void)
{
    static web_js_news_t n;
    web_js_look(&n, A.top);
    if (n.why == WEB_JS_BLANK && A.n) {
        CZ_LOGI("web", "the scripts failed and left an empty page: shown without them");
        A.plain = true;
        if (open_url(A.past[A.n - 1].url, A.top))
            cz_ui_toast("Its scripts failed: shown without them", 2500);
        A.plain = false;
        draw();
        return;
    }
    if ((n.changed & WEB_NEWS_PAGE) && A.v->loaded) {
        int id = A.sel >= 0 ? (int)A.v->links[A.sel].id : -1;
        web_engine_run(WEB_OP_FRESH, 0, NULL);
        web_engine_wait(-1);
        A.sel = -1;
        for (int i = 0; i < A.v->nlinks && id >= 0 && A.sel < 0; i++)
            if ((int)A.v->links[i].id == id)
                A.sel = i;
    }
    scroll_to(n.top >= 0 ? n.top : A.top);
    if (n.changed || n.top >= 0 || !A.v->loaded)
        draw();
    if (n.why == WEB_JS_PAGE)
        ak_message("Web", A.v->err);
    else if (n.why)
        cz_ui_toast(n.why == WEB_JS_SLOW ? "A script took too long and was stopped" : "The page's scripts do not run", 2500);
    if (n.say[0])
        cz_ui_toast(n.say, 3000);
    if (n.go[0]) {
        visit(n.go, false);
        draw();
    }
}

/* ---- the app ---- */
/* false: leave */
static bool key(const cz_key_event_t *k)
{
    int old = A.top;
    if (k->code == CZ_KEY_DOWN || k->code == CZ_KEY_UP)
        scroll_to(A.top + (k->code == CZ_KEY_DOWN ? STEP : -STEP));
    else if (k->code == CZ_KEY_SPACE || k->code == CZ_KEY_PAGEDOWN)
        scroll_to(A.top + WEB_H - 16);
    else if (k->code == CZ_KEY_PAGEUP)
        scroll_to(A.top - WEB_H + 16);
    else if (k->code == CZ_KEY_HOME)
        scroll_to(0);
    else if (k->code == CZ_KEY_END)
        scroll_to(max_top());
    else if (k->code == CZ_KEY_LEFT || k->code == CZ_KEY_RIGHT) {
        if (choose(k->code == CZ_KEY_RIGHT ? 1 : -1) && A.top == old)
            show();
    } else if (k->action == CZ_KEY_REPEAT) {
        return true;
    } else if (k->code == CZ_KEY_ENTER || k->code == CZ_KEY_KPENTER) {
        if (A.sel >= 0) {
            follow(A.sel);
            draw();
        }
        return true;
    } else if (ak_key_is_back(k)) {
        if (!back())
            return false;
        draw();
        return true;
    } else if (k->code == CZ_KEY_G) {
        ask_address();
        draw();
        return true;
    } else if (k->code == CZ_KEY_R && A.n) {
        open_url(A.past[A.n - 1].url, A.top);
        draw();
        return true;
    } else if (k->code == CZ_KEY_I && A.v->loaded) {
        A.sel = -1;
        web_engine_run(WEB_OP_IMAGES, 0, NULL);
        wait_for("Loading pictures");
        scroll_to(A.top);
        draw();
        return true;
    }
    if (A.top != old)
        draw();
    return true;
}

static void pointer(const cz_ui_pointer_t *p)
{
    if (p->wheel) {
        int old = A.top;
        scroll_to(A.top - p->wheel * STEP);
        if (A.top != old)
            draw();
    } else if (p->pressed == CZ_PTR_BACK) {
        if (back())
            draw();
    } else if (p->pressed == CZ_PTR_LEFT && p->y >= CZ_UI_APP_Y && p->y < CZ_UI_APP_Y + WEB_H) {
        int i = link_at(p->x, p->y - CZ_UI_APP_Y + A.top);
        if (web_js_running()) {
            web_js_click((web_click_t){ -1, p->x, p->y - CZ_UI_APP_Y });
        } else if (i >= 0) {
            follow(i);
            draw();
        }
    }
}

static void run(void *arg)
{
    memset(&A, 0, sizeof A);
    A.sel = -1;
    cz_ui_set_title("Web");
    A.v = web_engine_start();
    if (!A.v) {
        ak_message("Web", "Out of memory.");
        return;
    }
    cz_ui_set_pointer(true);
    visit("web:start", true);
    draw();
    if (arg) {
        visit(arg, true);
        draw();
    }
    while (!A.quit) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            break;
        if (type == CZ_UI_EV_REDRAW)
            show();
        else if (type == CZ_UI_EV_POINTER)
            pointer(&ev.ptr);
        else if (ak_key_down(&ev) && !key(&ev.key))
            break;
        look();
    }
    web_js_stop();
    web_engine_stop();
    while (A.n)
        free(A.past[--A.n].url);
}

/* A server that says nothing can hold an app that was told to quit longer than gui/ui waits before it starts
 * the next one. There is one page and one engine, so the next one waits for it. */
static void web_main(void *arg)
{
    static cz_mutex_t alone;
    if (!cz_mutex_trylock(&alone)) {
        ak_busy("Web", "Closing the page before this one...", -1, 0);
        cz_gfx_present();
        cz_mutex_lock(&alone);
    }
    if (!cz_ui_should_quit())
        run(arg);
    cz_mutex_unlock(&alone);
}

CZ_APP(web, .title = "Web", .glyph = 'W', .color = CZ_RGB(60, 110, 220), .main = web_main);

static int cmd_web(cz_tty_t *tty, int argc, char **argv)
{
    if (argc != 2) {
        cz_tty_printf(tty, "usage: web ADDRESS\n");
        return 2;
    }
    cz_app_quit("web");                              /* an open one starts again */
    web_url_of_text(argv[1], pending, sizeof pending);
    int rc = cz_app_launch("web", pending);
    if (rc < 0)
        cz_tty_printf(tty, "web: %s\n", strerror(-rc));
    return rc < 0;
}
CZ_SHELL_CMD(web, "web ADDRESS - open a page in the Web app", cmd_web);
#endif
