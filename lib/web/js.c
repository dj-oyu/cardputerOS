/* The scripts of a page.  They run on a thread of their own in quickjs-oxide
 * (lib/oxide/page.rs) with page.js as their window and document.  This file
 * is everything they can call, and what may stop them. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/crypto.h>
#include <cz/power_pm.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <stdio.h>
#include <string.h>
#include "load.h"
#include "beside.h"

#ifdef CZ_OXIDE_SHELL
#define STACK_SIZE (384u << 10)          /* what page.rs leaves to a call: GL compiles its shaders on it */
#define EVENTS     32
#define KEYS       8
#define LOG_LINES  60            /* of one page */

int oxide_page_run(size_t budget);        /* lib/oxide/shell.c */
void oxide_page_spare(void);
void web_ahead_done(void);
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
    int  left, want_left;        /* the same, sideways */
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
    u64 behind;                  /* web.profile: the scripts were done and core 0 was not yet, us */
    u32 turns;
    bool ahead;                  /* web.ahead */
    bool leave;                  /* the scripts may end a turn without waiting for core 0 */
    u32 over;                    /* so many of these ends core 0 has come to */
    /* These four are the scripts' own: */
    u32 early;                   /* so many turns ended so */
    u32 shown;                   /* the last of them with a picture, counted from 1 */
    bool shows;                  /* this turn has one */
    bool unsure;                 /* what they posted since the last call may count in `edits` */
    int  tz;                     /* time.tz_offset_min, as of this turn */
    char *answer;                /* the last text for the scripts, if they are not on core 0 */
    size_t nanswer;
} J;

/* The state above is core 0's.  The scripts, who may be on another core (beside.c), touch of it: `stop` and `halt` to see
 * whether they have to end; `t0`, `woke`, `limit_us`, `body` and the texts of an answer, which core 0 leaves alone while they run. */
static bool ending(void) { return __atomic_load_n(&J.stop, __ATOMIC_ACQUIRE) || __atomic_load_n(&J.halt, __ATOMIC_ACQUIRE); }

/* Core 0: not their time.  While they run, `t0` is theirs. */
static void spare(u64 us)
{
    if (!web_side_away())
        J.t0 = CZ_MIN(J.t0 + us, cz_time_us());
}

typedef struct { void (*fn)(void *); void *arg; u64 us; } served_t;
static void timed(void *arg)
{
    served_t *s = arg;
    const u64 t = cz_time_us();
    s->fn(s->arg);
    s->us = cz_time_us() - t;
}

/* fn(arg) on core 0.  That core 0 was busy with something else is not the scripts' fault. */
static void on_home(void (*fn)(void *), void *arg)
{
    const bool home = web_side_enter();
    if (home || !web_side_scripts()) {
        fn(arg);
        if (home)
            web_side_leave();
        return;
    }
    served_t s = { fn, arg, 0 };
    const u64 t = cz_time_us();
    web_side_call(timed, &s);
    const u64 now = cz_time_us(), waited = now - t - s.us;
    J.unsure = false;
    if (waited > 20000)
        J.t0 = CZ_MIN(J.t0 + waited, now);
}

const u8 *web_js_body(size_t *n)
{
    *n = J.nbody;
    return J.body;
}

static void body_free(void *arg)
{
    (void)arg;
    cz_free(J.body);
    J.body = NULL;
    J.nbody = 0;
}
void web_js_body_done(void) { on_home(body_free, NULL); }

void web_js_give(u8 *body, size_t n)
{
    body_free(NULL);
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
    __atomic_store_n(&J.halt, true, __ATOMIC_RELEASE);
}

static void work(void *arg)
{
    (void)arg;
    size_t mb = (size_t)CZ_MAX(4, CZ_MIN(cz_setting_get_int("web.script_mb", 64), 128));
    J.t0 = cz_time_us();
    u64 t = J.t0;
    web_prof_start();
    J.tz = cz_setting_get_int("time.tz_offset_min", 0);
    int rc = oxide_page_run(mb << 20);
    web_gl_end();
    if (J.early)
        CZ_LOGI("web", "scripts began %u turns while the last was still being drawn", (unsigned)J.early);
    if (J.turns)
        CZ_LOGI("web", "scripts waited %u us at the ends of %u turns for what they had asked for before", (unsigned)J.behind, (unsigned)J.turns);
    web_prof_say("end", 3);
    web_prof_stop();
    if (rc && !J.halt && !J.stop)
        give_up(WEB_JS_FAILED);
    CZ_LOGI("web", "scripts end: %s, %u page operations, %u ns each, %u ms", J.halt ? "stopped" : "closed",
            (unsigned)J.ops, J.ops ? (unsigned)(J.ops_us * 1000 / J.ops) : 0, (unsigned)((cz_time_us() - t) / 1000));
    cz_free(J.text);
    cz_free(J.typed);
    cz_free(J.answer);
    J.text = J.typed = J.answer = NULL;
    J.nanswer = 0;
    body_free(NULL);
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
    J.want_top = J.want_left = -1;
    J.ahead = cz_setting_get_int("web.ahead", 1) != 0;
    J.limit_us = (u32)CZ_MAX(1, CZ_MIN(cz_setting_get_int("web.script_seconds", 10), 60)) * 1000000u;
    J.running = true;
    if (!cz_thread_create("webjs", work, NULL, STACK_SIZE, CZ_PRIO_LOW))   /* the scripts have a stack of their own */
        J.running = false;
}

