/* The Web app.  Scripts run on a thread of their own (js.c); loading and drawing happen on the
 * engine's thread (engine.c); this one has the keys, the history and the
 * links. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/pointer.h>
#include <cz/services.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appkit.h"
#include "cookies.h"
#include "load.h"

#define STEP    CZ_MAX(40, WEB_H / 8)

static char pending[WEB_URL_MAX];        /* from the shell command */

static struct {
    web_view_t *v;
    int top, left, sel;                  /* sel: index into v->links, -1 */
    bool quit;
    bool plain;                          /* open without scripts */
    bool images, moved;                  /* web.images; the page is not laid out as when near() last looked */
    int near;                            /* top at that time */
    web_screen_t failed;                 /* there was no memory for this one */
    int still, need;                     /* so many pictures of WebGL came and nothing else; a layer after how many (layer.c) */
    bool layers, late;                   /* web.layers; one picture may have come before the layer was there */
} A;

static const char *link_url(int i) { return A.v->strings + A.v->links[i].url; }
static int max_top(void) { return CZ_MAX(0, A.v->height - WEB_H); }
static int max_left(void) { return CZ_MAX(0, A.v->width - WEB_W); }

/* ---- drawing ---- */
static void outline_selection(bool filled)
{
    const cz_theme_t *t = cz_theme();
    u32 id = A.v->links[A.sel].id;
    for (int i = 0; i < A.v->nlinks; i++) {
        const web_link_t *l = &A.v->links[i];
        if (l->id != id || l->w <= 0)
            continue;
        int x0 = CZ_MAX(0, l->x - A.left - 2), x1 = CZ_MIN(WEB_W, l->x - A.left + l->w + 2);
        int y0 = l->y - 1 - A.top, y1 = y0 + l->h + 2;
        if (x1 <= x0 || y1 <= 0 || y0 >= WEB_H)
            continue;
        y0 = CZ_MAX(0, y0) + CZ_UI_APP_Y;
        y1 = CZ_MIN(WEB_H, y1) + CZ_UI_APP_Y;
        if (filled)
            cz_gfx_fill_rect_alpha(x0, y0, x1 - x0, y1 - y0, t->accent, 50);
        cz_gfx_rect(x0, y0, x1 - x0, y1 - y0, t->accent);
    }
}

static const char *hint(void)
{
    if (A.sel < 0)
        return max_left() || A.v->slides ? "J L sideways  <> links  G address  Esc back" :
               web_ask_ready() ? "G address  <> links  S save  A ask  Esc back" : "G address  <> links  I images  S save  Esc back";
    u32 info = A.v->links[A.sel].info;
    if (web_form_is_control(info))
        return web_form_hint(info, web_form_focus() != (int)A.v->links[A.sel].id);
    return *link_url(A.sel) ? link_url(A.sel) : "Enter press";
}

/* The LCD while the page is on a monitor: what it is and where one is on it, but never the page.  Drawn only when that
 * has changed: a canvas that moves does not come this way.  busy: what one waits for, or NULL. */
