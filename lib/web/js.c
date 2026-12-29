/* The scripts of a page.  They run on a thread of their own in quickjs-oxide
 * (lib/oxide/page.rs) with page.js as their window and document.  This file
 * is everything they can call, and what may stop them. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/power_pm.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <stdio.h>
#include <string.h>
#include "load.h"

#ifdef CZ_OXIDE_SHELL
#define STACK_SIZE (1u << 20)
#define EVENTS     32
#define KEYS       8
#define LOG_LINES  60            /* of one page */

int oxide_page_run(size_t budget);        /* lib/oxide/shell.c */
const u8 *web_js_body(size_t *n);         /* for page.rs */
void web_js_body_done(void);

typedef web_reply_t reply_t;
enum { NUMBER = WEB_NUMBER, TEXT = WEB_TEXT, NOTHING = WEB_NOTHING };

static struct {
    bool running;
    bool resting;                /* a turn is over, the next has not begun */
    volatile bool stop;
    cz_sem_t wake, gone;
    struct { i32 v[4]; char *text; } ev[EVENTS];      /* kind and three numbers, as page.js gets them */
    int nev;
    int  wants;                  /* keys: web_js_wants() */
    cz_key_event_t key[KEYS];    /* back from the page */
    int  nkeys;
    int  asked;                  /* 1 + a control that needs a window of the app */
    char *request;               /* a form to send */
    size_t nrequest;
    bool secret;
    char *typed;                 /* the text of the event that page.js has now */
    int  changed;                /* WEB_NEWS_*: the app has not drawn it yet */
    int  dirty;                  /* since the last turn */
    int  why;                    /* WEB_JS_*, for the app */
    bool halt;                   /* why has been set */
    u64 woke;                    /* when the governor was last asked to look */
    bool travelled;              /* popstate is due */
    int  top, want_top;          /* scrolling; want_top: -1 */
    char go[WEB_URL_MAX], say[120];
    char *text, from[WEB_URL_MAX];    /* a loaded script, and where it came from in the end */
    u8  *body;                   /* of the last answer to fetch(), until page.rs has taken it */
    size_t nbody;
    int  lines;
    u64  t0;                     /* the scripts have the CPU since */
    u32  limit_us, ops;
    u32  edits;                  /* counts what may move elements: changes, loaded pictures, scrolling */
    bool watch, moved;           /* the page wants to know (apis.js); it has to look */
    u64  ops_us;
} J;

const u8 *web_js_body(size_t *n)
{
    *n = J.nbody;
    return J.body;
}

void web_js_body_done(void)
{
    cz_free(J.body);
    J.body = NULL;
    J.nbody = 0;
}

void web_js_give(u8 *body, size_t n)
{
    web_js_body_done();
    J.body = body;
    J.nbody = n;
}

void web_js_wake(void)
{
    if (J.running)
        cz_sem_post(&J.wake);
}

static void give_up(int why)
{
    J.why = why;
    J.halt = true;
}

static void work(void *arg)
{
    (void)arg;
    size_t mb = (size_t)CZ_MAX(4, CZ_MIN(cz_setting_get_int("web.script_mb", 64), 128));
    J.t0 = cz_time_us();
    u64 t = J.t0;
    web_prof_start();
    int rc = oxide_page_run(mb << 20);
    web_gl_end();
    web_prof_say("end", 3);
    web_prof_stop();
    if (rc && !J.halt && !J.stop)
        give_up(WEB_JS_FAILED);
    CZ_LOGI("web", "scripts end: %s, %u page operations, %u ns each, %u ms", J.halt ? "stopped" : "closed",
            (unsigned)J.ops, J.ops ? (unsigned)(J.ops_us * 1000 / J.ops) : 0, (unsigned)((cz_time_us() - t) / 1000));
    cz_free(J.text);
    cz_free(J.typed);
    J.text = J.typed = NULL;
    web_js_body_done();
    J.changed |= J.dirty;                /* also what a stopped script had done */
    J.running = false;
    web_tell();
    cz_sem_post(&J.gone);
}

static bool page_has(const char *selector)
{
    const char *text;
    size_t n;
    return web_engine_dom(WEB_DOM_QUERY, 0, 1, 0, selector, strlen(selector), NULL, 0, &text, &n) == 0 && n > 0;
}

