/* Several requests at once.  fetch.c waits for the network, so each request has a thread for as long as it takes, and
 * there is none while nothing loads.  A page announces what it will need (web_load_want); whoever needs a file asks
 * for it as if it were the only one (web_load) and finds it, on its way or not begun.  fetch() of scripts gets its
 * answer with an event.
 *
 * All of it runs on one core and only the calls into fetch.c wait, so the list needs no lock. */
#ifdef CZ_WEB
#include <cz/away.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/mem.h>
#include <cz/tls.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cookies.h"
#include "imports.h"
#include "load.h"

/* Measured in QEMU with 21 files that take the server 100 ms each, all from one: 3.4 s one after the other, 1.9 s with
 * two at once, 1.4 with three and with four, 1.2 with six, which also lose connections (http.c keeps four).  Each takes
 * 140 KB of heap, 180 with TLS, stack included; of that they used 10 KB at most. */
#define AT_ONCE   6
#define TO_ONE    3                      /* server */
#define THREADS   (AT_ONCE * 2)          /* with those that end */
#define STACK     (48u << 10)
#define PAGE_MAX  (16u << 20)            /* all that a page loads, without itself and fonts */
#define WANTS     1200                   /* files announced */
#define ASKS      64                     /* fetch() */
#define BODIES    (4u << 20)             /* what those send */
#define KEEP      8                      /* sendBeacon() */
#define IMPORTS   (64u << 10)
#define NEAR_US   400000                 /* pictures that come one after the other are shown together: each time costs a layout */

typedef struct job {
    struct job *next;
    int  id, kind, rank, host;           /* host: the same number for one origin */
    bool data, keep;                     /* fetch(); goes on when the page is left */
    bool running, done, gone;            /* gone: nobody wants it any more */
    bool parsed;                         /* web_load_arrived() has told of it */
    bool tell;                           /* page.js waits for it */
    bool near;                           /* the app does: a picture */
    int  takers;
    web_go_t go;
    cz_thread_t *thread;
    char *url, *from;
    /* a page, or fetch() */
    web_nav_t nav;
    char *site, *type, method[8], *headers;
    void *body;
    size_t len;
    int  flags;
    char policy;
    /* the answer */
    web_res_t res;
    char *answer, err[160];
    int  rc;
    cz_sem_t sem;
    int  waiting;
} job_t;

static struct {
    job_t *first, *last;
    int  id, host, threads;
    size_t room;
    int  cache, next_cache;              /* WEB_CACHE_* for the files of the page shown, and of the next */
    char *text;                          /* the last answer to a script */
    int  told[ASKS + WANTS], ntold;      /* what page.js has to hear of, in order */
    u32  files, most;                    /* for the log */
    bool near;                           /* web_load_near_news() */
    u64  near_us;                        /* when the app was last told */
} L;

static bool http(const char *url) { return !strncasecmp(url, "http://", 7) || !strncasecmp(url, "https://", 8); }

static void destroy(job_t *j)
{
    for (job_t **p = &L.first, *before = NULL; *p; before = *p, p = &(*p)->next)
        if (*p == j) {
            *p = j->next;
            if (L.last == j)
                L.last = before;
            break;
        }
    cz_free(j->url);
    cz_free(j->from);
    cz_free(j->site);
    cz_free(j->type);
    cz_free(j->headers);
    cz_free(j->body);
    cz_free(j->res.data);
    cz_free(j->answer);
    cz_free(j);
}

/* Nobody wants it: its connection is closed. */
static void drop(job_t *j)
{
    if (j->gone)
        return;
    j->gone = j->go.cancel = true;
    j->tell = false;
    if (j->running && j->thread)
        cz_http_cancel(j->thread);
    if (j->waiting)                      /* the last of them destroys it, or end() does */
        for (int i = j->waiting; i; i--)
            cz_sem_post(&j->sem);
    else if (!j->running)
        destroy(j);
}

static void settle(job_t *j)
{
    if (j->done && !j->data && !j->takers && !j->tell && !j->waiting)
        destroy(j);
}