static void lcd(const char *busy, bool again)
{
    typedef struct { char title[96], url[256], link[128], keys[64], busy[96]; int top, height, h; cz_color_t bg; } what_t;
    static what_t was;
    what_t now;
    memset(&now, 0, sizeof now);
    const char *l = !busy && A.sel >= 0 && A.v->loaded ? link_url(A.sel) : "";       /* the engine writes them while one waits */
    if (A.v->loaded) {
        snprintf(now.title, sizeof now.title, "%s", A.v->title);
        snprintf(now.url, sizeof now.url, "%s", strncmp(A.v->url, "web:", 4) ? A.v->url : "");
        now.top = A.top;
        now.height = A.v->height;
    }
    snprintf(now.link, sizeof now.link, "%s", l);
    snprintf(now.keys, sizeof now.keys, "%s", busy ? "Esc stop" : *l ? "Enter open  <> links  Esc back" : hint());
    if (busy)
        snprintf(now.busy, sizeof now.busy, "%s  %s", busy, A.v->doing);
    now.h = WEB_H;
    now.bg = cz_theme()->bg;
    if ((!again && !memcmp(&now, &was, sizeof now)) || !cz_ui_lcd_begin())
        return;
    was = now;
    const cz_theme_t *t = cz_theme();
    const int y0 = CZ_UI_APP_Y, w = CZ_LCD_WIDTH;
    cz_gfx_fill_rect(0, y0, w, CZ_LCD_HEIGHT - y0, t->bg);
    cz_gfx_text_box(&(cz_rect_t){ 6, y0 + 4, w - 6, y0 + 36 }, now.title[0] ? now.title : "Web", &cz_font_8x16, t->fg, t->bg, CZ_ALIGN_LEFT, 16, true);
    cz_gfx_text_box(&(cz_rect_t){ 6, y0 + 42, w - 6, y0 + 72 }, now.url, &cz_font_6x8, t->accent, t->bg, CZ_ALIGN_LEFT, 10, true);
    if (now.link[0]) {
        cz_gfx_text(6, y0 + 80, "Link", &cz_font_6x8, t->dim, t->bg);
        cz_gfx_text_box(&(cz_rect_t){ 36, y0 + 80, w - 6, y0 + 110 }, now.link, &cz_font_6x8, t->fg, t->bg, CZ_ALIGN_LEFT, 10, true);
    }
    if (busy) {
        ak_text_fit(6, y0 + 122, now.busy, w - 12, &cz_font_6x8, t->accent, t->bg);
    } else if (now.height > now.h) {
        const int room = w - 12, part = CZ_MAX(6, (int)((i64)room * now.h / now.height));
        char at[48];
        snprintf(at, sizeof at, "%d%% of %d screens", (int)((i64)now.top * 100 / (now.height - now.h)), (now.height + now.h - 1) / now.h);
        cz_gfx_text(6, y0 + 118, at, &cz_font_6x8, t->dim, t->bg);
        cz_gfx_fill_rect_alpha(6, y0 + 132, room, 4, t->dim, 90);
        cz_gfx_fill_rect(6 + (int)((i64)(room - part) * now.top / (now.height - now.h)), y0 + 132, part, 4, t->accent);
    }
    ak_draw_footer(now.keys);
    cz_ui_lcd_end();
}

/* From the picture the engine left; no layout, no painting of the page. */
static void paint(cz_gfx_t *to)
{
    const int w = to->width, h = to->height - WEB_KEYS_H - CZ_UI_APP_Y;
    if (w > WEB_W || h > WEB_H)                      /* until fit() has been there */
        cz_gfx_fill_rect(0, CZ_UI_APP_Y, w, h, cz_theme()->bg);
    if (web_screen.dots == 1) {
        cz_gfx_blit(0, CZ_UI_APP_Y, WEB_W, WEB_H, A.v->frame);
    } else {
        cz_gfx_t from;
        cz_gfx_surface_init_scaled(&from, A.v->frame, WEB_W, WEB_H, web_screen.dots);
        cz_gfx_copy(to, 0, CZ_UI_APP_Y, &from, &(cz_rect_t){ 0, 0, WEB_W, WEB_H });
    }
    bool focus = A.sel >= 0 && web_form_focus() == (int)A.v->links[A.sel].id;
    if (A.sel >= 0)
        outline_selection(!(focus && web_form_typing()));
    if (A.v->height > WEB_H) {
        int bar = CZ_MAX(8, (int)((i64)WEB_H * WEB_H / A.v->height));
        int y = (int)((i64)(WEB_H - bar) * A.top / CZ_MAX(1, max_top()));
        cz_gfx_fill_rect_alpha(WEB_W - 3, CZ_UI_APP_Y + y, 2, bar, cz_theme()->accent, 160);
    }
    if (max_left()) {
        int bar = CZ_MAX(12, WEB_W * WEB_W / A.v->width);
        cz_gfx_fill_rect_alpha((int)((i64)(WEB_W - bar) * A.left / max_left()), CZ_UI_APP_Y + WEB_H - 3, bar, 2, cz_theme()->accent, 160);
    }
    ak_draw_footer(hint());
}

static void draw(void);
static void show(void)
{
    if (web_layer_on()) {                            /* that picture has no canvas */
        draw();
        return;
    }
    paint(cz_gfx());
    web_prof_at(WEB_AT_PRESENT);
    cz_gfx_present();
    web_layer_gone();
    web_prof_at(WEB_AT_SHOWN);
    lcd(NULL, false);
}

static void side_to(int left)
{
    A.left = CZ_MAX(0, CZ_MIN(left, max_left()));
    web_engine_left(A.left);
}