bool web_js_enabled(void) { return cz_setting_get_int("web.scripts", 1) != 0; }

void web_js_start(void)
{
    if (!web_js_enabled() || !page_has("script, [onclick], [onload]"))
        return;
    memset(&J, 0, sizeof J);
    cz_sem_init(&J.wake, 0);
    cz_sem_init(&J.gone, 0);
    J.want_top = -1;
    J.limit_us = (u32)CZ_MAX(1, CZ_MIN(cz_setting_get_int("web.script_seconds", 10), 60)) * 1000000u;
    J.running = true;
    if (!cz_thread_create("webjs", work, NULL, STACK_SIZE, CZ_PRIO_LOW))
        J.running = false;
}

void web_js_stop(void)
{
    if (!J.gone.count && !J.running)
        return;
    J.stop = true;
    web_load_wake();
    cz_sem_post(&J.wake);
    cz_sem_wait(&J.gone, -1);
    while (J.nev)
        cz_free(J.ev[--J.nev].text);
    cz_free(J.request);
    memset(&J, 0, sizeof J);
}

bool web_js_running(void) { return J.running; }
bool web_js_resting(void) { return J.resting || !J.running; }

static bool event(int kind, i32 a, i32 b, i32 c, char *text)
{
    if (!J.running || J.nev == EVENTS)
        return false;
    J.ev[J.nev].v[0] = kind;
    J.ev[J.nev].v[1] = a;
    J.ev[J.nev].v[2] = b;
    J.ev[J.nev].v[3] = c;
    J.ev[J.nev++].text = text;
    cz_sem_post(&J.wake);
    return true;
}

bool web_js_click(web_click_t e) { return event(1, e.id, e.x, e.y, NULL); }
bool web_js_event(int kind, i32 a, i32 b, i32 c) { return event(kind, a, b, c, NULL); }

bool web_js_text(const char *text)
{
    char *t = J.running ? strdup(text) : NULL;
    if (t && event(WEB_JS_TEXT, 0, 0, 0, t))
        return true;
    cz_free(t);
    return false;
}

int web_js_wants(void) { return J.running ? J.wants : 0; }

bool web_js_key(cz_key_event_t *k)
{
    if (!J.nkeys)
        return false;
    *k = J.key[0];
    memmove(J.key, J.key + 1, sizeof J.key[0] * (size_t)--J.nkeys);
    return true;
}

int web_js_asked(void)
{
    int id = J.asked - 1;
    J.asked = 0;
    return id;
}

char *web_js_request(size_t *n, bool *secret)
{
    char *r = J.request;
    *n = J.nrequest;
    *secret = J.secret;
    J.request = NULL;
    return r;
}

/* What the app shows now.  loaded: with other pictures.  A page that watches its elements or the scrolling gets a turn. */
void web_js_view(int top, bool loaded)
{
    if (!J.running || (top == J.top && !loaded))
        return;
    J.top = top;
    J.edits++;
    if (J.watch) {
        J.moved = true;
        cz_sem_post(&J.wake);
    }
}

void web_js_travelled(void)
{
    J.travelled = J.running;
    if (J.running)
        cz_sem_post(&J.wake);
}

void web_js_scrolled(int top) { web_js_view(top, false); }

void web_js_look(web_js_news_t *n, int top)
{
    memset(n, 0, sizeof *n);
    web_js_view(top, false);
    n->changed = J.changed;
    if (n->changed)
        web_prof_at(WEB_AT_LOOK);
    n->top = J.want_top;
    if (!J.running && !J.gone.count)
        n->top = -1;
    snprintf(n->go, sizeof n->go, "%s", J.go);
    snprintf(n->say, sizeof n->say, "%s", J.say);
    n->why = J.why;
    J.why = 0;
    J.changed = 0;
    J.want_top = -1;
    J.go[0] = J.say[0] = 0;
    if (n->changed) {
        web_gl_shown();
        cz_sem_post(&J.wake);
    }
}

/* ---- called by page.rs, on the scripts' thread ---- */
/* The others have the CPU: that is not the scripts' time. */
void web_js_yield(void)
{
    u64 t = cz_time_us();
    cz_yield();
    t = cz_time_us() - t;
    J.t0 += t;
    web_prof_pause(t);
}

