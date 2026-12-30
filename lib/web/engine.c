/* The page renderer: a static library written in Blood (blood/session.blood on
 * top of blood-browser's packages), linked with tools/build.py --web LIB.a.
 * It keeps the page on the stack of one call, czweb_session(), which asks for
 * its work through the czweb_* functions below.
 *
 * That call computes on another core while there is one (cz/away.h).  What a czweb_* function needs of the kernel, HOME() makes
 * it do on the thread `web`, on core 0; the others only read and write memory that nobody looks at before the command is done. */
#ifdef CZ_WEB
#include <cz/away.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tls.h>
#include <cz/ui.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <cz/smp.h>
#include "beside.h"
#include "load.h"

i32 czweb_session(u32 w, u32 h, float scale);
i32 blood_thread_enter(void);
void blood_thread_leave(void);
i32 blood_last_trap_code(void);
const char *blood_last_trap_msg(void);

/* The library's thread-local variables (local-exec model, 16-byte TCB in front). */
extern const char __tls_data[], __tls_data_end[], __tls_end[];

#define MAX_LINKS   4000
#define STACK_SIZE  (2u << 20)       /* the renderer's */
#define CALLS_STACK (96u << 10)      /* the thread's, for HOME() */

static struct {
    bool tell;                           /* the app has found nothing in `done` */
    web_view_t v;
    cz_sem_t go, done;
    cz_sem_t turn;                   /* one command at a time: the app's or the scripts' */
    struct { u32 n[4]; const char *s[2]; size_t sn[2]; int rc; char *text; size_t len, cap; } dom;
    void *tls;
    cz_thread_t *self;
    int op;
    u32 top, left, how, node;
    char want[WEB_URL_MAX];
    char fragment[256];
    volatile bool cancel, dead;
    bool taken;                      /* the engine has the command and has not finished it */
    web_res_t res;                   /* what czweb_take hands over */
    char charset[32];
    u64 t0;
    u8 *stack;
#if defined(CZ_POOL_RESIDENT) && defined(CZ_OXIDE_SHELL)
    cz_away_t a;
#endif
    bool inside;                     /* in czweb_session() */
    bool shown;                      /* v.frame is the page from shown_top, shown_left on */
    u32 shown_top, shown_left;
    bool bars;                       /* bars of boxes that move sideways are in it, at places that depend on shown_top */
    u32 from, rows;                  /* WEB_OP_DRAW: only these; rows 0: all */
} E;

#define LCD_SCREEN ((web_screen_t){ CZ_LCD_WIDTH, CZ_LCD_HEIGHT - WEB_KEYS_H - CZ_UI_APP_Y, 1 })
web_screen_t web_screen = { CZ_LCD_WIDTH, CZ_LCD_HEIGHT - WEB_KEYS_H - CZ_UI_APP_Y, 1 };
static size_t frame_pixels(web_screen_t s) { return (size_t)s.w * s.h * s.dots * s.dots; }

/* Only the library looks at TPIDR_EL0, each core has its own, and an EL0 app replaces it: it is set
 * again after everything that may have let another thread run, or changed the core. */
static void use_tls(void)
{
    __asm__ volatile("msr tpidr_el0, %0" : : "r"(E.tls));
}

#if defined(CZ_POOL_RESIDENT) && defined(CZ_OXIDE_SHELL)
static u64 since;                        /* at home: it computes since then */
static u32 longest;
static void arrive(cz_away_t *a) { (void)a; use_tls(); if (!cz_on_worker()) since = cz_time_us(); }
static void rest(cz_away_t *a) { (void)a; longest = CZ_MAX(longest, (u32)(cz_time_us() - since)); cz_yield(); }
void web_engine_look(void)
{
    if (E.inside)
        cz_away_look(&E.a);
}
void web_engine_home(void (*fn)(void *), void *arg)
{
    if (E.inside)
        cz_away_call(&E.a, fn, arg);
    else
        fn(arg);
}
static int session(void *arg) { (void)arg; return czweb_session((u32)WEB_W, (u32)WEB_H, (float)web_screen.dots); }
static int run_session(void)
{
    extern const u8 __web_text[], __web_text_end[];      /* linker.ld */
    E.a = (cz_away_t){ .group = &web_cores, .from = __web_text, .to = __web_text_end, .arrive = arrive, .rest = rest,
                       .here = !cz_setting_get_int("web.render_core", 1) };
    E.inside = true;
    const int rc = cz_away_run(&E.a, E.stack, STACK_SIZE, session, NULL);
    E.inside = false;
    use_tls();
    CZ_LOGI("web", "the renderer was %u times on a core of its own, %u times on core 0", (unsigned)E.a.trips, (unsigned)E.a.home);
    return rc;
}
#else
static u32 longest;
void web_engine_look(void)
{
    if (E.inside && cz_should_yield()) {
        cz_yield();
        use_tls();
    }
}
void web_engine_home(void (*fn)(void *), void *arg) { fn(arg); use_tls(); }
static int run_session(void)
{
    E.inside = true;
    const int rc = czweb_session((u32)WEB_W, (u32)WEB_H, (float)web_screen.dots);
    E.inside = false;
    return rc;
}
#endif

