/* The web view's parts: fetch.c fetches, engine.c runs the page renderer (Blood),
 * web.c is the app.  See docs/modules/web.md. */
#pragma once
#include <cz/types.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <cz/gfx.h>

#define WEB_URL_MAX 2048
/* What of a page is shown at once, in its own pixels: 320x147 on the LCD, above the key line; what the window has room for on
 * a monitor.  dots: how many of the frame's pixels one of them has in each direction.  Only web_engine_size() changes it. */
#define WEB_KEYS_H  11
typedef struct { int w, h, dots; } web_screen_t;
extern web_screen_t web_screen;
#define WEB_W       (web_screen.w)
#define WEB_H       (web_screen.h)

/* ---- fetch.c ---- */
enum { WEB_LOAD_PAGE = 0, WEB_LOAD_SHEET, WEB_LOAD_IMAGE, WEB_LOAD_FONT,   /* as in blood/session.blood */
       WEB_LOAD_SCRIPT, WEB_LOAD_MODULE, WEB_LOAD_JSON, WEB_LOAD_WEBFONT /* the last three by the rules of CORS */,
       WEB_LOAD_NEAR /* only for czweb_want() */ };
typedef struct {
    u8    *data;                 /* cz_malloc'd */
    size_t len;
    int    status;               /* HTTP, or 0 */
    char   charset[32];
    char   url[WEB_URL_MAX];     /* after redirects */
    bool   picture;              /* the page is only a frame around one */
    bool   posted;               /* the answer to a form that was sent as POST, no redirect made it a GET */
    bool   no_eval;              /* its Content-Security-Policy forbids code from text */
} web_res_t;
struct web_go;                   /* load.h: how, and what stops it */
/* What `url` holds, as `kind`.  `from`: the page that asks, NULL for the user.  0, or -CZ_E* with a text for people in
 * err.  Everything but load.c calls web_load(). */
int  web_fetch(const char *url, int kind, const char *from, const struct web_go *go, web_res_t *r, char *err, size_t errn);
/* Who opens the next page (WEB_LOAD_PAGE), set before WEB_OP_FETCH and empty again after it.  from: the page with
 * the link, NULL for a person; it decides about SameSite cookies and Referer.  method NULL is GET; with one:
 * type and body (not copied). */
typedef struct { const char *from, *method, *type; const void *body; size_t len; int cache; /* WEB_CACHE_* */ } web_nav_t;
extern web_nav_t web_nav;
/* fetch() of a page at `from`: any answer (r->data, r->len), if the site lets the page read it.  headers: more of
 * them for the request, "Name: value\r\n" each.  *answer (cz_free it): status, address, "basic", "cors", "opaque" or
 * "opaqueredirect" in lines, then the headers that the page may see. */
enum { WEB_DATA_SAME_ORIGIN = 2, WEB_DATA_NO_REDIRECT = 4, WEB_DATA_MANUAL = 8 /* redirects are not followed */,
       WEB_DATA_OMIT = 16, WEB_DATA_INCLUDE = 32 /* credentials; neither: same-origin */, WEB_DATA_OPAQUE = 64 /* mode no-cors */,
       WEB_DATA_KEEP = 128 /* goes on when the page is left */ };
#define WEB_BODY_MAX (1u << 20)
typedef struct { const char *url, *method, *headers; const void *body; size_t len; int flags; char policy; /* web_referrer() */ } web_ask_t;
int  web_fetch_data(const web_ask_t *q, const char *from, const struct web_go *go, web_res_t *r, char **answer, char *err, size_t errn);
/* What someone typed, as an address. */
void web_url_of_text(const char *text, char *url, size_t n);
/* May a page at `from` lead to or use `url`? */
bool web_allowed(const char *from, const char *url);
/* Are both of one web site?  (No for files.) */
bool web_same_site(const char *a, const char *b);

/* ---- font.c ---- */
/* The kernel's bitmap fonts as a TrueType file.  cz_free it; NULL: no memory. */
enum { WEB_FONT_LATIN = 0, WEB_FONT_LATIN_BOLD, WEB_FONT_JAPANESE };
u8 *web_font(int which, size_t *len);

/* ---- engine.c ---- */
enum { WEB_OP_QUIT = 0, WEB_OP_OPEN, WEB_OP_DRAW, WEB_OP_IMAGES, WEB_OP_FIND, WEB_OP_FRESH, WEB_OP_DOM,
       WEB_OP_FETCH /* gets the page for WEB_OP_OPEN; the old one stays */, WEB_OP_FONTS /* those that .fonts counts */,
       WEB_OP_NEAR /* pictures near top: takes those that have come, asks for the others, does not wait */, WEB_OP_SLIDE /* web_engine_slide() */,
       WEB_OP_SIZE /* web_engine_size() */ };