int web_js_poll(void)
{
    if (J.stop || J.halt)
        return 1;
    if (cz_should_yield())
        web_js_yield();
    const u64 now = cz_time_us(), ran = now - J.t0;
    if (ran > 5000 && now - J.woke > 300000) {     /* the governor may look once a second only */
        J.woke = now;
        cz_pm_work_starts();
    }
    if (ran > J.limit_us)
        give_up(WEB_JS_SLOW);
    return J.stop || J.halt;
}

bool web_js_rest(void) { return J.running && web_js_poll(); }

/* The end of a turn.  0: a timer is due, or look again; 1: *ev is an event; -1: the end.
 * Timers wait until the app has drawn what the last turn did and while the display is off. */
int web_js_idle(i32 ms, i32 *ev)
{
    web_prof_at(WEB_AT_TURN_END);
    if (J.dirty) {
        J.changed |= J.dirty;
        web_tell();
        J.dirty = 0;
    }
    u64 due = cz_time_us() + (u64)CZ_MAX(ms, 0) * 1000;
    int rc = 0;
    for (;;) {
        if (J.stop || J.halt) {
            rc = -1;
            break;
        }
        if (J.nev) {
            memcpy(ev, J.ev[0].v, sizeof J.ev[0].v);
            cz_free(J.typed);
            J.typed = J.ev[0].text;
            memmove(J.ev, J.ev + 1, sizeof J.ev[0] * (size_t)--J.nev);
            rc = 1;
            break;
        }
        if (web_load_told(ev)) {
            rc = 1;
            break;
        }
        if (J.travelled) {
            J.travelled = false;
            ev[0] = WEB_STATE;
            rc = 1;
            break;
        }
        bool held = J.changed || (!cz_display_is_on() && !web_reading());
        if (J.moved && !held) {
            J.moved = false;
            break;
        }
        i64 left = (i64)(due - cz_time_us());
        if (ms >= 0 && !held && left <= 0) {
            cz_yield();
            break;
        }
        /* held by the display: a look every 2 s only while there is a timer */
        J.resting = true;
        cz_sem_wait(&J.wake, ms < 0 || J.changed ? -1 : held ? 2000 : (int)CZ_MIN(left / 1000 + 1, 1000000));
        J.resting = false;
    }
    J.t0 = cz_time_us();
    web_prof_at(WEB_AT_TURN);
    return rc;
}

static void set_text(reply_t *out, const char *text, size_t n)
{
    out->text = text;
    out->len = n;
    out->kind = TEXT;
}

static void log_line(int level, const char *s, size_t n)
{
    if (J.lines >= LOG_LINES)
        return;
    int l = (int)CZ_MIN(n, 200);
    if (++J.lines == LOG_LINES)
        CZ_LOGW("web", "script: more than %d messages", LOG_LINES);
    else if (level == 0)
        CZ_LOGW("web", "script error: %.*s", l, s);
    else
        CZ_LOGI("web", "script: %.*s", l, s);
}

static void load_script(int kind, const char *url, size_t n, reply_t *out)
{
    out->kind = NOTHING;
    if (n >= WEB_URL_MAX)
        return;
    char u[WEB_URL_MAX];
    memcpy(u, url, n);
    u[n] = 0;
    cz_free(J.text);
    J.text = NULL;
    size_t len;
    u64 t = cz_time_us();
    u8 *data = web_engine_script(u, kind == 2 ? WEB_LOAD_JSON : kind ? WEB_LOAD_MODULE : WEB_LOAD_SCRIPT, &J.stop, &len, J.from);
    J.t0 += cz_time_us() - t;
    if (data) {
        J.text = (char *)data;
        set_text(out, J.text, len);
    }
}