/* moved: only A.top is another than at the last time.  What scripts change meanwhile, look() hears of and draws all. */
static void draw_page(bool moved)
{
    if (web_layer_on()) {
        /* Making one takes as long as some frames: a page that changes all the time does without. */
        A.need = web_layer_leave() < 2000 ? CZ_MIN(A.need * 2, 1000) : 3;
        A.still = 0;
        moved = false;
    }
    side_to(A.left);                                 /* the page may be narrower now */
    if (A.v->loaded)
        web_engine_draw((u32)A.top, moved);
    if (!A.v->loaded) {
        for (int i = 0; i < WEB_W * WEB_H * web_screen.dots * web_screen.dots; i++)
            A.v->frame[i] = cz_theme()->bg;
        A.sel = -1;
    }
    cz_ui_set_title(A.v->loaded && A.v->title[0] ? A.v->title : "Web");
    show();
}

static void draw(void) { draw_page(false); }

/* Before something else is drawn in the window, or the page goes. */
static void flat(void)
{
    if (web_layer_on())
        draw();
}

/* Only pictures of WebGL have changed for a while: from now on they do not go through the page. */
static void layer(void)
{
    if (!A.layers || web_layer_on() || ++A.still < A.need || !A.v->loaded || !cz_ui_over_ready())
        return;
    A.still = 0;
    if (web_layer_start(A.top, A.left, paint)) {
        A.late = true;
        return;
    }
    A.need = CZ_MIN(A.need * 4, 1000);
    draw();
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
            lcd(what, type == CZ_UI_EV_REDRAW);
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

/* So that x to x + w is in sight, if it is not: from the left edge of the page, if that will do. */
static void side_show(int x, int w)
{
    if (x >= A.left && x + w <= A.left + WEB_W)
        return;
    if (x + w <= WEB_W)
        side_to(0);
    else if (x < A.left)
        side_to(x - 12);
    else if (x + w > A.left + WEB_W)
        side_to(CZ_MIN(x - 12, x + w + 12 - WEB_W));
}

static void scroll_to(int top) { A.top = CZ_MAX(0, CZ_MIN(top, max_top())); }

/* A form on its way: what web_app_send() got, and its parts. */
typedef struct { const char *request; size_t n; char *copy; const char *url, *type, *body; bool post; } form_t;

/* Scrolls to the place that the fragment of url names, if there is one. */
static void go_to_place(const char *url)
{
    web_engine_run(WEB_OP_FIND, 0, url);
    web_engine_wait(-1);
    const char *place = strchr(url, '#');
    A.sel = -1;
    side_to(0);
    if (A.v->at >= 0 || !place || !place[1] || !strcasecmp(place, "#top"))
        scroll_to(A.v->at);
    web_js_scrolled(A.top);
}

/* The fonts of the page itself come after its first picture. */
static void page_fonts(void)
{
    if (!A.v->fonts)
        return;
    web_engine_run(WEB_OP_FONTS, 0, NULL);
    wait_for("Loading fonts");
    web_js_view(A.top, true);
}

/* Opens url for the page `from` (NULL: a person); top < 0: where its fragment leads.  Then it is a new entry of the pages
 * visited (WEB_ADD), one instead of that shown (WEB_REPLACE), or entry `id` again (WEB_RELOAD).  f: a POST, or NULL. */
static bool open_url(const char *url, const char *from, int top, int how, u32 id, const form_t *f)
{
    flat();
    web_nav.from = from;
    if (f) {
        web_nav.method = "POST";
        web_nav.type = f->type;
        web_nav.body = f->body;
        web_nav.len = f->n - (size_t)(f->body - f->copy);
    }
    web_engine_run(WEB_OP_FETCH, 0, url);
    bool ok = wait_for("Loading");
    memset(&web_nav, 0, sizeof web_nav);
    if (ok) {
        web_js_stop();                              /* the old page is left now */
        web_engine_run(WEB_OP_OPEN, 0, NULL);
        ok = wait_for("Loading");
    }
    if (ok) {
        static char full[WEB_URL_MAX + 256];
        const char *place = strchr(url, '#');
        snprintf(full, sizeof full, "%s%s", A.v->url, place ? place : "");
        if (how != WEB_RELOAD || !web_visit_go(id) || !web_visit_move(full))
            web_visit_add(full, from, NULL, false, how == WEB_REPLACE);
        web_visit_posted(f && A.v->posted ? f->request : NULL, f ? f->n : 0);
        A.sel = -1;
        A.moved = true;
        side_to(0);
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
        draw();                                     /* the page as it came */
        if (A.v->fonts) {
            page_fonts();
            if (top < 0)
                scroll_to(A.v->at);
            draw();
        }
        if (!A.plain)
            web_js_start();
        web_form_open();
    }
    return ok;
}

/* A request is "GET" or "POST", the address and the type of the body in lines, then the body.  free(f->copy) after it. */
static bool take_request(form_t *f, const char *request, size_t n)
{
    *f = (form_t){ .request = request, .n = n, .copy = malloc(n + 1) };
    if (!f->copy)
        return false;
    memcpy(f->copy, request, n);
    f->copy[n] = 0;
    char *u = memchr(f->copy, '\n', n), *type = u ? strchr(u + 1, '\n') : NULL, *body = type ? strchr(type + 1, '\n') : NULL;
    if (!body)
        return false;
    *u = *type = *body = 0;
    f->url = u + 1;
    f->type = type + 1;
    f->body = body + 1;
    f->post = !strcmp(f->copy, "POST");
    return true;
}

/* Nothing is sent twice without asking. */
static bool may_reopen(const web_visit_t *v)
{
    if (!v->posted)
        return true;
    if (!v->request) {
        ak_message("Web", "That page was the answer to a large form, which is not kept.");
        return false;
    }
    return cz_ui_confirm_no("Web", "That page was the answer to a form. Send the form again?");
}

/* Loads an entry of the pages visited (again); after may_reopen(). */
static bool reopen(const web_visit_t *v, int top, int cache)
{
    u32 id = v->id;
    char *u = strdup(v->url), *from = v->from ? strdup(v->from) : NULL, *again = v->request ? malloc(v->n) : NULL;      /* scripts may change the list meanwhile */
    form_t f = { 0 };
    bool ok = u && (!v->posted || (again && v->n));
    if (ok && again) {
        memcpy(again, v->request, v->n);
        ok = take_request(&f, again, v->n);
    }
    web_nav.cache = ok ? cache : WEB_CACHE_DEFAULT;     /* open_url() empties it */
    ok = ok && open_url(f.copy ? f.url : u, from, top, WEB_RELOAD, id, f.copy ? &f : NULL);
    free(f.copy);
    free(again);
    free(u);
    free(from);
    return ok;
}

static bool reload(void)
{
    u32 id = web_visit(0)->id;
    return may_reopen(web_visit(0)) && web_visit(0)->id == id && reopen(web_visit(0), A.top, WEB_CACHE_NO_CACHE);
}

static void visit_with(const char *url, bool typed, const form_t *f);
/* typed: by a person, who may go anywhere; a page may not */
static void visit(const char *url, bool typed) { visit_with(url, typed, NULL); }

static void visit_with(const char *url, bool typed, const form_t *f)
{
    int how = web_want_how();                       /* also forgotten, if nobody asked for this */
    how = typed ? WEB_ADD : how;
    if (!typed && A.v->loaded && !web_allowed(A.v->url, url)) {
        ak_message("Web", "This page cannot open that address.");
        return;
    }
    web_visit_t *now = web_visit(0);
    if (now && how == WEB_RELOAD) {
        reload();
        return;
    }
    size_t room = strlen(url) + 8, l = strcspn(url, "#");
    char *u = malloc(room), *from = typed || !A.v->loaded ? NULL : strdup(A.v->url), *old = now ? strdup(now->url) : NULL;
    if (u) {
        snprintf(u, room, "%.*s", (int)l, url);
        web_url_tidy(u);
        bool here = !f && url[l] && now && A.v->loaded && !strcmp(A.v->url, u);
        snprintf(u + strlen(u), room - strlen(u), "%s", url + l);
        if (now)
            now->top = A.top;
        if (now && !f && !strcmp(now->url, u))
            how = WEB_REPLACE;
        if (!here) {
            open_url(u, from, -1, how, 0, f);
        } else if (web_visit_add(u, now->from, NULL, true, how == WEB_REPLACE)) {
            go_to_place(u);
            if (old)
                web_travelled(old);
        }
    }
    free(u);
    free(from);
    free(old);
}

void web_app_send(const char *request, size_t n, bool secret)
{
    form_t f;
    if (take_request(&f, request, n)) {
        bool open = !strncmp(f.url, "http:", 5);
        if (strlen(f.url) >= WEB_URL_MAX)
            ak_message("Web", "The form makes an address that is too long.");
        else if (!(open && (secret || !strncmp(A.v->url, "https:", 6))) ||
                 cz_ui_confirm_no("Not encrypted", secret ? "Others on the way can read the password. Send it?" : "Others on the way can read this form. Send it?"))
            visit_with(f.url, false, f.post ? &f : NULL);
    }
    free(f.copy);
    draw();
}

/* history.go(): only an entry of another page is loaded. */
static bool travel(int by)
{
    web_visit_t *now, *to;
    for (bool asked = false;; asked = true, by += by < 0 ? -1 : 1) {
        now = web_visit(0);
        to = by ? web_visit(by) : NULL;
        if (!to)
            return asked;
        u32 id = to->id;
        if ((to->doc == now->doc && A.v->loaded) || may_reopen(to)) {
            if (web_visit(by) == to && to->id == id)
                break;
            return true;                             /* scripts changed the list during the question */
        }                                            /* no: then the page behind that one */
    }
    now->top = A.top;
    if (to->doc != now->doc || !A.v->loaded) {
        reopen(to, to->manual ? -1 : to->top, WEB_CACHE_FORCE);
        return true;
    }
    char *u = strdup(to->url), *old = strdup(now->url);  /* scripts may change the list meanwhile */
    int top = to->manual ? now->top : to->top;
    if (u && old) {
        web_visit_go(to->id);
        web_engine_rename(u);
        if (strchr(u, '#'))
            go_to_place(u);
        scroll_to(top);
        web_js_scrolled(A.top);
        web_travelled(old);
    }
    free(u);
    free(old);
    return true;
}

static bool back(void) { return travel(-1); }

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

static void choose_id(int id)
{
    A.sel = -1;
    for (int i = 0; i < A.v->nlinks && id >= 0 && A.sel < 0; i++)
        if ((int)A.v->links[i].id == id)
            A.sel = i;
}

/* After a change of the page: where its links are now.  1: hides what floats on it, or shows it again (blood/floats.blood). */
static void renew(u32 floats)
{
    int id = A.sel >= 0 ? (int)A.v->links[A.sel].id : -1;
    if (!A.v->loaded)
        return;
    web_engine_run(WEB_OP_FRESH, floats, NULL);
    web_engine_wait(-1);
    page_fonts();
    A.moved = true;                                  /* other pictures may be in sight */
    choose_id(id);
}

/* The page takes the room that its screen has: that of the LCD, or of the window on a monitor, which may have another size
 * now.  What is at the top stays there, as far as it can be told.  true: draw(). */
static bool fit(void)
{
    const cz_gfx_t *g = cz_gfx();
    const web_screen_t to = { g->width, g->height - WEB_KEYS_H - CZ_UI_APP_Y, cz_setting_get_int("web.sharp", 1) ? CZ_MAX(1, g->scale) : 1 };
    if (!memcmp(&to, &web_screen, sizeof to) || !memcmp(&to, &A.failed, sizeof to))
        return false;
    web_layer_leave();
    A.still = 0;
    const int chosen = web_app_chosen(), height = A.v->height;
    int id = -1, below = 0;
    for (int i = 0; i < A.v->nlinks && A.top > 0; i++) {
        const web_link_t *l = &A.v->links[i];
        if (l->y >= A.top && l->h <= WEB_H && (id < 0 || l->y - A.top < below)) {
            id = (int)l->id;
            below = l->y - A.top;
        }
    }
    if (below > WEB_H)
        id = -1;
    if (!web_engine_size(to.w, to.h, to.dots)) {
        A.failed = to;
        CZ_LOGW("web", "no memory for a page of %dx%d", to.w, to.h);
        return false;
    }
    memset(&A.failed, 0, sizeof A.failed);
    if (!A.v->loaded)
        return true;
    page_fonts();
    int top = (int)((i64)A.top * A.v->height / CZ_MAX(1, height));
    choose_id(id);
    if (A.sel >= 0)
        top = A.v->links[A.sel].y - below;
    choose_id(chosen);
    A.moved = true;
    scroll_to(top);
    side_to(A.left);
    web_js_event(WEB_JS_SIZE, 0, 0, 0);
    web_js_view(A.top, true);
    return true;
}

/* Pictures that are nearly in sight come by themselves (web.images), without anybody waiting for them. */
static void near(void)
{
    bool news = web_load_near_news();
    if (!A.v->loaded || !A.images || !(news || A.moved || A.top != A.near))
        return;
    A.moved = false;
    A.near = A.top;
    web_engine_run(WEB_OP_NEAR, (u32)A.top, NULL);
    web_engine_wait(-1);
    if (!A.v->loaded || A.v->arrived <= 0) {
        A.moved = A.v->arrived < 0;                  /* scripts changed the page: after look() */
        return;
    }
    if (A.v->arrived > 1) {
        renew(0);
        web_js_view(A.top, true);
        scroll_to(A.top);
    }
    draw();
}

/* All pictures first, unless they are not wanted; Esc: without the rest. */
static void whole_page(int what)
{
    if (what != WEB_SAVE_PAGE || !A.images)
        return;
    web_engine_run(WEB_OP_IMAGES, 0, NULL);
    wait_for("Loading pictures");
    A.sel = -1;
    web_js_view(A.top, true);
    scroll_to(A.top);
}

static void shell_saves(void)
{
    int what = web_save_asked();
    if (!what)
        return;
    flat();
    if (A.v->loaded)
        whole_page(what);
    web_save_answer(A.v, (u32)A.top, &A.quit);
    draw();
}

/* ---- links ---- */
static bool in_view(const web_link_t *l) { return l->y + l->h > A.top && l->y < A.top + WEB_H; }

/* Moves a box on the page, or brings what is in one into sight: then the links are elsewhere, too. */
static void slide(int how, int node)
{
    int id = web_app_chosen();
    web_engine_slide(how, (u32)A.top, node);
    web_engine_wait(-1);
    choose_id(id);
}

static bool on_screen(const web_link_t *l) { return l->w > 0 && l->x + l->w > A.left && l->x < A.left + WEB_W; }

/* A box in sight first, and the page once that is at its end.  False: nothing goes that way. */
static bool sideways(int dir)
{
    int old = A.left;
    if (!A.v->loaded)
        return false;
    if (A.v->slides)
        slide(dir > 0 ? WEB_SLIDE_RIGHT : WEB_SLIDE_LEFT, web_app_chosen());
    if (!A.v->slides || !A.v->slid)
        side_to(A.left + dir * 2 * STEP);
    if (A.left == old && !(A.v->slides && A.v->slid))
        return false;
    if (A.sel >= 0 && !on_screen(&A.v->links[A.sel]) && web_form_focus() < 0)
        A.sel = -1;                                  /* Left and Right begin with what is in sight */
    return true;
}

/* The next link (dir 1 or -1): from the chosen one, else the first or last in view.  Those that fit on the screen come
 * first then, or else the lowest: a higher one often is the whole page, which hears of clicks in it, and choosing it would lead to its top. */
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
        for (i = dir > 0 ? 0 : n - 1; i >= 0 && i < n && !(in_view(&A.v->links[i]) && on_screen(&A.v->links[i]) && A.v->links[i].h <= WEB_H); i += dir)
            ;
        if (i < 0 || i >= n)
            for (int k = i = dir > 0 ? 0 : n - 1; k >= 0 && k < n; k += dir)
                if (in_view(&A.v->links[k]) && (!in_view(&A.v->links[i]) || A.v->links[k].h < A.v->links[i].h))
                    i = k;
        if (!in_view(&A.v->links[i]))
            i = -1;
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
    if (A.v->slides)
        slide(WEB_SLIDE_SHOW, (int)l->id);
    if (A.sel >= 0)
        side_show(A.v->links[A.sel].x, A.v->links[A.sel].w);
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
    if (web_form_is_control(A.v->links[i].info) && !web_js_running()) {
        web_form_press((int)A.v->links[i].id, 0, -1);
        return;
    }
    if (web_js_click((web_click_t){ (int)A.v->links[i].id, 0, 0 }) || !*link_url(i))
        return;                                      /* its scripts first; they ask for the link then */
    char *u = strdup(link_url(i));                   /* the engine reuses the strings */
    if (u)
        visit(u, false);
    free(u);
}