typedef struct { u32 id, url; i32 x, y, w, h; u32 info; } web_link_t;   /* url: offset into .strings; "": only scripts know; info: WEB_FORM_INFO */
typedef struct {
    int   rc;                    /* of the last command: 0, -CZ_E* (see err; the old page stays unless !loaded) */
    char  err[160];
    bool  loaded;                /* there is a page */
    bool  picture;
    bool  posted, no_eval;       /* as in web_res_t */
    int   status;
    char  url[WEB_URL_MAX];      /* of the page, without a fragment */
    char  title[96];
    i32   height, at;            /* pixels; at: where the fragment leads, -1 */
    web_link_t *links;           /* pieces of links, one id after the other */
    int   nlinks, clinks;
    char *strings;
    size_t nstrings, cstrings;
    u16  *frame;                 /* WEB_W x WEB_H, times .dots each, after WEB_OP_DRAW */
    char  doing[80];             /* what it is waiting for */
    int   fonts;                 /* the page wants so many fonts of its own */
    i32   width;                 /* pixels: more than WEB_W if the page can be moved sideways */
    int   slides;                /* so many boxes on it can (blood/slides.blood) */
    bool  slid;                  /* the last WEB_OP_SLIDE has moved one */
    int   arrived;               /* with WEB_OP_NEAR: 1 pictures to draw, 2 and WEB_OP_FRESH first, -1 nothing before a WEB_OP_FRESH */
} web_view_t;

/* One engine at a time.  Its thread owns the view while a command runs. */
web_view_t *web_engine_start(void);
void web_engine_stop(void);
void web_engine_run(int op, u32 top, const char *url);
/* Another screen.  A page stays and is laid out for it.  false: no memory, nothing has changed. */
bool web_engine_size(int w, int h, int dots);
/* WEB_OP_DRAW.  moved: the page is as it was at the last one and only `top` is another: then the frame is moved, and
 * only what comes into sight is painted. */
void web_engine_draw(u32 top, bool moved);
void web_engine_left(int left);           /* the column that the next commands begin at */
enum { WEB_SLIDE_LEFT = 0, WEB_SLIDE_RIGHT, WEB_SLIDE_SHOW };
void web_engine_slide(int how, u32 top, int node);       /* WEB_OP_SLIDE; node: the one to show, or that is chosen (-1) */
bool web_engine_wait(int timeout_ms);     /* true once the command is done */
void web_engine_cancel(void);             /* the command ends early, if it is loading */
/* For the code of the renderer, on any core (cz/away.h). */
void web_engine_look(void);               /* now and then: let others run, or change the core */
void web_engine_home(void (*fn)(void *), void *arg);     /* fn(arg) on core 0 */
void web_engine_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));    /* a line for the log */
/* One operation of blood/dom.blood, from any thread but the engine's; waits for a command that
 * runs.  *text stays until the next one.  WEB_DOM_LOST: there is no page any more. */
int  web_engine_dom(u32 op, u32 a, u32 b, u32 c, const char *s, size_t sn, const char *t, size_t tn,
                    const char **text, size_t *n);
#define WEB_DOM_LOST (-100)
enum { WEB_DOM_GET = 2, WEB_DOM_QUERY = 11, WEB_DOM_AT = 21, WEB_DOM_RESOLVE = 23, WEB_DOM_PAINT = 24, WEB_DOM_PUT = 28, WEB_DOM_PICTURE = 29,
       /* blood/forms.blood */
       WEB_FORM_INFO = 32, WEB_FORM_VALUE, WEB_FORM_PUT, WEB_FORM_CHECK, WEB_FORM_PICK, WEB_FORM_OPTIONS, WEB_FORM_FOCUS, WEB_FORM_STATE,
       WEB_FORM_SELECT, WEB_FORM_SELECTED, WEB_FORM_EDIT, WEB_FORM_POINT, WEB_FORM_RELATED, WEB_FORM_ELEMENTS, WEB_FORM_DATA, WEB_FORM_VALID,
       WEB_DOM_LAST = WEB_FORM_VALID };
#define WEB_DOM_CHANGES ((1u << 3) | (1u << 4) | (1u << 7) | (1u << 9) | (1u << 10) | (1u << 20) | (1u << WEB_DOM_PICTURE) | \
                         (1ull << WEB_FORM_CHECK) | (1ull << WEB_FORM_PICK))