/* The file at `url` becomes the picture of node n: "w h", or nothing. */
static void load_picture(u32 n, const char *url, size_t un, reply_t *out)
{
    out->kind = NOTHING;
    if (un >= WEB_URL_MAX)
        return;
    char u[WEB_URL_MAX];
    memcpy(u, url, un);
    u[un] = 0;
    size_t len, tn;
    const char *text;
    u64 t = cz_time_us();
    u8 *data = web_engine_script(u, WEB_LOAD_IMAGE, &J.stop, &len, J.from);
    J.t0 += cz_time_us() - t;
    if (!data)
        return;
    bool own = web_same_site(web_engine_url(), u) && web_same_site(web_engine_url(), J.from);
    int rc = web_engine_dom(WEB_DOM_PICTURE, n, own, 0, (const char *)data, len, NULL, 0, &text, &tn);
    cz_free(data);
    if (rc == WEB_DOM_LOST)
        give_up(WEB_JS_PAGE);
    if (rc == 1) {
        set_text(out, text, tn);
        J.dirty |= WEB_NEWS_PAGE;
        J.edits++;
    }
}

/* The form a[0], sent by the button a[1], with what the scripts made of its values. */
static int send_form(const i32 *a, const char *s, size_t sn)
{
    const char *text;
    size_t n;
    int rc = web_engine_dom(WEB_FORM_DATA, (u32)a[0], (u32)a[1], 3, s, sn, NULL, 0, &text, &n);
    if (rc <= 0)
        return rc;
    cz_free(J.request);                  /* the last one counts */
    J.request = cz_malloc(n + 1);
    if (J.request) {
        memcpy(J.request, text, n);
        J.request[n] = 0;
        J.nrequest = n;
        J.secret = rc == 2;
        web_tell();
    }
    return 1;
}

/* The questions of apis.js to the renderer (blood/apis.blood). */
static void api_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, reply_t *out)
{
    out->number = -1;
    if (J.halt || J.stop)
        return;
    const char *text;
    size_t n;
    u64 t0 = cz_time_us();
    web_prof_switch();
    int rc = web_engine_dom((u32)op, (u32)a[0], (u32)a[1], (u32)a[2], s, sn, t, tn, &text, &n);
    u64 us = cz_time_us() - t0;
    if (us > 20000)
        J.t0 += us;                      /* as in web_js_host */
    if (rc == WEB_DOM_LOST) {
        give_up(WEB_JS_PAGE);
        return;
    }
    out->number = rc;
    if (rc >= 0 && op == WEB_API_SHEET) {
        J.dirty |= WEB_NEWS_PAGE;
        J.edits++;
    }
    if (rc >= 0 && (op == WEB_API_SHEET_TEXT || op == WEB_API_MEDIA || op == WEB_API_TEXT_AT || op == WEB_API_BOX || (op == WEB_API_DOCTYPE && a[1] == 1)))
        set_text(out, text, n);
}

