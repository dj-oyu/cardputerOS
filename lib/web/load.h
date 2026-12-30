/* Loading for the Web app: load.c has several requests under way at once, cachefile.c the HTTP cache. */
#pragma once
#include <cz/kernel.h>
#include "cache.h"
#include "web.h"

/* What a request in fetch.c goes by. */
typedef struct web_go {
    volatile bool cancel;
    int cache;                   /* WEB_CACHE_* */
    size_t *room;                /* bytes that the page may still load, or NULL */
    const web_nav_t *nav;        /* of a page */
} web_go_t;

extern cz_mutex_t web_alone;     /* read.c: who has the engine, the app or a reader */

/* ---- load.c ---- */
/* As web_fetch(), on a thread of its own, or what web_load_want() has fetched before.  Ends at once when *cancel is set
 * and web_load_wake() called. */
int  web_load(const char *url, int kind, const char *from, const volatile bool *cancel, web_res_t *r, char *err, size_t errn);
void web_load_wake(void);
bool web_load_busy(void);        /* something other than pictures is on its way */
void web_load_page(void);        /* another page is shown, or none: what the old one was loading ends */
/* Starts to load a file that web_load() will be asked for.  adopt: the one that is on its way already will do. */
int  web_load_want(const char *url, int kind, const char *from, bool adopt, bool tell);
/* A picture that is nearly in sight.  1: web_load() has it at once; 0: it is on its way, and the app's thread is woken once
 * it is there and web_load_near_news() true; -1: not now. */
int  web_load_near(const char *url, const char *from);
bool web_load_near_news(void);           /* some have come since the last call */
/* For js.c: event 180 of page.js, and the operations 180-189 of loads.js. */
enum { WEB_LOAD_EVENT = 180, WEB_LOAD_ASK = 180, WEB_LOAD_TAKE, WEB_LOAD_DROP, WEB_LOAD_WANT, WEB_LOAD_IMPORTS, WEB_LOAD_LAST = 189 };
bool web_load_waits(void);               /* there is one for web_load_told() */
bool web_load_told(i32 *ev);
void web_load_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out);
/* A script that has arrived and was not asked for yet, once each: name is what the engine will call it.  f NULL: is there
 * one?  All of it is good until the caller waits. */
typedef struct { const char *name; const u8 *data; size_t n; bool module; } web_arrived_t;
bool web_load_arrived(web_arrived_t *f, size_t min, size_t max);
/* ---- lib/oxide/ahead.inc ---- */
void web_ahead_arrived(void);    /* there is one */
void web_ahead_page(void);
/* js.c */
void web_js_wake(void);
void web_js_give(u8 *body, size_t n);        /* what web_js_body() answers; taken over */

/* ---- cachefile.c ---- */
void web_cached_open(void);      /* the app starts */
void web_cached_close(void);     /* it ends: to the card */
int  web_cached_forget(const char *site);    /* the shell; NULL: all */
/* One GET.  how: what else must be the same for the answer to be used.  *lines (the header lines, cz_malloc'd) may get
 * more to ask with. */
typedef struct { web_kept_t *kept; int found; char *key; i64 sent; } web_try_t;
void web_cached_look(web_try_t *t, const char *url, const char *from, const char *how, char **lines, int mode);
/* The server has answered.  True: 304, and t->kept is the answer. */
bool web_cached_answer(web_try_t *t, const char *lines, int mode, int status, const char *headers, const void *body, size_t len);
void web_cached_done(web_try_t *t);
void web_cached_changed(const char *url);
typedef struct { u32 used, asked, held; } web_cached_count_t;     /* from the cache; asked again, and it held */
extern web_cached_count_t web_cached_count;
