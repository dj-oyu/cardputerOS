/* The web view's parts: fetch.c fetches, engine.c runs the page renderer (Blood),
 * web.c is the app.  See docs/modules/web.md. */
#pragma once
#include <cz/types.h>
#include <cz/ui.h>
#include <cz/gfx.h>

#define WEB_URL_MAX 2048
#define WEB_W       CZ_LCD_WIDTH
#define WEB_H       (CZ_LCD_HEIGHT - 11 - CZ_UI_APP_Y)   /* above the key line */

/* ---- fetch.c ---- */
enum { WEB_LOAD_PAGE = 0, WEB_LOAD_SHEET, WEB_LOAD_IMAGE, WEB_LOAD_FONT,   /* as in blood/session.blood */
       WEB_LOAD_SCRIPT, WEB_LOAD_MODULE, WEB_LOAD_JSON };    /* the last two by the rules of CORS */
typedef struct {
    u8    *data;                 /* cz_malloc'd */
    size_t len;
    int    status;               /* HTTP, or 0 */
    char   charset[32];
    char   url[WEB_URL_MAX];     /* after redirects */
    bool   picture;              /* the page is only a frame around one */
} web_res_t;
/* What `url` holds, as `kind`.  `from`: the page that asks, NULL for the user.  `*cancel` stops
 * it.  0, or -CZ_E* with a text for people in err. */
int  web_fetch(const char *url, int kind, const char *from, const volatile bool *cancel, web_res_t *r,
               char *err, size_t errn);
/* fetch() of a page at `from`: any answer (r->data, r->len), if the site lets the page read it.  headers: more of
 * them for the request, "Name: value\r\n" each.  *answer (cz_free it): status, address, "basic" or "cors" in
 * lines, then the headers that the page may see. */
enum { WEB_DATA_HEAD = 1, WEB_DATA_SAME_ORIGIN = 2, WEB_DATA_NO_REDIRECT = 4 };
int  web_fetch_data(const char *url, const char *headers, int flags, const char *from, const volatile bool *cancel,
                    web_res_t *r, char **answer, char *err, size_t errn);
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
       WEB_OP_FETCH /* gets the page for WEB_OP_OPEN; the old one stays */ };
typedef struct { u32 id, url; i32 x, y, w, h; } web_link_t;   /* url: offset into .strings; "": only scripts know */
typedef struct {
    int   rc;                    /* of the last command: 0, -CZ_E* (see err; the old page stays unless !loaded) */
    char  err[160];
    bool  loaded;                /* there is a page */
    bool  picture;
    int   status;
    char  url[WEB_URL_MAX];      /* of the page, without a fragment */
    char  title[96];
    i32   height, at;            /* pixels; at: where the fragment leads, -1 */
    web_link_t *links;           /* pieces of links, one id after the other */
    int   nlinks, clinks;
    char *strings;
    size_t nstrings, cstrings;
    u16  *frame;                 /* WEB_W x WEB_H, after WEB_OP_DRAW */
    char  doing[80];             /* what it is waiting for */
} web_view_t;

/* One engine at a time.  Its thread owns the view while a command runs. */
web_view_t *web_engine_start(void);
void web_engine_stop(void);
void web_engine_run(int op, u32 top, const char *url);
bool web_engine_wait(int timeout_ms);     /* true once the command is done */
void web_engine_cancel(void);             /* the command ends early, if it is loading */
void web_engine_yield(void);              /* posix.c: let others run in a long computation */
/* One operation of blood/dom.blood, from any thread but the engine's; waits for a command that
 * runs.  *text stays until the next one.  WEB_DOM_LOST: there is no page any more. */
int  web_engine_dom(u32 op, u32 a, u32 b, u32 c, const char *s, size_t sn, const char *t, size_t tn,
                    const char **text, size_t *n);
#define WEB_DOM_LOST (-100)
enum { WEB_DOM_GET = 2, WEB_DOM_QUERY = 11, WEB_DOM_RESOLVE = 23, WEB_DOM_PAINT = 24, WEB_DOM_PUT = 28, WEB_DOM_PICTURE = 29, WEB_DOM_LAST = 31 };
#define WEB_DOM_CHANGES ((1u << 3) | (1u << 4) | (1u << 7) | (1u << 9) | (1u << 10) | (1u << 20) | (1u << WEB_DOM_PICTURE))
#define WEB_DOM_TEXTS   ((1u << 0) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 11) | (1u << 14) | (1u << 18) | (1u << 19) | (1u << 23) | \
                         (1u << 25) | (1u << 27) | (1u << WEB_DOM_PICTURE) | (1u << 30) | (1u << 31))
const char *web_engine_url(void);
/* The text of a script; cz_free it.  NULL: none.  from (WEB_URL_MAX): its address after redirects. */
u8  *web_engine_script(const char *url, int kind, const volatile bool *cancel, size_t *n, char *from);
/* web_fetch_data for the page shown. */
int  web_engine_data(const char *url, const char *headers, int flags, const volatile bool *cancel, web_res_t *r,
                     char **answer, char *err, size_t errn);
/* posix.c */
bool web_engine_reset(void);              /* the library as new, its memory freed; false: out of memory */
size_t web_engine_mapped(void);           /* bytes the renderer holds */
void web_engine_limit(size_t bytes);      /* how many it may */
u32  web_engine_longest_us(void);         /* the longest it kept the CPU since the last call */
void web_engine_ran(void);                /* the thread starts to compute */

/* ---- gl.c: getContext("webgl") of the page's canvases, on the scripts' thread ---- */
typedef struct { const char *text; size_t len; double number; i32 kind; } web_reply_t;    /* as in page.rs */
enum { WEB_NUMBER = 0, WEB_TEXT, WEB_NOTHING };
enum { WEB_GL_NEW = 113, WEB_GL_RUN, WEB_GL_DATA, WEB_GL_ASK, WEB_GL_READ, WEB_GL_SHOW };     /* as in webgl.js and page.rs */
void web_gl_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out);
void web_gl_shown(void);         /* the app takes the picture: the next frame starts empty */
void web_gl_end(void);           /* the page goes: all contexts too */

/* ---- js.c: the scripts of the page shown ---- */
/* What page.rs calls; gl.c puts its pictures on the page this way. */
void web_js_host(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out);
int  web_js_poll(void);          /* yields if it is time; 1: stop */
enum { WEB_NEWS_PAGE = 1, WEB_NEWS_CANVAS = 2 };
typedef struct { int id, x, y; } web_click_t;      /* id: of a web_link_t, or -1 for the place on the screen */
enum { WEB_JS_SLOW = 1, WEB_JS_PAGE, WEB_JS_FAILED, WEB_JS_BLANK /* they failed and emptied it */ };
typedef struct {
    int  changed;                /* the page: draw; & WEB_NEWS_PAGE: WEB_OP_FRESH before that */
    int  top;                    /* scroll there, or -1 */
    int  why;                    /* they were stopped: WEB_JS_* */
    char go[WEB_URL_MAX];        /* open this */
    char say[120];               /* alert() */
} web_js_news_t;
bool web_js_enabled(void);
void web_js_start(void);         /* after WEB_OP_OPEN */
void web_js_stop(void);          /* before the page goes; no command may be running */
bool web_js_running(void);
bool web_js_click(web_click_t e);
void web_js_look(web_js_news_t *n, int top);       /* after every event: what they want since the last look */
bool web_js_rest(void);          /* in a long drawing, on the renderer's thread: yields; true: give up */