void web_app_draw(bool fresh)
{
    if (fresh)
        renew(0);
    draw();
}

int  web_app_top(void) { return A.top; }
int  web_app_left(void) { return A.left; }
int  web_app_chosen(void) { return A.sel >= 0 ? (int)A.v->links[A.sel].id : -1; }

void web_app_focus(int id, int x, int y, int h, bool other)
{
    int old = A.top, left = A.left;
    bool slid = id >= 0 && other && A.v->slides;
    if (id >= 0 && other)
        choose_id(id);
    if (slid)
        slide(WEB_SLIDE_SHOW, id);                   /* then the caret is elsewhere: web_form_look() comes again */
    if (slid && A.sel >= 0)
        side_show(A.v->links[A.sel].x, 8);
    else if (id >= 0)
        side_show(x, 8);
    if (id >= 0 && y - 3 < A.top)
        scroll_to(y - 12);
    else if (id >= 0 && y + h + 3 > A.top + WEB_H)
        scroll_to(CZ_MIN(y - 12, y + h + 12 - WEB_H));
    if (A.top != old || A.left != left || slid)
        draw();
    else if (other)
        show();
    web_form_place_ime();
}

static bool key(const cz_key_event_t *k);

/* What the scripts did since the last look.  False: leave. */
static bool look(void)
{
    static web_js_news_t n;
    web_js_look(&n, A.top);
    if (web_layer_on() && A.late && n.changed) {
        A.late = false;
        if (n.changed == WEB_NEWS_GL && web_layer_live())
            n.changed = 0;
    }
    const bool only_gl = n.changed == WEB_NEWS_GL && n.top < 0;
    if (n.why || (n.changed && !only_gl))
        A.still = 0;
    if (n.why)
        flat();
    if (n.why == WEB_JS_BLANK && web_visit(0)) {
        CZ_LOGI("web", "the scripts failed and left an empty page: shown without them");
        A.plain = true;
        if (reload())
            cz_ui_toast("Its scripts failed: shown without them", 2500);
        A.plain = false;
        draw();
        return true;
    }
    if (n.changed & WEB_NEWS_PAGE)
        renew(0);
    scroll_to(n.top >= 0 ? n.top : A.top);
    if (n.left >= 0)
        side_to(n.left);
    if (n.changed || n.top >= 0 || !A.v->loaded)
        draw();
    if (only_gl)
        layer();
    web_js_view(A.top, false);
    if (n.why == WEB_JS_PAGE)
        ak_message("Web", A.v->err);
    else if (n.why)
        cz_ui_toast(n.why == WEB_JS_SLOW ? "A script took too long and was stopped" : "The page's scripts do not run", 2500);
    if (n.say[0])
        cz_ui_toast(n.say, 3000);
    int by = web_want_travel();
    bool place = web_want_place();
    if (n.go[0]) {
        visit(n.go, false);
        draw();
    } else if (by) {
        travel(by);
        draw();
    } else if (place && A.v->loaded && web_visit(0)) {
        go_to_place(web_visit(0)->url);
        draw();
    }
    web_state_tick();
    web_form_news();
    web_form_look();
    cz_key_event_t k;
    while (web_js_key(&k))                           /* the page had no use for these */
        if (!key(&k))
            return false;
    return true;
}