void web_js_stop(void)
{
    if (!J.gone.count && !J.running)
        return;
    __atomic_store_n(&J.stop, true, __ATOMIC_RELEASE);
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
    __atomic_store_n(&J.leave, false, __ATOMIC_RELEASE);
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

static void shows(int top, int left, bool loaded)
{
    if (!J.running || (top == J.top && left == J.left && !loaded))
        return;
    J.top = top;
    J.left = left;
    J.edits++;
    if (J.watch) {
        J.moved = true;
        cz_sem_post(&J.wake);
    }
}

/* What the app shows now.  loaded: with other pictures.  A page that watches its elements or the scrolling gets a turn. */
void web_js_view(int top, bool loaded) { shows(top, web_app_left(), loaded); }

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
    n->left = n->top < 0 ? -1 : J.want_left;
    if (n->top >= 0)                                 /* scripts that ask before it is drawn get the new place, too */
        shows(n->top, n->left >= 0 ? n->left : J.left, false);
    J.want_top = J.want_left = -1;
    J.go[0] = J.say[0] = 0;
    if (n->changed) {
        web_gl_shown();
        cz_sem_post(&J.wake);
    }
}

/* ---- called by page.rs: the scripts, on any core ---- */
/* The others have the CPU: that is not the scripts' time. */
void web_js_yield(void)
{
    u64 t = cz_time_us();
    cz_yield();
    t = cz_time_us() - t;
    if (!web_side_away()) {
        J.t0 += t;
        web_prof_pause(t);
    }
}

static void work_starts(void *arg) { (void)arg; cz_pm_work_starts(); }
static void too_slow(void *arg) { (void)arg; give_up(WEB_JS_SLOW); }

/* Also core 0 comes here, from long work: for the scripts, who wait, or for the app while they go on. */
int web_js_poll(void)
{
    if (ending())
        return 1;
    if (!cz_res_on_worker()) {
        if (cz_should_yield())
            web_js_yield();
        if (web_side_away())
            return ending();
    }
    if (web_side_scripts())
        web_side_move();
    const u64 now = cz_time_us(), ran = now - J.t0;
    if (ran > 5000 && now - J.woke > 300000) {     /* the governor may look once a second only */
        J.woke = now;
        on_home(work_starts, NULL);
    }
    if (ran > J.limit_us)
        on_home(too_slow, NULL);
    return ending();
}

bool web_js_rest(void) { return J.running && web_js_poll(); }

/* The end of a turn.  0: a timer is due, or look again; 1: *ev is an event; -1: the end.
 * Timers wait until the app has drawn what the last turn did and while the display is off. */
static int idle(i32 ms, i32 *ev)
{
    web_prof_at(WEB_AT_TURN_END);
    if (J.dirty) {
        J.changed |= J.dirty;
        web_tell();
        J.dirty = 0;
    }
    u64 due = cz_time_us() + (u64)CZ_MAX(ms, 0) * 1000;
    int rc = 0;
    if (ms < 0 || ms > 200)
        oxide_page_spare();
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
    J.tz = cz_setting_get_int("time.tz_offset_min", 0);
    web_prof_at(WEB_AT_TURN);
    return rc;
}

/* A page whose WebGL canvas is a layer (layer.c) and that is late for its next frame: must its scripts wait at the end of a turn
 * until all is drawn?  Not if nothing but pictures of WebGL came of the turn, for these need nobody but the thread of the
 * scripts on core 0.  So the end of such a turn goes into the queue like a drawing (TURN_OVER), and the next one begins.
 *
 * Core 0 is never more than a frame behind: a turn with a picture ends so only when it has come to the end of the last such turn.
 * Turns without one (a page has two or three for each frame, for its timers) may be up to AHEAD.  There is no leave while
 * there is an event or a file for the scripts, the page has changed, or the display is off: then the next turn ends in idle(),
 * as always. */