/* The one to start now, or NULL. */
static job_t *next_job(void)
{
    job_t *best = NULL;
    int busy = 0, host[THREADS];
    for (job_t *j = L.first; j; j = j->next)
        if (j->running && !j->gone && busy < THREADS)
            host[busy++] = j->host;
    for (job_t *j = L.first; j; j = j->next) {
        bool page = !j->data && j->kind == WEB_LOAD_PAGE;
        if (j->running || j->done || j->gone || (best && j->rank >= best->rank && !page) || (busy >= AT_ONCE && !page))
            continue;
        if (page) {                      /* the next one does not wait for files of the last */
            best = j;
            break;
        }
        int same = 0;
        for (int i = 0; i < busy; i++)
            same += host[i] == j->host;
        if (same < TO_ONE)
            best = j;
    }
    if (best)
        L.most = CZ_MAX(L.most, (u32)busy + 1);
    return best;
}

/* A picture for the app has come, or will not.  The last one always wakes it, so nothing has to wait for a timer. */
static void near_ended(void)
{
    bool more = false;
    for (job_t *j = L.first; j; j = j->next)
        more |= j->near && !j->done && !j->gone;
    L.near = true;
    if (more && cz_time_us() - L.near_us < NEAR_US)
        return;
    L.near_us = cz_time_us();
    web_tell();
}

bool web_load_near_news(void)
{
    bool news = L.near;
    L.near = false;
    return news;
}

bool web_load_busy(void)
{
    for (job_t *j = L.first; j; j = j->next)
        if (!j->done && !j->gone && (j->data || j->kind != WEB_LOAD_IMAGE))
            return true;
    return false;
}

static void end(job_t *j)
{
    j->done = true;
    j->running = false;
    j->thread = NULL;
    cz_free(j->body);
    j->body = NULL;
    j->len = 0;
    if (j->gone || (j->keep && !j->tell)) {
        if (!j->waiting)                 /* else the last of those does it */
            destroy(j);
        return;
    }
    if (j->near)
        near_ended();
    if (j->tell && L.ntold < (int)CZ_ARRAY_SIZE(L.told)) {
        L.told[L.ntold++] = j->id;
        web_js_wake();
    }
    for (int i = j->waiting; i; i--)
        cz_sem_post(&j->sem);
    if (!j->waiting)
        web_ahead_arrived();
}

bool web_load_arrived(web_arrived_t *f, size_t min, size_t max)
{
    if (!web_js_enabled())
        return false;
    for (job_t *j = L.first; j; j = j->next) {
        bool module = j->kind == WEB_LOAD_MODULE;
        if (j->data || j->gone || j->parsed || !j->done || j->rc || !j->takers || !(module || j->kind == WEB_LOAD_SCRIPT) || j->res.status >= 400 ||
            !j->res.data || j->res.len < min || j->res.len > max)
            continue;
        if (f) {
            j->parsed = true;
            *f = (web_arrived_t){ module ? j->url : j->res.url, j->res.data, j->res.len, module };
        }
        return true;
    }
    return false;
}

static void run(job_t *j)
{
    j->thread = cz_thread_self();
    if (j->go.cancel) {
        j->rc = -CZ_ECANCELED;
    } else if (j->data) {
        web_ask_t q = { .url = j->url, .method = j->method, .headers = j->headers, .body = j->body, .len = j->len, .flags = j->flags, .policy = j->policy };
        j->rc = web_fetch_data(&q, j->from, &j->go, &j->res, &j->answer, j->err, sizeof j->err);
    } else {
        j->rc = web_fetch(j->url, j->kind, j->from, &j->go, &j->res, j->err, sizeof j->err);
    }
    end(j);
}

static void worker(void *arg)
{
    for (job_t *j = arg; j; ) {
        run(j);
        j = next_job();
        if (j)
            j->running = true;
    }
    L.threads--;
}

static void kick(void)
{
    job_t *j;
    while (L.threads < THREADS && (j = next_job()) != NULL) {
        j->running = true;
        L.threads++;
        if (cz_thread_create("webload", worker, j, STACK, CZ_PRIO_LOW))
            continue;
        L.threads--;
        j->running = false;
        if (L.threads)
            return;                      /* one of those will take it */
        j->rc = -CZ_ENOMEM;
        snprintf(j->err, sizeof j->err, "Out of memory.");
        end(j);
    }
}

static int rank_of(int kind)
{
    return kind == WEB_LOAD_PAGE ? 0 : kind == WEB_LOAD_SHEET ? 1 : kind == WEB_LOAD_IMAGE ? 4 : kind >= WEB_LOAD_SCRIPT && kind <= WEB_LOAD_JSON ? 2 : 3;
}