/* ---- the app ---- */
/* false: leave */
static bool key(const cz_key_event_t *k)
{
    int old = A.top, left = A.left;
    const int c = k->code;
    if (c == CZ_KEY_ENTER || c == CZ_KEY_KPENTER || c == CZ_KEY_G || c == CZ_KEY_R || c == CZ_KEY_I || c == CZ_KEY_H || c == CZ_KEY_S || c == CZ_KEY_A || ak_key_is_back(k))
        flat();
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
        if (choose(k->code == CZ_KEY_RIGHT ? 1 : -1)) {
            web_form_leave();
            if (A.top == old && A.left == left && !A.v->slides)
                show();
            else
                draw();
            return true;
        }
    } else if (k->code == CZ_KEY_J || k->code == CZ_KEY_L) {
        if (sideways(k->code == CZ_KEY_L ? 1 : -1))
            draw();
        return true;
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
    } else if (k->code == CZ_KEY_R && web_visit(0)) {
        reload();
        draw();
        return true;
    } else if (k->code == CZ_KEY_I && A.v->loaded) {
        A.sel = -1;
        web_engine_run(WEB_OP_IMAGES, 0, NULL);
        wait_for("Loading pictures");
        web_js_view(A.top, true);
        scroll_to(A.top);
        draw();
        return true;
    } else if (k->code == CZ_KEY_H && A.v->loaded) {
        renew(1);
        web_js_view(A.top, true);
        scroll_to(A.top);
        draw();
        return true;
    } else if (k->code == CZ_KEY_S && A.v->loaded) {
        int what;
        if (web_save_menu(&what)) {
            show();
            whole_page(what);
            if (!A.quit)
                web_save(A.v, what, (u32)A.top, &A.quit);
        }
        draw();
        return true;
    } else if (k->code == CZ_KEY_A && A.v->loaded && web_ask_ready()) {
        A.quit = web_ask(A.v);
        if (!A.quit)
            draw();
        return true;
    }
    if (A.top != old)
        draw_page(true);
    return true;
}