#define TURN_OVER (-2)                   /* SIDE_CALL is -1 */
#define AHEAD 8
#define LATE_MS 4                        /* what page.js leaves to others between two frames: core 0 is not ours now */

static void give_leave(void)
{
    const bool ok = J.ahead && web_layer_live() && cz_display_is_on() && !J.stop && !J.halt && !J.nev && !J.travelled && !J.moved &&
                    !((J.changed | J.dirty) & ~WEB_NEWS_GL) && !web_load_waits();
    __atomic_store_n(&J.leave, ok, __ATOMIC_RELEASE);
}

static void turn_over(void)
{
    if (J.dirty) {
        J.changed |= J.dirty;
        web_tell();
        J.dirty = 0;
    }
    give_leave();
    __atomic_store_n(&J.over, J.over + 1, __ATOMIC_RELEASE);
}

static bool go_ahead(i32 ms, i32 *ev)
{
    const bool shows = J.shows;
    J.shows = false;
    if (ms < 0 || ms > LATE_MS || !cz_res_on_worker() || ending())
        return false;
    const u32 over = __atomic_load_n(&J.over, __ATOMIC_ACQUIRE);
    if (!__atomic_load_n(&J.leave, __ATOMIC_ACQUIRE) || J.early - over >= AHEAD || (shows && (i32)(over - J.shown) < 0) ||
        !web_side_post(TURN_OVER, (i32[3]){ 0 }, "", 0, "", 0))
        return false;
    J.early++;
    if (shows)
        J.shown = J.early;
    web_side_kick();
    J.t0 = cz_time_us();
    ev[1] = 1;                           /* page.js: a frame that is due in LATE_MS may begin */
    return true;
}

typedef struct { i32 ms, *ev; int rc; u64 t; } idle_t;
static void idle_here(void *arg)
{
    idle_t *q = arg;
    if (q->t)
        J.behind += cz_time_us() - q->t, J.turns++;
    q->rc = idle(q->ms, q->ev);
    give_leave();
}
int web_js_idle(i32 ms, i32 *ev)
{
    if (go_ahead(ms, ev))
        return 0;
    idle_t q = { ms, ev, 0, web_prof_begin() };
    on_home(idle_here, &q);
    return q.rc;
}

/* What page.rs needs of the kernel besides. */
i32 web_js_setting(const char *key, i32 fallback) { (void)key; (void)fallback; return J.tz; }       /* it asks for the time zone only, and often */

typedef struct { void *p; size_t n; } bytes_t;
static void random_here(void *arg) { bytes_t *b = arg; cz_random_bytes(b->p, b->n); }
void web_js_random(u8 *p, size_t n) { on_home(random_here, &(bytes_t){ p, n }); }

typedef struct { int bits, len; void *d; const u8 *key, *p; size_t n; u8 *out; } hash_t;
void *oxide_hash_new(int bits, const u8 *key, size_t n);       /* lib/node/digest.c */
int  oxide_hash_run(void *d, const u8 *p, size_t n, u8 *out);
void oxide_hash_drop(void *d);
static void hash_new(void *arg) { hash_t *h = arg; h->d = oxide_hash_new(h->bits, h->key, h->n); }
static void hash_run(void *arg) { hash_t *h = arg; h->len = oxide_hash_run(h->d, h->p, h->n, h->out); }
static void hash_drop(void *arg) { oxide_hash_drop(arg); }
void *web_js_hash_new(int bits, const u8 *key, size_t n)
{
    hash_t h = { .bits = bits, .key = key, .n = n };
    on_home(hash_new, &h);
    return h.d;
}
int web_js_hash_run(void *d, const u8 *p, size_t n, u8 *out)
{
    hash_t h = { .d = d, .p = p, .n = n, .out = out };
    on_home(hash_run, &h);
    return h.len;
}
void web_js_hash_drop(void *d) { on_home(hash_drop, d); }

typedef struct { int module; const char *name; size_t nname; const u8 *src; size_t n; void *tree; } tree_t;
void *web_ahead_take(int module, const char *name, size_t nname, const u8 *src, size_t n);       /* ahead.inc */
static void tree_take(void *arg) { tree_t *t = arg; t->tree = web_ahead_take(t->module, t->name, t->nname, t->src, t->n); }
static void tree_done(void *arg) { (void)arg; web_ahead_done(); }
void *web_js_ahead(int module, const char *name, size_t nname, const u8 *src, size_t n)
{
    tree_t t = { module, name, nname, src, n, NULL };
    on_home(tree_take, &t);
    return t.tree;
}
void web_js_ahead_done(void) { on_home(tree_done, NULL); }