static void serve(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, reply_t *out)
{
    out->kind = NUMBER;
    out->number = 0;
    switch (op) {
    case 100: log_line(a[0], s, sn); return;
    case 101: out->number = (double)cz_time_us() / 1000; return;
    case 102: load_script(a[0], s, sn, out); return;
    case 103:
        if (sn < sizeof J.go) {
            memcpy(J.go, s, sn);
            J.go[sn] = 0;
            web_tell();
        }
        return;
    case 104: set_text(out, web_engine_url(), strlen(web_engine_url())); return;
    case 105:
        snprintf(J.say, sizeof J.say, "%.*s", (int)CZ_MIN(sn, sizeof J.say), s);
        web_tell();
        return;
    case 106: J.want_top = CZ_MAX(0, a[0]); J.edits++; web_tell(); return;
    case 107: out->number = J.want_top >= 0 ? J.want_top : J.top; return;
    case 108: out->number = a[0] ? WEB_H : WEB_W; return;
    case 109: set_text(out, J.from, strlen(J.from)); return;
    case 111: give_up(WEB_JS_BLANK); return;
    case 112: load_picture((u32)a[0], s, sn, out); return;
    case 120: J.wants = a[0]; return;
    case 121:
        if (J.nkeys < KEYS)
            J.key[J.nkeys++] = (cz_key_event_t){ .code = (u16)a[0], .mods = (u8)a[1], .action = (u8)a[2] };
        web_tell();
        return;
    case 122: out->number = J.halt || J.stop ? -1 : send_form(a, s, sn); return;
    case 123: J.asked = a[0] + 1; web_tell(); return;
    case 124: set_text(out, J.typed ? J.typed : "", J.typed ? strlen(J.typed) : 0); return;
    case WEB_API_CSS: case WEB_API_MEDIA: case WEB_API_TEXT_AT: case WEB_API_DOCTYPE: case WEB_API_PARSE: case WEB_API_BOX:
    case WEB_API_SHEET: case WEB_API_SHEET_TEXT:
        api_call(op, a, s, sn, t, tn, out);
        return;
    case WEB_PROF_SAY: web_prof_say(s, sn); return;
    case WEB_API_EDITS: out->number = J.edits; return;
    case WEB_API_WATCH: J.watch = a[0] != 0; return;
    case WEB_GL_NEW: case WEB_GL_RUN: case WEB_GL_DATA: case WEB_GL_ASK: case WEB_GL_READ: case WEB_GL_SHOW:
        out->number = -1;
        if (!J.halt && !J.stop)
            web_gl_call(op, a, s, sn, t, tn, out);
        return;
    }
    if (op >= WEB_LOAD_ASK && op <= WEB_LOAD_LAST) {
        out->number = -1;
        if (!J.halt && !J.stop)
            web_load_call(op, a, s, sn, t, tn, out);
        return;
    }
    if (op > WEB_STATE && op <= WEB_STATE_LAST) {
        web_state_call(op, a, s, sn, t, tn, out);
        return;
    }
    out->number = -1;
    if (op < 0 || op > WEB_DOM_LAST || J.halt || J.stop)
        return;
    u64 t0 = cz_time_us();
    const char *text;
    size_t n;
    web_prof_switch();
    int rc = web_engine_dom((u32)op, (u32)a[0], (u32)a[1], (u32)a[2], s, sn, t, tn, &text, &n);
    u64 us = cz_time_us() - t0;
    J.ops++;
    J.ops_us += us;
    if (us > 20000 && op != WEB_DOM_PAINT)
        J.t0 += us;                       /* the app was drawing, or layout: not the script's fault */
    if (rc == WEB_DOM_LOST) {
        give_up(WEB_JS_PAGE);
        return;
    }
    out->number = rc;
    if ((WEB_DOM_CHANGES & (1ull << op)) || (op == WEB_FORM_FOCUS && rc > 1)) {
        J.dirty |= WEB_NEWS_PAGE;
        J.edits++;
    }
    else if ((rc == 1 && (op == WEB_DOM_PAINT || op == WEB_DOM_PUT)) || (rc >= 0 && (WEB_DOM_PAINTS & (1ull << op))))
        J.dirty |= WEB_NEWS_CANVAS;
    if (rc >= 0 && (WEB_DOM_TEXTS & (1ull << op))) {
        if (op == WEB_DOM_GET && !rc)
            out->kind = NOTHING;
        else
            set_text(out, text, n);
    }
}

void web_js_host(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, reply_t *out)
{
    u64 t0 = web_prof_begin();
    serve(op, a, s, sn, t, tn, out);
    web_prof_end(op, t0);
}

#else   /* a kernel without a JavaScript engine */
bool web_js_enabled(void) { return false; }
void web_js_start(void) { }
void web_js_stop(void) { }
bool web_js_rest(void) { return false; }
bool web_js_running(void) { return false; }
bool web_js_resting(void) { return true; }
bool web_js_click(web_click_t e) { (void)e; return false; }
bool web_js_event(int kind, i32 a, i32 b, i32 c) { (void)kind; (void)a; (void)b; (void)c; return false; }
bool web_js_text(const char *text) { (void)text; return false; }
int  web_js_wants(void) { return 0; }
void web_js_wake(void) { }
void web_js_give(u8 *body, size_t n) { (void)n; cz_free(body); }
bool web_js_key(cz_key_event_t *k) { (void)k; return false; }
int  web_js_asked(void) { return -1; }
char *web_js_request(size_t *n, bool *secret) { *n = 0; *secret = false; return NULL; }
void web_js_travelled(void) { }
void web_js_scrolled(int top) { (void)top; }
void web_js_look(web_js_news_t *n, int top) { (void)top; memset(n, 0, sizeof *n); n->top = -1; }
void web_js_view(int top, bool loaded) { (void)top; (void)loaded; }
#endif
#endif