static void pointer(const cz_ui_pointer_t *p)
{
    if (p->pan) {
        if (sideways(p->pan > 0 ? 1 : -1))
            draw();
    } else if (p->wheel) {
        int old = A.top;
        scroll_to(A.top - p->wheel * STEP);
        if (A.top != old)
            draw_page(true);
    } else if (p->pressed == CZ_PTR_BACK) {
        if (back())
            draw();
    } else if (p->pressed == CZ_PTR_FORWARD) {
        if (travel(1))
            draw();
    } else if (p->pressed == CZ_PTR_LEFT && p->y >= CZ_UI_APP_Y && p->y < CZ_UI_APP_Y + WEB_H) {
        int x = p->x + A.left, i = link_at(x, p->y - CZ_UI_APP_Y + A.top);
        if (web_js_running()) {
            web_js_click((web_click_t){ -1, p->x, p->y - CZ_UI_APP_Y });
        } else {
            int y = p->y - CZ_UI_APP_Y + A.top;
            if (i >= 0 && web_form_is_control(A.v->links[i].info))
                web_form_press((int)A.v->links[i].id, x, y);
            else if (i >= 0)
                follow(i);
            else
                web_form_press_at(x, y);
            draw();
        }
    }
}

static void run(void *arg)
{
    memset(&A, 0, sizeof A);
    A.sel = -1;
    A.images = cz_setting_get_int("web.images", 1) != 0;
    A.layers = cz_setting_get_int("web.layers", 1) != 0;
    A.need = 3;
    cz_ui_set_title("Web");
    A.v = web_engine_start();
    if (!A.v) {
        ak_message("Web", "Out of memory.");
        return;
    }
    cz_ui_set_pointer(true);
    cz_ui_set_window_max(true);                      /* on a monitor: all of it for the page, */
    cz_ui_set_reflow(true);
    cz_ui_set_lcd_panel(true);                       /* and the LCD for what one wants to know about it */
    fit();
    web_state_open();
    web_cached_open();
    visit("web:start", true);
    draw();
    if (arg) {
        visit(arg, true);
        draw();
    }
    near();
    while (!A.quit) {
        cz_ui_event_t ev;
        int type = cz_ui_get_event(&ev, -1);
        if (type == CZ_UI_EV_QUIT)
            break;
        if (type == CZ_UI_EV_REDRAW && !fit()) {
            show();
            lcd(NULL, true);
        } else if (type == CZ_UI_EV_REDRAW) {
            draw();
        } else if (type == CZ_UI_EV_POINTER)
            pointer(&ev.ptr);
        else if (type == CZ_UI_EV_KEY && !web_form_key(&ev.key) && !key(&ev.key))
            break;
        if (!look())
            break;
        if (fit())                                   /* a REDRAW may have come while something was loading */
            draw();
        near();
        shell_saves();
    }
    web_save_answer(NULL, 0, &A.quit);
    web_layer_leave();
    web_layer_gone();
    web_form_end();
    web_js_stop();
    web_engine_stop();
    web_state_close();
    web_cached_close();
}