static job_t *add(const char *url, const char *from, int rank)
{
    job_t *j = cz_calloc(1, sizeof *j);
    if (!j)
        return NULL;
    j->url = strdup(url);
    j->from = from ? strdup(from) : NULL;
    if (!j->url || (from && !j->from)) {
        destroy(j);
        return NULL;
    }
    cz_sem_init(&j->sem, 0);
    j->id = L.id = L.id < 0x7ffffff0 ? L.id + 1 : 1;
    j->rank = rank;
    for (job_t *o = L.first; o && !j->host; o = o->next)
        j->host = web_same_origin(o->url, url) ? o->host : 0;
    if (!j->host)
        j->host = ++L.host;
    j->go.room = &L.room;
    j->go.cache = L.cache;
    *(L.last ? &L.last->next : &L.first) = j;
    L.last = j;
    return j;
}

static job_t *by_id(int id)
{
    job_t *j = L.first;
    while (j && (j->id != id || j->gone))
        j = j->next;
    return j;
}
static job_t *by_name(const char *url, int kind)
{
    job_t *j = L.first;
    while (j && (j->data || j->gone || !j->takers || j->kind != kind || strcmp(j->url, url)))
        j = j->next;
    return j;
}

static job_t *add_file(const char *url, int kind, const char *from)
{
    job_t *j = add(url, from, rank_of(kind));
    if (j) {
        j->kind = kind;
        j->takers = 1;
        L.files += kind != WEB_LOAD_PAGE;
    }
    return j;
}

static bool copy_nav(job_t *j)
{
    const web_nav_t *n = &web_nav;
    j->go.room = NULL;                   /* it has a limit of its own */
    j->go.cache = n->cache;
    j->go.nav = &j->nav;
    j->nav.cache = n->cache;
    if ((n->from && !(j->nav.from = j->site = strdup(n->from))) || (n->type && !(j->nav.type = j->type = strdup(n->type))))
        return false;
    if (n->method) {
        snprintf(j->method, sizeof j->method, "%s", n->method);
        j->nav.method = j->method;
        if (n->body && !(j->body = cz_malloc(n->len + 1)))
            return false;
        if (n->body)
            memcpy(j->body, n->body, n->len);
        j->nav.body = j->body;
        j->nav.len = n->len;
    }
    return true;
}

int web_load(const char *url, int kind, const char *from, const volatile bool *cancel, web_res_t *r, char *err, size_t errn)
{
    bool counts = kind != WEB_LOAD_FONT && kind != WEB_LOAD_PAGE;
    memset(r, 0, sizeof *r);
    if (counts && !L.room) {
        snprintf(err, errn, "The page has loaded too much.");
        return -CZ_ENOSPC;
    }
    if (kind == WEB_LOAD_PAGE)
        L.next_cache = web_nav.cache;
    if (kind == WEB_LOAD_FONT || !http(url)) {
        web_go_t go = { .nav = &web_nav };
        int rc = web_fetch(url, kind, from, &go, r, err, errn);
        L.room -= counts ? CZ_MIN(L.room, r->len) : 0;
        return rc;
    }
    job_t *j = by_name(url, kind);
    if (!j) {
        j = add_file(url, kind, from);
        if (j && kind == WEB_LOAD_PAGE && !copy_nav(j)) {
            destroy(j);
            j = NULL;
        }
    }
    if (!j) {
        snprintf(err, errn, "Out of memory.");
        return -CZ_ENOMEM;
    }
    j->rank = 0;                         /* somebody waits */
    kick();
    j->waiting++;
    while (!j->done && !j->gone && !*cancel)
        cz_sem_wait(&j->sem, -1);
    j->waiting--;
    j->takers -= j->takers > 0;
    if (*cancel || j->gone) {
        snprintf(err, errn, "Stopped.");
        if (j->gone && !j->waiting && !j->running)
            destroy(j);
        else if (!j->takers && !j->waiting)
            drop(j);
        return -CZ_ECANCELED;
    }
    int rc = j->rc;
    snprintf(err, errn, "%s", j->err);
    *r = j->res;
    if (j->takers && r->data) {          /* the last one gets the original */
        r->data = cz_malloc(r->len + 1);
        if (r->data)
            memcpy(r->data, j->res.data, r->len);
        else
            rc = -CZ_ENOMEM;
    } else {
        j->res.data = NULL;
    }
    settle(j);
    return rc;
}