/* A line for the log, from any core. */
static void say(void *s) { CZ_LOGW("web", "%s", (const char *)s); }
void web_engine_say(const char *fmt, ...)
{
    char s[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    web_engine_home(say, s);
}

/* i64 czweb_NAME(...) as the library calls it: home_NAME() with the same arguments (integers and pointers, 8 at most) on core 0. */
typedef struct { u64 a[8], fn; } home_t;
static void at_home(void *p)
{
    home_t *h = p;
    const u64 *a = h->a;
    h->a[0] = ((u64 (*)(u64, u64, u64, u64, u64, u64, u64, u64))h->fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
}
__attribute__((used)) static void go_home(home_t *h) { web_engine_home(at_home, h); }
__asm__(".text\n.align 4\nczweb_go_home:\n"
        "stp x29, x30, [sp, #-96]!\nmov x29, sp\n"
        "stp x0, x1, [sp, #16]\nstp x2, x3, [sp, #32]\nstp x4, x5, [sp, #48]\nstp x6, x7, [sp, #64]\nstr x16, [sp, #80]\n"
        "add x0, sp, #16\nbl go_home\nldr x0, [sp, #16]\nldp x29, x30, [sp], #96\nret\n");
#define HOME(name) __asm__(".text\n.align 2\n.globl czweb_" #name "\nczweb_" #name ":\n" \
                           "adrp x16, home_" #name "\nadd x16, x16, :lo12:home_" #name "\nb czweb_go_home\n"); \
                   __attribute__((used)) static

static unsigned heap_kb(void)
{
    cz_heap_stats_t st;
    cz_heap_stats(&st);
    return (unsigned)(st.used / 1024);
}

/* 16 bytes for the thread control block, then the variables. */
static size_t tls_size(void) { return 64 + (size_t)(__tls_end - __tls_data); }
static void tls_init(void)
{
    memset(E.tls, 0, tls_size());
    memcpy((u8 *)E.tls + 16, __tls_data, (size_t)(__tls_data_end - __tls_data));
}

static void finish(int rc)
{
    E.taken = false;
    if (E.op == WEB_OP_DOM) {            /* many a second, and the app does not wait for them */
        E.dom.rc = rc < 0 ? WEB_DOM_LOST : E.dom.rc;
        cz_sem_post(&E.done);
        return;
    }
    E.v.rc = rc;
    if (rc == 0)
        E.v.err[0] = 0;
    E.v.doing[0] = 0;
    if (E.op == WEB_OP_DRAW)
        web_prof_at(WEB_AT_DRAWN);
    CZ_LOGD("web", "command %d: %d in %u us", E.op, rc, (unsigned)(cz_time_us() - E.t0));
    cz_sem_post(&E.done);
    if (E.tell) {                        /* the app waits for its next event: not until that times out */
        E.tell = false;
        web_tell();
    }
}

/* ---- called by the library: with HOME() on core 0, else wherever it is ---- */
HOME(next) i32 home_next(u32 *arg, size_t n)
{
    /* the first command may come before this thread runs: then it is still to be taken */
    if (E.taken)
        finish(0);
    for (;;) {
        cz_sem_wait(&E.go, -1);
        E.taken = true;
        E.t0 = cz_time_us();
        if (E.op == WEB_OP_DOM) {
            memcpy(arg, E.dom.n, CZ_MIN(n * 4, sizeof E.dom.n));
            if (n >= 6)
                arg[4] = (u32)E.dom.sn[0], arg[5] = (u32)E.dom.sn[1];
            E.dom.rc = WEB_DOM_LOST;     /* unless something answers */
            return E.op;
        }
        if (E.op == WEB_OP_FETCH) {
            /* the old page stays until there is something to show instead */
            snprintf(E.v.doing, sizeof E.v.doing, "%s", E.want);
            int rc = web_load(E.want, WEB_LOAD_PAGE, NULL, &E.cancel, &E.res, E.v.err, sizeof E.v.err);
            finish(rc);
            continue;
        }
        if (E.op == WEB_OP_OPEN) {
            snprintf(E.v.url, sizeof E.v.url, "%s", E.res.url);
            snprintf(E.charset, sizeof E.charset, "%s", E.res.charset);
            E.v.status = E.res.status;
            E.v.picture = E.res.picture;
            E.v.posted = E.res.posted;
            E.v.no_eval = E.res.no_eval;
            E.v.title[0] = 0;
            web_load_page();
            E.v.loaded = true;
            E.t0 = cz_time_us();
        }
        if (E.op == WEB_OP_OPEN || E.op == WEB_OP_IMAGES || E.op == WEB_OP_FIND || E.op == WEB_OP_FRESH || E.op == WEB_OP_FONTS || E.op == WEB_OP_SLIDE || E.op == WEB_OP_SIZE) {
            E.v.nlinks = 0;
            E.v.nstrings = 0;
        }
        arg[0] = E.top;
        arg[1] = E.left;
        arg[2] = E.how;
        arg[3] = E.node;
        if (E.op == WEB_OP_DRAW) {
            arg[2] = E.from;
            arg[3] = E.rows;
            web_prof_at(WEB_AT_DRAW);
        }
        if (E.op == WEB_OP_SIZE) {
            arg[0] = (u32)WEB_W;
            arg[1] = (u32)WEB_H;
            arg[2] = (u32)web_screen.dots;
        }
        return E.op;
    }
}

HOME(load) i64 home_load(u32 kind, const u8 *url, size_t n)
{
    if (kind == WEB_LOAD_PAGE)
        return (i64)E.res.len;
    int rc = -CZ_EINVAL;
    if (n < WEB_URL_MAX && (kind == WEB_LOAD_FONT || !E.cancel)) {
        char *u = cz_malloc(n + 1), err[sizeof E.v.err];
        if (u) {
            memcpy(u, url, n);
            u[n] = 0;
            snprintf(E.v.doing, sizeof E.v.doing, "%s", kind == WEB_LOAD_FONT ? "Font" : u);
            rc = web_load(u, (int)kind, E.v.url, &E.cancel, &E.res, err, sizeof err);
            if (rc < 0 && kind != WEB_LOAD_FONT)
                CZ_LOGW("web", "a file of the page is left out: %s", err);    /* no addresses in the log */
            cz_free(u);
        }
    }
    return rc < 0 ? rc : (i64)E.res.len;
}

/* A file that czweb_load() will be asked for, or the scripts. */
HOME(want) i32 home_want(u32 kind, const u8 *url, size_t n)
{
    int rc = 0;
    char *u = n < WEB_URL_MAX && kind != WEB_LOAD_PAGE && kind != WEB_LOAD_FONT && kind <= WEB_LOAD_NEAR && !E.cancel ? strndup((const char *)url, n) : NULL;
    if (u && kind == WEB_LOAD_NEAR)
        rc = web_load_near(u, E.v.url);
    else if (u)
        web_load_want(u, (int)kind, E.v.url, kind != WEB_LOAD_IMAGE, false);     /* the others are asked for once each */
    cz_free(u);
    return rc;
}

i32 czweb_take(u8 *out, size_t n)
{
    memcpy(out, E.res.data, CZ_MIN(n, E.res.len));
    cz_free(E.res.data);
    E.res.data = NULL;
    E.res.len = 0;
    return 0;
}

bool web_js_no_eval(void) { return E.v.no_eval; }        /* for page.rs */

HOME(about) i32 home_about(u32 what, u8 *out, size_t n)
{
    char fonts[2] = { (char)('0' + CZ_MAX(0, CZ_MIN(cz_setting_get_int("web.fonts", 1), 2))), 0 };
    const char *s = what == 5 ? fonts : what == 0 ? E.v.url : what == 1 ? E.charset : what == 2 ? E.fragment
                  : what == 4 ? (web_same_site(E.v.url, E.res.url) ? "1" : "") : web_js_enabled() && !E.v.picture ? "1" : "";
    size_t l = CZ_MIN(strlen(s), n);
    memcpy(out, s, l);
    return (i32)l;
}

i32 czweb_wide(i32 w, i32 slides)
{
    E.v.width = w;
    E.v.slides = slides;
    return 0;
}

i32 czweb_slid(i32 yes)
{
    if (E.op != WEB_OP_DRAW) {
        E.v.slid = yes;
        return 0;
    }
    E.bars = yes;
    if (yes)
        E.from = E.rows = 0;             /* then all of it comes */
    return 0;
}

HOME(page) i32 home_page(i32 height, i32 at, const u8 *title, size_t n)
{
    E.v.height = height;
    E.v.at = at;
    n = CZ_MIN(n, sizeof E.v.title - 1);
    while (n && n == sizeof E.v.title - 1 && (title[n] & 0xc0) == 0x80)      /* not inside a character */
        n--;
    for (size_t i = 0; i < n; i++)
        E.v.title[i] = title[i] < ' ' ? ' ' : (char)title[i];
    E.v.title[n] = 0;
    CZ_LOGI("web", "page: %d px high, %d link pieces, at %d, %u us, renderer %u KB, heap %u KB, %u us at a stretch", (int)height, E.v.nlinks,
            (int)at, (unsigned)(cz_time_us() - E.t0), (unsigned)(web_engine_mapped() / 1024), heap_kb(),
            (unsigned)longest);
    longest = 0;
    return 0;
}

static bool grow(void **p, size_t need, size_t *cap, size_t each)
{
    if (need <= *cap)
        return true;
    size_t c = CZ_MAX(need, *cap * 2 + 64);
    void *q = cz_realloc(*p, c * each);
    if (!q)
        return false;
    *p = q;
    *cap = c;
    return true;
}

i32 czweb_link(u32 id, u32 info, i32 x, i32 y, i32 w, i32 h, const u8 *url, size_t n)
{
    web_view_t *v = &E.v;
    size_t cap = (size_t)v->clinks;
    if (v->nlinks >= MAX_LINKS || n >= WEB_URL_MAX || !grow((void **)&v->links, (size_t)v->nlinks + 1, &cap, sizeof *v->links))
        return 0;
    v->clinks = (int)cap;
    u32 at = (u32)v->nstrings;
    web_link_t *last = v->nlinks ? &v->links[v->nlinks - 1] : NULL;
    if (last && last->id == id) {
        at = last->url;
    } else {
        if (!grow((void **)&v->strings, v->nstrings + n + 1, &v->cstrings, 1))
            return 0;
        memcpy(v->strings + at, url, n);
        v->strings[at + n] = 0;
        v->nstrings += n + 1;
    }
    v->links[v->nlinks++] = (web_link_t){ id, at, x, y, w, h, info };
    return 0;
}

i32 czweb_pixels(const u8 *px, size_t n)
{
    web_prof_at(WEB_AT_PIXELS);
    const size_t row = (size_t)WEB_W * web_screen.dots, rows = (size_t)(E.rows ? E.rows : (u32)WEB_H) * web_screen.dots;
    u16 *to = E.v.frame + (size_t)E.from * web_screen.dots * row;
    for (size_t y = 0; y < rows && (y + 1) * row * 4 <= n; y++, to += row, px += row * 4) {
        for (size_t x = 0; x < row; x++)
            to[x] = CZ_RGB(px[x * 4], px[x * 4 + 1], px[x * 4 + 2]);
        if (y % 64 == 63)
            web_engine_look();
    }
    E.shown = true;
    E.shown_top = E.top;
    E.shown_left = E.left;
    return 0;
}

i32 czweb_word(u32 which, u8 *out, size_t n)
{
    memcpy(out, E.dom.s[which & 1], CZ_MIN(n, E.dom.sn[which & 1]));
    return 0;
}

i32 czweb_answer(i32 rc, const u8 *text, size_t n)
{
    E.dom.len = 0;
    E.dom.rc = rc;
    if (n && grow((void **)&E.dom.text, n, &E.dom.cap, 1)) {
        memcpy(E.dom.text, text, n);
        E.dom.len = n;
    }
    return 0;
}

HOME(rest) i32 home_rest(void)
{
    bool stop = web_js_rest();
    return stop;
}

i32 czweb_fonts(u32 n)
{
    E.v.fonts = (int)n;
    return 0;
}

i32 czweb_arrived(i32 n)
{
    E.v.arrived = n;
    return 0;
}

int web_engine_dom(u32 op, u32 a, u32 b, u32 c, const char *s, size_t sn, const char *t, size_t tn,
                   const char **text, size_t *n)
{
    *text = "";
    *n = 0;
    cz_sem_wait(&E.turn, -1);
    int rc = WEB_DOM_LOST;
    if (E.v.loaded && !E.dead) {
        E.dom.n[0] = op, E.dom.n[1] = a, E.dom.n[2] = b, E.dom.n[3] = c;
        E.dom.s[0] = s, E.dom.sn[0] = sn, E.dom.s[1] = t, E.dom.sn[1] = tn;
        E.op = WEB_OP_DOM;
        cz_sem_post(&E.go);
        cz_sem_wait(&E.done, -1);
        rc = E.dom.rc;
        *text = E.dom.len ? E.dom.text : "";
        *n = E.dom.len;
    }
    cz_sem_post(&E.turn);
    return rc;
}

int web_engine_save(u32 op, u32 a, u32 b, char **data, size_t *n)
{
    const char *text;
    *data = NULL;
    int rc = web_engine_dom(op, op == WEB_SAVE_JPEG ? E.left : 0, a, b, "", 0, "", 0, &text, n);
    if (rc != WEB_DOM_LOST && *n) {                  /* as large as a picture: nobody else needs it */
        *data = E.dom.text;
        E.dom.text = NULL;
        E.dom.len = E.dom.cap = 0;
    }
    return rc;
}

const char *web_engine_url(void) { return E.v.url; }

u8 *web_engine_script(const char *url, int kind, const volatile bool *cancel, size_t *n, char *from)
{
    web_res_t *r = cz_calloc(1, sizeof *r);
    char err[sizeof E.v.err];
    u8 *data = NULL;
    if (r) {
        int rc = web_load(url, kind, E.v.url, cancel, r, err, sizeof err);
        if (rc < 0 || r->status >= 400) {
            CZ_LOGW("web", "a file for the scripts is left out: %s", rc < 0 ? err : "not found");
            cz_free(r->data);
        } else {
            data = r->data ? r->data : cz_calloc(1, 1);
            *n = r->len;
            snprintf(from, WEB_URL_MAX, "%s", r->url);
        }
    }
    cz_free(r);
    return data;
}

void web_engine_rename(const char *url) { snprintf(E.v.url, sizeof E.v.url, "%.*s", (int)strcspn(url, "#"), url); }

/* ---- the thread ---- */
static void worker(void *arg)
{
    (void)arg;
    E.self = cz_thread_self();
    use_tls();
    blood_thread_enter();
    /* 1: told to quit.  0: a trap; the page is gone, a new session takes over. */
    while (run_session() != 1) {
        CZ_LOGE("web", "trap %d: %s", (int)blood_last_trap_code(), blood_last_trap_msg());
        E.v.loaded = false;
        E.v.height = E.v.nlinks = E.v.width = E.v.slides = 0;
        cz_free(E.res.data);
        E.res.data = NULL;
        if (!E.taken) {                   /* not even waiting works */
            E.dead = true;
            break;
        }
        blood_thread_leave();
        web_engine_reset();
        tls_init();
        blood_thread_enter();
        snprintf(E.v.err, sizeof E.v.err, "This page is too much for the browser.");
        finish(-CZ_EIO);
    }
    blood_thread_leave();
    web_engine_reset();
    E.self = NULL;
    cz_sem_post(&E.done);
}

web_view_t *web_engine_start(void)
{
    memset(&E, 0, sizeof E);
    cz_sem_init(&E.go, 0);
    cz_sem_init(&E.done, 0);
    cz_sem_init(&E.turn, 1);
    web_engine_limit((size_t)CZ_MAX(8, CZ_MIN(cz_setting_get_int("web.memory_mb", 256), 320)) << 20);
    E.tls = cz_memalign(64, tls_size());
    web_screen = LCD_SCREEN;
    E.v.frame = cz_calloc(frame_pixels(web_screen), 2);
#if defined(CZ_POOL_RESIDENT) && defined(CZ_OXIDE_SHELL)
    const size_t stack = CALLS_STACK;
    E.stack = cz_memalign(16, STACK_SIZE);
#else
    const size_t stack = STACK_SIZE;
    E.stack = cz_malloc(1);
#endif
    if (E.stack && E.tls && E.v.frame && web_engine_reset()) {
        tls_init();
        if (cz_thread_create("web", worker, NULL, stack, CZ_PRIO_LOW))
            return &E.v;
    }
    cz_free(E.stack);
    cz_free(E.tls);
    cz_free(E.v.frame);
    return NULL;
}

void web_engine_run(int op, u32 top, const char *url)
{
    cz_sem_wait(&E.turn, -1);            /* until web_engine_wait() says it is done */
    E.op = op;
    E.top = top;
    E.cancel = false;
    if (url) {
        size_t l = strcspn(url, "#");
        snprintf(E.want, sizeof E.want, "%.*s", (int)l, url);
        snprintf(E.fragment, sizeof E.fragment, "%s", url[l] ? url + l + 1 : "");
    }
    if (E.dead) {
        E.v.rc = -CZ_EIO;
        cz_sem_post(&E.done);
        return;
    }
    cz_sem_post(&E.go);
}

bool web_engine_size(int w, int h, int dots)
{
    const web_screen_t s = { w, h, dots };
    u16 *frame = cz_calloc(frame_pixels(s), 2);
    if (!frame)
        return false;
    cz_free(E.v.frame);                  /* the scripts, who may have a command running, never paint */
    E.v.frame = frame;
    E.shown = false;
    web_screen = s;
    web_engine_run(WEB_OP_SIZE, 0, NULL);
    web_engine_wait(-1);
    return true;
}

void web_engine_draw(u32 top, bool moved)
{
    const int by = (int)top - (int)E.shown_top, left = abs(by) < WEB_H ? WEB_H - abs(by) : 0;
    E.from = E.rows = 0;
    if (moved && by && left && E.shown && E.left == E.shown_left && !E.bars) {
        const size_t row = (size_t)WEB_W * web_screen.dots * web_screen.dots, skip = (size_t)abs(by) * row;
        memmove(E.v.frame + (by < 0 ? skip : 0), E.v.frame + (by > 0 ? skip : 0), (size_t)left * row * 2);
        E.from = by > 0 ? (u32)left : 0;
        E.rows = (u32)abs(by);
    }
    E.shown = false;                     /* until it is done */
    web_engine_run(WEB_OP_DRAW, top, NULL);
    web_engine_wait(-1);
}

void web_engine_left(int left) { E.left = (u32)CZ_MAX(0, left); }

void web_engine_slide(int how, u32 top, int node)
{
    E.how = (u32)how;                    /* only WEB_OP_SLIDE looks at these two */
    E.node = (u32)node;
    E.v.slid = false;
    web_engine_run(WEB_OP_SLIDE, top, NULL);
}

bool web_engine_wait(int timeout_ms)
{
    if (cz_sem_wait(&E.done, timeout_ms) != 0) {
        E.tell = true;
        return false;
    }
    E.tell = false;
    cz_sem_post(&E.turn);
    return true;
}
void web_engine_cancel(void)
{
    E.cancel = true;
    web_load_wake();
}

void web_engine_stop(void)
{
    if (!E.dead) {
        E.op = WEB_OP_QUIT;
        cz_sem_post(&E.go);
        cz_sem_wait(&E.done, -1);
    }
    web_load_page();
    cz_free(E.stack);
    cz_free(E.tls);
    cz_free(E.v.frame);
    cz_free(E.v.links);
    cz_free(E.v.strings);
    cz_free(E.dom.text);
    cz_free(E.res.data);
    cz_http_close_idle();                /* else they stay in the middle of what was the page's memory */
    memset(&E.v, 0, sizeof E.v);
    CZ_LOGI("web", "closed, renderer holds %u KB", (unsigned)(web_engine_mapped() / 1024));
}
#endif