/* The same elements in the same places (after WEB_FORM_FOCUS unless it says 2). */
#define WEB_DOM_PAINTS  ((1ull << WEB_FORM_PUT) | (1ull << WEB_FORM_FOCUS) | (1ull << WEB_FORM_SELECT) | (1ull << WEB_FORM_EDIT) | (1ull << WEB_FORM_POINT))
#define WEB_DOM_TEXTS   ((1u << 0) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 11) | (1u << 14) | (1u << 18) | (1u << 19) | (1u << 23) | \
                         (1u << 25) | (1u << 27) | (1u << WEB_DOM_PICTURE) | (1u << 30) | (1u << 31) | \
                         (1ull << WEB_FORM_VALUE) | (1ull << WEB_FORM_OPTIONS) | (1ull << WEB_FORM_SELECTED) | (1ull << WEB_FORM_ELEMENTS) | \
                         (1ull << WEB_FORM_DATA) | (1ull << WEB_FORM_VALID))
/* The same, for apis.js: blood/apis.blood; the last two are js.c's own. */
enum { WEB_API_CSS = 160, WEB_API_MEDIA, WEB_API_TEXT_AT, WEB_API_DOCTYPE, WEB_API_PARSE, WEB_API_BOX, WEB_API_EDITS, WEB_API_WATCH,
       /* for sheets.js; 168 and 169 are below, 170 is prof.c's */ WEB_API_SHEET = 171, WEB_API_SHEET_TEXT };
const char *web_engine_url(void);
/* blood/save.blood.  The answer is the caller's: cz_free it (NULL: none). */
enum { WEB_SAVE_MARKDOWN = 168 /* a = 1: the main part */, WEB_SAVE_JPEG /* b rows from a on, and from the column of web_engine_left(); answers the height of the page */ };
int  web_engine_save(u32 op, u32 a, u32 b, char **data, size_t *n);

/* ---- ask.c ---- */
bool web_ask_ready(void);                 /* ZClaw is there */
bool web_ask(const web_view_t *v);        /* key A: a question about the page.  true: the app is to close and to call web_ask_go() */
void web_ask_go(void);                   /* sends it, if there is one */

/* ---- read.c: a page without a window (cz/web.h) ---- */
bool web_reading(void);                   /* a reader has it */
void web_read_leave(void);                /* the app wants it: that ends soon */
void web_tell(void);                      /* something is new for whoever has it */
bool web_read_may(const char *url);       /* false: a reader may not ask this address; may wait for DNS */
int  web_read_shell(struct cz_tty *tty, int argc, char **argv);       /* web read ADDRESS [links] */

/* ---- save.c ---- */
enum { WEB_SAVE_TEXT = 1, WEB_SAVE_MAIN, WEB_SAVE_PAGE, WEB_SAVE_VIEW };
bool web_save_menu(int *what);
void web_save(const web_view_t *v, int what, u32 top, bool *quit);      /* says how it went; draw() after it */
int  web_save_asked(void);                /* by the shell: WEB_SAVE_*, else 0.  Then web_save_answer(), NULL: no page */
void web_save_answer(const web_view_t *v, u32 top, bool *quit);
/* The text of a script; cz_free it.  NULL: none.  from (WEB_URL_MAX): its address after redirects. */
u8  *web_engine_script(const char *url, int kind, const volatile bool *cancel, size_t *n, char *from);
void web_engine_rename(const char *url);  /* the page shown has another address now, of the same origin */
/* posix.c */
bool web_engine_reset(void);              /* the library as new, its memory freed; false: out of memory */
size_t web_engine_mapped(void);           /* bytes the renderer holds */
void web_engine_limit(size_t bytes);      /* how many it may */

/* ---- gl.c: getContext("webgl") of the page's canvases, on the scripts' thread ---- */
typedef struct web_reply { const char *text; size_t len; double number; i32 kind; } web_reply_t;    /* as in page.rs */
enum { WEB_NUMBER = 0, WEB_TEXT, WEB_NOTHING };
enum { WEB_GL_NEW = 113, WEB_GL_RUN, WEB_GL_DATA, WEB_GL_ASK, WEB_GL_READ, WEB_GL_SHOW };     /* as in webgl.js and page.rs */
void web_gl_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out);
void web_gl_canvas_changed(void);
void web_gl_shown(void);         /* the app takes the picture: the next frame starts empty */
void web_gl_end(void);           /* the page goes: all contexts too */
#define WEB_GL_SIDE 512                  /* the largest picture, each way */
typedef struct {
    int node, w, h, page_w;      /* page_w: as the page gets it, up to 7 less */
    bool straight;               /* px4 is not multiplied with alpha */
    const u16 *px;               /* one of them */
    const u32 *px4;              /* RGBA, the red one lowest */
} web_gl_picture_t;
bool web_gl_last(web_gl_picture_t *p);   /* the only canvas with WebGL, and it has been shown; px or px4 only says which */
void web_gl_kept(u32 *to);               /* its picture as the page got it: page_w x h, RGBA */
void web_gl_tame(u32 *px, int n, bool straight);
bool web_gl_putting(void);               /* what goes to the page now is from here */