/* A server that says nothing can hold an app that was told to quit longer than gui/ui waits before it starts
 * the next one. There is one page and one engine, so the next one waits for it. */
static void web_main(void *arg)
{
    web_read_leave();
    if (!cz_mutex_trylock(&web_alone)) {
        ak_busy("Web", "Closing the page before this one...", -1, 0);
        cz_gfx_present();
        cz_mutex_lock(&web_alone);
    }
    if (!cz_ui_should_quit())
        run(arg);
    cz_mutex_unlock(&web_alone);
    web_ask_go();
}

CZ_APP(web, .title = "Web", .glyph = 'W', .color = CZ_RGB(60, 110, 220), .main = web_main, .flags = CZ_APP_F_RAW_HOME);

static int cmd_web(cz_tty_t *tty, int argc, char **argv)
{
    int rc = argc > 1 && (!strcmp(argv[1], "markdown") || !strcmp(argv[1], "jpeg")) ? web_save_shell(tty, argc, argv)
           : argc > 1 && (!strcmp(argv[1], "cookies") || !strcmp(argv[1], "forget")) ? web_state_shell(tty, argc, argv)
           : argc > 1 && !strcmp(argv[1], "read") ? web_read_shell(tty, argc, argv) : argc == 2 ? -1 : 2;
    if (rc == 2)
        cz_tty_printf(tty, "usage: web ADDRESS | web read ADDRESS [links] | web markdown [main] [FILE] | web jpeg [view] [FILE] | web cookies | web forget [SITE]\n");
    if (rc >= 0)
        return rc;
    cz_app_quit("web");                              /* an open one starts again */
    web_url_of_text(argv[1], pending, sizeof pending);
    rc = cz_app_launch("web", pending);
    if (rc < 0)
        cz_tty_printf(tty, "web: %s\n", strerror(-rc));
    return rc < 0;
}
CZ_SHELL_CMD(web, "web ADDRESS - open a page in the Web app; web read ADDRESS: print its text; web markdown|jpeg [FILE]: save it; web cookies: sites that have some; web forget [SITE]", cmd_web);
#endif