void web_load_wake(void)
{
    for (job_t *j = L.first; j; j = j->next)
        for (int i = j->waiting; i; i--)
            cz_sem_post(&j->sem);
}

void web_load_page(void)
{
    if (L.files)
        CZ_LOGI("web", "files: %u for the page, %u at once, cache: %u used, %u asked for again, %u of them unchanged", (unsigned)L.files, (unsigned)L.most,
                (unsigned)web_cached_count.used, (unsigned)web_cached_count.asked, (unsigned)web_cached_count.held);
    memset(&web_cached_count, 0, sizeof web_cached_count);
    web_ahead_page();
    L.files = L.most = 0;
    for (job_t *j = L.first, *next; j; j = next) {
        next = j->next;
        j->tell = false;
        if (!j->keep || j->done)
            drop(j);
    }
    L.ntold = 0;
    L.near = false;
    L.room = PAGE_MAX;
    L.cache = L.next_cache;
    cz_free(L.text);
    L.text = NULL;
    kick();                              /* what is kept may have waited for a place */
}

int web_load_want(const char *url, int kind, const char *from, bool adopt, bool tell)
{
    if (!http(url) || strlen(url) >= WEB_URL_MAX || !L.room)
        return 0;
    job_t *j = by_name(url, kind);
    if (j) {
        j->takers += !adopt;
    } else {
        int n = 0;
        for (j = L.first; j; j = j->next)
            n += !j->data;
        j = n < WANTS ? add_file(url, kind, from) : NULL;
        if (!j)
            return 0;
    }
    int id = j->id;
    if (!j->done && tell)
        j->tell = true;
    bool done = j->done;
    kick();
    return done ? -id : id;
}

int web_load_near(const char *url, const char *from)
{
    if (!http(url) || strlen(url) >= WEB_URL_MAX || !L.room)
        return 1;                        /* a file on the card, or web_load() says no at once */
    job_t *j = by_name(url, WEB_LOAD_IMAGE);
    if (!j) {
        int n = 0;
        for (j = L.first; j; j = j->next)
            n += !j->data;
        j = n < WANTS ? add_file(url, WEB_LOAD_IMAGE, from) : NULL;
        if (!j)
            return -1;
    } else if (!j->near) {
        j->takers++;                     /* a script waits for it too */
    }
    j->near = true;
    if (j->done)
        return 1;
    kick();                              /* without memory for a thread it is over at once */
    return 0;
}

bool web_load_waits(void) { return L.ntold != 0; }
bool web_load_told(i32 *ev)
{
    while (L.ntold) {
        job_t *j = by_id(L.told[0]);
        memmove(L.told, L.told + 1, sizeof L.told[0] * (size_t)--L.ntold);
        if (!j)
            continue;
        ev[0] = WEB_LOAD_EVENT;
        ev[1] = j->id;
        ev[2] = !j->rc && (j->data || j->res.status < 400);
        ev[3] = 0;
        j->tell = false;
        settle(j);
        return true;
    }
    return false;
}

/* fetch(): head is "METHOD policy\n" and header lines; the body came before (WEB_STATE_BODY).  Its number; -1: too many;
 * -2: not while the display is off. */