/* ---- layer.c: the picture of WebGL as a layer of the display ---- */
bool web_layer_start(int top, int left, void (*paint)(cz_gfx_t *to));     /* paint: the page of the last draw, into the target `to`.  false: draw() */
bool web_layer_live(void);               /* and pictures still go there */
bool web_layer_on(void);                 /* leave() before the page is painted */
u32  web_layer_leave(void);              /* the page has the last picture again; how long it was one, ms.  It is seen until the next present */
void web_layer_gone(void);               /* after that */
bool web_layer_show(const web_gl_picture_t *p);      /* false: put it into the page */

/* ---- prof.c: setting web.profile ---- */
enum { WEB_PROF_FIRST = 256, WEB_PROF_ENGINE = 256, WEB_PROF_BUILTINS, WEB_PROF_PAGE_JS, WEB_PROF_COMPILE, WEB_PROF_RUN, WEB_PROF_MODULE_COMPILE,
       WEB_PROF_MODULE_RUN, WEB_PROF_JOBS, WEB_PROF_TURNS, WEB_PROF_END };       /* as in page.rs; below: operations of web_js_host */
#define WEB_PROF_SAY 170                 /* console.timeStamp() */
void web_prof_start(void);
void web_prof_stop(void);
u64  web_prof_begin(void);               /* 0: off */
void web_prof_end(int what, u64 t0);     /* nested ones count twice */
void web_prof_pause(u64 us);             /* others had the CPU */
void web_prof_switch(void);              /* the renderer's thread is asked */
void web_prof_gc(u32 n, u64 us);
/* The stages of a frame, on whichever thread: the log adds up the time from one to the next. */
enum { WEB_AT_TURN, WEB_AT_TURN_END, WEB_AT_GL, WEB_AT_GL_END, WEB_AT_COPY, WEB_AT_PUT, WEB_AT_LOOK, WEB_AT_DRAW, WEB_AT_PIXELS, WEB_AT_DRAWN,
       WEB_AT_PRESENT, WEB_AT_SHOWN, WEB_AT_END };
void web_prof_at(int stage);
void web_prof_say(const char *name, size_t n);

/* ---- state.c: cookies, the pages visited, what pages store ---- */
struct web_reply;
struct cz_tty;
int  web_state_shell(struct cz_tty *tty, int argc, char **argv);      /* web cookies, web forget [SITE] */
int  web_save_shell(struct cz_tty *tty, int argc, char **argv);       /* save.c: web markdown, web jpeg */
void web_state_open(void);       /* the app starts */
void web_state_close(void);      /* it ends: to the card */
void web_state_tick(void);       /* after an event: to the card, if the last time was a minute ago */
/* The Cookie header's value for a request (cz_free it), NULL for none; and the Set-Cookie lines of an answer.
 * from: the page that asks, for a form the one it is on; NULL: a person */
char *web_cookies_for(const char *url, const char *from, const char *method);
void web_cookies_from(const char *url, const char *headers, const char *from, const char *method);
/* The pages visited.  Entries with the same `doc` are one loaded page (pushState, fragments). */
#define WEB_VISITS 32
typedef struct {
    char *url, *state, *from;
    int top;
    u32 doc, id;
    bool manual;
    bool posted;                 /* the answer to a form */
    char *request;               /* to send it again, as web_app_send() gets it; NULL: too large */
    size_t n;
} web_visit_t;
enum { WEB_ADD = 0, WEB_REPLACE, WEB_RELOAD };
web_visit_t *web_visit(int delta);           /* 0: the one shown; NULL: none there */
/* After the one shown, or in its place; state is taken over (cz_malloc'd). */
bool web_visit_add(const char *url, const char *from, char *state, bool same_doc, bool replace);
bool web_visit_go(u32 id);                   /* false: it is gone */
bool web_visit_move(const char *url);        /* the one shown has another address */
void web_visit_posted(const char *request, size_t n);      /* the one shown answers this form (copied); NULL: none */
/* What scripts want of it, once each: how the next address is opened, history.go(n), a fragment to scroll to. */
int  web_want_how(void);
int  web_want_travel(void);
bool web_want_place(void);
void web_travelled(const char *old);         /* the page shown went from there to web_visit(0) without loading */
enum { WEB_STATE = 140, WEB_STATE_BODY, WEB_STATE_LAST = 159 };      /* as in state.js and page.rs */
void web_state_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, struct web_reply *out);
void *web_state_body(size_t *n);             /* that of the next request (cz_free it), NULL: none */