static void set_text(reply_t *out, const char *text, size_t n)
{
    out->text = text;
    out->len = n;
    out->kind = TEXT;
}

static void log_line(int level, const char *s, size_t n)
{
    /* Once they are to end, every operation answers -1, and what the scripts make of that is no error of the page. */
    if (J.lines >= LOG_LINES || (level == 0 && (J.stop || J.halt)))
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
    spare(cz_time_us() - t);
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
    spare(cz_time_us() - t);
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
        spare(us);                       /* as in serve() */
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
    case 106:                                        /* a[1]: the column + 1; 0: it stays */
        J.want_top = CZ_MAX(0, a[0]);
        if (a[1] > 0)
            J.want_left = a[1] - 1;
        J.edits++;
        web_tell();
        return;
    case 107:
        if (a[0] == 1) {
            out->number = J.want_left >= 0 ? J.want_left : J.left;
            return;
        }
        out->number = J.want_top >= 0 ? J.want_top : J.top; return;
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
    if (op == WEB_DOM_PAINT || op == WEB_DOM_PUT) web_gl_canvas_changed();
    int rc = web_engine_dom((u32)op, (u32)a[0], (u32)a[1], (u32)a[2], s, sn, t, tn, &text, &n);
    u64 us = cz_time_us() - t0;
    J.ops++;
    J.ops_us += us;
    if (us > 20000 && op != WEB_DOM_PAINT)
        spare(us);                        /* the app was drawing, or layout: not the script's fault */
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
        J.dirty |= web_gl_putting() ? WEB_NEWS_GL : WEB_NEWS_CANVAS;
    if (rc >= 0 && (WEB_DOM_TEXTS & (1ull << op))) {
        if (op == WEB_DOM_GET && !rc)
            out->kind = NOTHING;
        else
            set_text(out, text, n);
    }
}

void web_js_posted(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn)
{
    reply_t none;
    if (op == TURN_OVER) {
        turn_over();
        return;
    }
    serve(op, a, s, sn, t, tn, &none);
}

/* Operations whose answer nobody looks at (page.js, webgl.js): the scripts do not wait for them. */
static bool no_answer(i32 op, const i32 *a)
{
    switch (op) {
    case 3: case 4: case 10: case 20:    /* SET, UNSET, REMOVE, MARK */
    case 100: case WEB_GL_RUN: case WEB_GL_DATA:
        return true;
    case WEB_GL_SHOW:
        return a[2] == 0;
    }
    return false;
}

typedef struct { i32 op; const i32 *a; const char *s, *t; size_t sn, tn; reply_t *out; } ask_t;
static void answer(void *arg)
{
    const ask_t *q = arg;
    reply_t *o = q->out;
    serve(q->op, q->a, q->s, q->sn, q->t, q->tn, o);
    if (o->kind != TEXT || !o->len || o->text == J.text)      /* only a load changes J.text */
        return;
    if (o->len > J.nanswer || (J.nanswer > 65536 && o->len < J.nanswer / 4)) {      /* the app may ask the renderer next, whose text this is */
        cz_free(J.answer);
        J.answer = cz_malloc(J.nanswer = CZ_ALIGN_UP(o->len, (size_t)4096));
        if (!J.answer) {
            J.nanswer = 0;
            o->kind = NOTHING;
            return;
        }
    }
    memcpy(J.answer, o->text, o->len);
    o->text = J.answer;
}

void web_js_host(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, reply_t *out)
{
    const bool home = web_side_enter();
    if (home || !web_side_scripts()) {   /* on core 0; or gl.c, for them */
        u64 t0 = web_prof_begin();
        serve(op, a, s, sn, t, tn, out);
        web_prof_end(op, t0);
        if (home)
            web_side_leave();
        return;
    }
    u64 t0 = web_prof_begin();
    out->kind = NUMBER;
    out->number = 0;
    if (op == 101)
        out->number = (double)cz_time_us() / 1000;
    else if (op == WEB_API_EDITS && !J.unsure)       /* once a turn: not worth to wait for all that is still to be drawn */
        out->number = __atomic_load_n(&J.edits, __ATOMIC_RELAXED);
    else if (no_answer(op, a) && web_side_post(op, a, s, sn, t, tn)) {
        J.shows |= op == WEB_GL_SHOW;
        J.unsure |= op < 100;
    } else
        on_home(answer, &(ask_t){ op, a, s, t, sn, tn, out });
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
void web_js_look(web_js_news_t *n, int top) { (void)top; memset(n, 0, sizeof *n); n->top = n->left = -1; }
void web_js_view(int top, bool loaded) { (void)top; (void)loaded; }
#endif
#endif