static int ask(int flags, int cache, const char *url, size_t n, const char *head, size_t hn)
{
    size_t nb, sum = 0;
    void *body = web_state_body(&nb);
    int asks = 0, kept = 0;
    bool keep = (flags & WEB_DATA_KEEP) && !web_reading();
    for (job_t *j = L.first; j; j = j->next) {
        asks += j->data && !j->gone;
        kept += j->keep;
        sum += j->len;
    }
    char *u = n < WEB_URL_MAX && hn <= 8192 ? strndup(url, n) : NULL, *h = u ? strndup(head, hn) : NULL, *lines = h ? strchr(h, '\n') : NULL;
    size_t m = lines ? strcspn(h, " \n") : 0;
    job_t *j = NULL;
    int rc = asks >= ASKS || (asks && sum + nb > BODIES) ? -1 : !keep && !cz_display_is_on() && !web_reading() ? -2 : 0;
    if (!rc && lines && m < sizeof j->method && (j = add(u, web_engine_url(), 3)) != NULL) {
        snprintf(j->method, sizeof j->method, "%.*s", (int)m, h);
        j->policy = h[m] == ' ' && h[m + 1] != '\n' ? h[m + 1] : 0;
        j->data = true;
        j->flags = flags;
        j->go.cache = CZ_MAX(0, CZ_MIN(cache, WEB_CACHE_ONLY));
        j->headers = strdup(lines + 1);
        j->body = body;
        j->len = nb;
        body = NULL;
        if (keep && kept < KEEP) {       /* the page may be gone when it ends */
            j->keep = true;
            j->go.room = NULL;
        }
        j->tell = true;
        rc = j->id;
        if (!j->headers) {
            destroy(j);
            rc = 0;
        }
    }
    cz_free(body);
    cz_free(u);
    cz_free(h);
    kick();
    return rc;
}

static void text_of(web_reply_t *out, char *text, size_t n)
{
    cz_free(L.text);
    L.text = text;
    out->kind = text ? WEB_TEXT : WEB_NOTHING;
    out->text = text;
    out->len = n;
}

/* The answer to fetch(): its head as text, or "!" and what went wrong; web_js_body() has the rest. */
static void take(int id, web_reply_t *out)
{
    job_t *j = by_id(id);
    if (!j || !j->data || !j->done) {
        out->kind = WEB_NOTHING;
        return;
    }
    char *text = j->answer;
    j->answer = NULL;
    if (j->rc && (text = cz_malloc(sizeof j->err + 1)) != NULL)
        snprintf(text, sizeof j->err + 1, "!%s", j->err);
    web_js_give(j->res.data, j->res.len);
    j->res.data = NULL;
    text_of(out, text, text ? strlen(text) : 0);
    destroy(j);
}

typedef struct { const char *s; char *out; size_t n, cap; } scan_t;
static int scan(void *arg)
{
    scan_t *c = arg;
    c->n = web_imports(c->s, c->n, c->out, c->cap);
    return 0;
}

/* What a module imports: its address in the end, then a line for each. */
static void imports(int id, const char *s, size_t sn, web_reply_t *out)
{
    job_t *j = id ? by_id(id) : NULL;
    out->kind = WEB_NOTHING;
    if (id && (!j || j->kind != WEB_LOAD_MODULE || !j->done || j->rc || !j->res.data))
        return;
    if (j)
        s = (const char *)j->res.data, sn = j->res.len;
    char *text = cz_malloc(IMPORTS);
    if (!text)
        return;
    size_t n = (size_t)snprintf(text, IMPORTS, "%s\n", j ? j->res.url : "");
    scan_t c = { s, text + n, sn, IMPORTS - n };
    if (j)
        j->waiting++;                    /* it stays, although others run meanwhile */
    cz_away(scan, &c, 16384);            /* a megabyte takes 0.1 s and more */
    n += c.n;
    if (j && !--j->waiting && j->gone && !j->running)
        destroy(j);
    text_of(out, text, n);
}

void web_load_call(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn, web_reply_t *out)
{
    static const u8 kinds[] = { WEB_LOAD_SCRIPT, WEB_LOAD_MODULE, WEB_LOAD_JSON, WEB_LOAD_IMAGE, WEB_LOAD_SHEET };
    job_t *j;
    out->number = 0;
    switch (op) {
    case WEB_LOAD_ASK: out->number = ask(a[0], a[1], s, sn, t, tn); return;
    case WEB_LOAD_TAKE: take(a[0], out); return;
    case WEB_LOAD_DROP:
        j = by_id(a[0]);
        if (j && !j->data && --j->takers > 0)
            return;
        if (j && !j->waiting)
            drop(j);
        kick();                          /* its place is free */
        return;
    case WEB_LOAD_WANT: {
        char *u = sn < WEB_URL_MAX ? strndup(s, sn) : NULL;
        if (u && a[0] >= 0 && a[0] < (int)sizeof kinds)
            out->number = web_load_want(u, kinds[a[0]], web_engine_url(), a[1], a[2]);
        cz_free(u);
        return;
    }
    case WEB_LOAD_IMPORTS: imports(a[0], s, sn, out); return;
    default: out->number = -1; return;
    }
}
#endif