/* ---- js.c: the scripts of the page shown ---- */
void web_js_travelled(void);     /* popstate is due */
void web_js_scrolled(int top);   /* by the app, for the page */
/* What page.rs calls; gl.c puts its pictures on the page this way. */
void web_js_host(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out);
int  web_js_poll(void);          /* yields if it is time; 1: stop */
void web_js_yield(void);         /* on the scripts' thread; the time of the others does not count */
enum { WEB_NEWS_PAGE = 1, WEB_NEWS_CANVAS = 2, WEB_NEWS_GL = 4 /* only a new picture of WebGL */ };
typedef struct { int id, x, y; } web_click_t;      /* id: of a web_link_t, or -1 for the place on the screen */
enum { WEB_JS_SLOW = 1, WEB_JS_PAGE, WEB_JS_FAILED, WEB_JS_BLANK /* they failed and emptied it */ };
typedef struct {
    int  changed;                /* the page: draw; & WEB_NEWS_PAGE: WEB_OP_FRESH before that */
    int  top, left;              /* scroll there, or -1 */
    int  why;                    /* they were stopped: WEB_JS_* */
    char go[WEB_URL_MAX];        /* open this */
    char say[120];               /* alert() */
} web_js_news_t;
bool web_js_enabled(void);
bool web_js_no_eval(void);       /* the server's Content-Security-Policy; those in the page come to page.js */
void web_js_start(void);         /* after WEB_OP_OPEN */
void web_js_stop(void);          /* before the page goes; no command may be running */
bool web_js_running(void);
bool web_js_resting(void);       /* they wait for a timer, an event or a file */
bool web_js_click(web_click_t e);
/* Kinds 3 to 7 of what page.js is told (1: a click, 2: an error).  False: no script runs, or it is too busy. */
enum { WEB_JS_KEY = 3 /* code, CZ_MOD_* | action << 8, character */, WEB_JS_CHANGED /* a control: by a window of the app */,
       WEB_JS_TEXT /* from the input method */, WEB_JS_LEAVE /* nothing has the focus any more */,
       WEB_JS_SIZE /* web_screen is another one */ };
bool web_js_event(int kind, i32 a, i32 b, i32 c);
bool web_js_text(const char *text);
int  web_js_wants(void);         /* 1: keys, 2: also when they are released */
/* What forms.js asks of the app since the last time: a key that the page has no use for; a control that needs a
 * window (-1: none); a request to send (cz_free it), as WEB_FORM_DATA makes it. */
bool web_js_key(cz_key_event_t *k);
int  web_js_asked(void);
char *web_js_request(size_t *n, bool *secret);
void web_js_look(web_js_news_t *n, int top);       /* after every event: what they want since the last look */
void web_js_view(int top, bool loaded);            /* after drawing: scrolled there; or with other pictures */
bool web_js_rest(void);          /* in a long drawing, on the renderer's thread: yields; true: give up */

/* ---- forms.c: forms and the keyboard; all on the app's thread ---- */
bool web_form_key(const cz_key_event_t *k);        /* any key; true: the page or its form had a use for it, or will say so */
void web_form_press(int id, int x, int y);         /* a control, when no script runs; x, y on the page; y -1: by a key */
void web_form_press_at(int x, int y);              /* where no control is */
void web_form_look(void);                          /* who has the focus now? */
void web_form_news(void);                          /* what the scripts want done */
void web_form_open(void);                          /* a page has come */
void web_form_leave(void);                         /* takes the focus away */
void web_form_end(void);
void web_form_place_ime(void);
int  web_form_focus(void);                         /* a node, or -1 */
bool web_form_typing(void);
bool web_form_is_control(u32 info);
const char *web_form_hint(u32 info, bool chosen);  /* for the key line; chosen: among the links, without the focus */
/* web.c, for forms.c */
void web_app_draw(bool fresh);                     /* fresh: what is where may be different */
int  web_app_top(void);
int  web_app_left(void);
int  web_app_chosen(void);                         /* the node of the link or control chosen, or -1 */
void web_app_focus(int id, int x, int y, int h, bool other);     /* the focus or its caret has moved */
void web_app_send(const char *request, size_t n, bool secret);
