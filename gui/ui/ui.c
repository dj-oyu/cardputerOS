/* UI manager: app registry, app threads + event queues, key routing, HOME,
 * global hotkeys (brightness / volume), display wake handling (owner: gui/ui).
 *
 * Threads:
 *   "ui"      manager: app lifecycle, status bar refresh, overlay expiry,
 *             presents what non-app threads drew.  Sleeps on a wait queue.
 *   "uiinput" blocks in cz_input_get(), handles global keys and routes the
 *             rest to the foreground app's queue.
 *   "app:<id>" one per running app; main() gets events via cz_ui_get_event().
 * Nothing runs periodically except the 1 s status timer, which only redraws
 * (and flushes) when a displayed value changed.
 *
 * Desktop mode (wm.c): while an HDMI monitor is connected, apps run side by
 * side, each in a window with its own gfx context; fg is the focused one
 * (it gets the keys and is mirrored on the LCD).  Launching an app no
 * longer stops the foreground app, HOME opens the desktop's menu.  When the
 * monitor goes away the focused app returns to the LCD and the others are
 * asked to quit.
 */
#include "ui_priv.h"
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/hdmi.h>
#include <cz/elfapp.h>
#include <string.h>

/* ======================================================================
 * app registry (linker section .cz_app.*)
 * ====================================================================== */
extern const cz_app_t __app_start[], __app_end[];

/* apps registered at run time (cz_app_register: ELF apps) follow the built-in ones */
#define MAX_DYN_APPS 32
static const cz_app_t *dyn_apps[MAX_DYN_APPS];
static int ndyn;
static u32 app_gen;

static int nstatic(void) { return (int)(__app_end - __app_start); }

int cz_app_count(void) { return nstatic() + ndyn; }

const cz_app_t *cz_app_get(int index)
{
    if (index < 0)
        return NULL;
    if (index < nstatic())
        return &__app_start[index];
    index -= nstatic();
    return index < ndyn ? dyn_apps[index] : NULL;
}

bool cz_app_listed(const cz_app_t *a)
{
    return a && (a->main || a->run) && !(a->flags & CZ_APP_F_HIDDEN) && (!a->available || a->available());
}

const cz_app_t *cz_app_find(const char *id)
{
    if (!id)
        return NULL;
    const cz_app_t *a;
    for (int i = 0; (a = cz_app_get(i)); i++) {
        if (a->id && strcmp(a->id, id) == 0)
            return a;
    }
    return NULL;
}

u32 cz_app_generation(void) { return app_gen; }

static void apps_changed(void);

int cz_app_register(const cz_app_t *a)
{
    if (!a || !a->id || !a->id[0] || (!a->main && !a->run))
        return -CZ_EINVAL;
    if (cz_app_find(a->id))
        return -CZ_EEXIST;
    if (ndyn == MAX_DYN_APPS)
        return -CZ_ENOSPC;
    dyn_apps[ndyn++] = a;
    apps_changed();
    return 0;
}

void cz_app_unregister(const cz_app_t *a)
{
    for (int i = 0; i < ndyn; i++)
        if (dyn_apps[i] == a) {
            memmove(&dyn_apps[i], &dyn_apps[i + 1], (size_t)(ndyn - i - 1) * sizeof(dyn_apps[0]));
            ndyn--;
            apps_changed();
            return;
        }
}

/* ======================================================================
 * app contexts
 * ====================================================================== */
#define MAX_CTX   8
#define EVQ       32
#define PTRQ      16
#define QUIT_TIMEOUT_MS 3000
#define HOG_GRACE_MS    1000
#define APP_STACK (64 * 1024)

typedef struct app_ctx {
    const cz_app_t *app;
    void *arg;
    cz_thread_t *thread;
    bool used;            /* slot allocated */
    bool running;         /* main() has not returned yet */
    bool detached;        /* did not quit in time; no longer foreground */
    volatile bool quit, redraw, tick_pending;
    volatile bool text_input;   /* cz_ui_set_text_input(): F/Z/X/C stay letters */
    volatile bool pointer;      /* cz_ui_set_pointer(): wants CZ_UI_EV_POINTER */
    cz_ui_pointer_t pq[PTRQ];   /* pointer events (motion coalesced) */
    u32 ph, pt;
    bool fullscreen;
    bool reflow;          /* cz_ui_set_reflow(): any screen size */
    bool full;            /* cz_ui_set_window_full(): for a new window (a monitor plugged in) */
    bool max;             /* cz_ui_set_window_max(): the same */
    bool panel;           /* cz_ui_set_lcd_panel(): the same */
    cz_gfx_ctx_t *drew;   /* between cz_ui_lcd_begin() and _end(): where it drew before */
    cz_waitq_t wq;
    cz_key_event_t q[EVQ];
    u32 qh, qt;
    cz_timer_t tick_timer;
    int tick_ms;
    cz_sem_t done;
    int         waiters;        /* threads in wait_done(): the slot is not reused */
    u64 started_ms;
    wm_win_t *win;        /* desktop window (desktop mode) */
} app_ctx_t;

static app_ctx_t ctxs[MAX_CTX];
static app_ctx_t *fg;
static bool ui_started;

static cz_waitq_t mgr_wq;
static volatile u32 mgr_flags;
static const cz_app_t *pending_app;
static void *pending_arg;
static cz_timer_t status_timer;
static bool status_polling;            /* the 1 s status timer runs (not while the display sleeps) */
static bool display_was_on = true;
static int launcher_fast_exits;

static void fallback_main(void *arg);
static const cz_app_t *launcher_app(void);
static const cz_app_t fallback_app = {
    .id = "ui.menu", .title = "Apps", .glyph = 'A', .main = fallback_main, .flags = CZ_APP_F_HIDDEN,
};

static app_ctx_t *self_ctx(void)
{
    /* set for the app thread and inherited by the threads it creates */
    app_ctx_t *t = cz_thread_local(CZ_TLS_UI);
    if (t && t->used && t->running)
        return t;
    cz_thread_t *me = cz_thread_self();
    for (int i = 0; i < MAX_CTX; i++)
        if (ctxs[i].used && ctxs[i].running && ctxs[i].thread == me)
            return &ctxs[i];
    return NULL;
}

/* app context of the caller, else the foreground app (helper threads) */
static app_ctx_t *caller_ctx(void)
{
    app_ctx_t *c = self_ctx();
    return c ? c : fg;
}

void ui_post(u32 flags)
{
    mgr_flags |= flags;
    cz_waitq_wake_all(&mgr_wq);
}

bool cz_ui_running(void) { return ui_started; }
const cz_app_t *cz_ui_foreground(void) { return fg ? fg->app : NULL; }

/* ======================================================================
 * events
 * ====================================================================== */
static void ctx_push_key(app_ctx_t *c, const cz_key_event_t *ev)
{
    if (!c || c->quit)
        return;
    if (c->qh - c->qt >= EVQ)
        c->qt++;                       /* full: drop the oldest event */
    c->q[c->qh % EVQ] = *ev;
    c->qh++;
    cz_waitq_wake_all(&c->wq);
}

/* A pointer event for app c (owner NULL = the foreground app).  Apps that
 * did not ask for pointer events get the wheel as keys: UP / DOWN (text
 * input apps: Shift+UP / DOWN, three per detent, the terminal's scrollback). */
static void push_wheel_keys(app_ctx_t *c, int n, bool vertical)
{
    bool text = c->text_input || (c->app->flags & CZ_APP_F_TEXT_INPUT);
    cz_key_event_t k = { 0 };
    k.code = vertical ? (n > 0 ? CZ_KEY_UP : CZ_KEY_DOWN) : (n > 0 ? CZ_KEY_RIGHT : CZ_KEY_LEFT);
    k.mods = text && vertical ? CZ_MOD_SHIFT : 0;
    int reps = CZ_MIN(n < 0 ? -n : n, 8) * (text && vertical ? 3 : 1);
    for (int i = 0; i < reps; i++) {
        k.action = CZ_KEY_PRESSED;
        ctx_push_key(c, &k);
        k.action = CZ_KEY_RELEASED;
        ctx_push_key(c, &k);
    }
}

void ui_pointer_to_app(void *owner, const cz_ui_pointer_t *p)
{
    app_ctx_t *c = owner ? owner : fg;
    if (!c || !c->used || !c->running || c->quit)
        return;
    if (!c->pointer) {
        if (p->wheel)
            push_wheel_keys(c, p->wheel, true);
        if (p->pan)
            push_wheel_keys(c, p->pan, false);
        return;
    }
    bool motion = !p->pressed && !p->released && !p->wheel && !p->pan;
    if (c->ph != c->pt && motion) {
        cz_ui_pointer_t *last = &c->pq[(c->ph - 1) % PTRQ];
        if (!last->pressed && !last->released && !last->wheel && !last->pan) {
            *last = *p;                /* moves only: keep the newest */
            cz_waitq_wake_all(&c->wq);
            return;
        }
    }
    if (c->ph - c->pt >= PTRQ)
        c->pt++;
    c->pq[c->ph % PTRQ] = *p;
    c->ph++;
    cz_waitq_wake_all(&c->wq);
}

bool ui_pointer_wanted(void *owner)
{
    app_ctx_t *c = owner ? owner : fg;
    return c && c->used && c->running && c->pointer;
}

bool cz_ui_set_pointer(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return false;
    bool was = c->pointer;
    c->pointer = on;
    if (!on)
        c->pt = c->ph;                 /* drop what it will not read */
    return was;
}

int cz_ui_get_event(cz_ui_event_t *ev, int timeout_ms)
{
    memset(ev, 0, sizeof(*ev));
    app_ctx_t *c = caller_ctx();
    if (!c) {
        if (timeout_ms > 0)
            cz_sleep_ms((u32)timeout_ms);
        else if (timeout_ms < 0)
            cz_sleep_ms(1000);
        return CZ_UI_EV_NONE;
    }
    u64 deadline = timeout_ms < 0 ? ~0ULL : cz_time_ms() + (u64)timeout_ms;
    for (;;) {
        if (c->quit) {
            ev->type = CZ_UI_EV_QUIT;
            return ev->type;
        }
        if (c->redraw) {
            c->redraw = false;
            ev->type = CZ_UI_EV_REDRAW;
            return ev->type;
        }
        if (c->qh != c->qt) {
            ev->key = c->q[c->qt % EVQ];
            c->qt++;
            ev->type = CZ_UI_EV_KEY;
            return ev->type;
        }
        if (c->ph != c->pt) {
            ev->ptr = c->pq[c->pt % PTRQ];
            c->pt++;
            if (c->pointer) {
                ev->type = CZ_UI_EV_POINTER;
                return ev->type;
            }
            continue;
        }
        if (c->tick_pending) {
            c->tick_pending = false;
            ev->type = CZ_UI_EV_TICK;
            return ev->type;
        }
        u64 now = cz_time_ms();
        if (timeout_ms >= 0 && now >= deadline)
            return CZ_UI_EV_NONE;
        bool go = cz_thread_set_intr(true);      /* an ELF app that is ended leaves here */
        if (go)
            cz_waitq_wait(&c->wq, timeout_ms < 0 ? -1 : (int)(deadline - now));
        if (!cz_thread_set_intr(false) || !go) {
            ev->type = CZ_UI_EV_QUIT;
            return ev->type;
        }
    }
}

bool cz_ui_should_quit(void)
{
    app_ctx_t *c = caller_ctx();
    return c ? c->quit : false;
}

static void tick_cb(cz_timer_t *t, void *arg)
{
    app_ctx_t *c = arg;
    if (!c->used || !c->running)
        return;
    if (!cz_display_is_on() && !(c->app->flags & CZ_APP_F_BACKGROUND_TICK))
        return;                         /* screen off: let the CPU sleep */
    c->tick_pending = true;
    cz_waitq_wake_all(&c->wq);
}

void cz_ui_set_tick(int period_ms)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return;
    cz_timer_stop(&c->tick_timer);
    c->tick_pending = false;
    c->tick_ms = period_ms > 0 ? period_ms : 0;
    if (c->tick_ms)
        cz_timer_start(&c->tick_timer, (u32)c->tick_ms, (u32)c->tick_ms, tick_cb, c);
}

void cz_ui_request_redraw(void)
{
    if (fg && fg->running) {
        fg->redraw = true;
        cz_waitq_wake_all(&fg->wq);
    }
}

void cz_ui_request_tick(void)
{
    if (fg && fg->running) {
        fg->tick_pending = true;
        cz_waitq_wake_all(&fg->wq);
    }
}

void ui_repost_redraw(void)
{
    app_ctx_t *c = caller_ctx();
    if (c)
        c->redraw = true;
}

void cz_ui_inject_key(const cz_key_event_t *ev)
{
    if (fg && fg->running)
        ctx_push_key(fg, ev);
}

/* ======================================================================
 * screen areas
 * ====================================================================== */
/* the caller's app (its window on the desktop), else the foreground app */
bool ui_is_fullscreen(void)
{
    app_ctx_t *c = caller_ctx();
    return c && c->fullscreen;
}

static cz_rect_t rect_of(const app_ctx_t *c)
{
    if (c && c->fullscreen)
        return cz_rect_xywh(0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT);
    return cz_rect_xywh(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H);
}

/* on the desktop the window's screen, which may be larger than the LCD */
cz_rect_t ui_app_rect(void)
{
    app_ctx_t *c = caller_ctx();
    cz_rect_t r = rect_of(c);
    if (c && c->win) {
        const cz_gfx_t *g = &wm_win_gctx(c->win)->screen;
        r.x1 = g->width;
        r.y1 = g->height;
    }
    return r;
}

int cz_ui_app_y(void) { return ui_is_fullscreen() ? 0 : CZ_UI_APP_Y; }

/* LCD limit = the foreground app's area; keeps an off-screen target intact */
static void apply_layout(void)
{
    cz_rect_t r = rect_of(fg);
    cz_gfx_ctx_t *was = cz_gfx_ctx_bind(NULL, cz_gfx_ctx_default());
    cz_gfx_t *prev = cz_gfx_set_target(NULL);
    cz_gfx_set_limit(&r);
    cz_gfx_set_target(prev);
    cz_gfx_ctx_bind(NULL, was);
    ui_status_hidden(fg && fg->fullscreen);
}

void cz_ui_set_fullscreen(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c || c->fullscreen == on)
        return;
    c->fullscreen = on;
    if (c->win)
        wm_win_set_fullscreen(c->win, on);
    if (c != fg)
        return;
    apply_layout();
    if (!on)
        ui_status_refresh(true);
}

bool cz_ui_set_reflow(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return false;
    bool was = c->reflow;
    c->reflow = on;
    if (c->win)
        wm_win_set_reflow(c->win, on);
    return was;
}

void cz_ui_set_lcd_view(int x, int y)
{
    app_ctx_t *c = caller_ctx();
    if (c && c->win)
        wm_win_set_lcd_view(c->win, x, y);
}

bool cz_ui_set_window_full(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return false;
    bool was = c->win ? wm_win_is_full(c->win) : c->full;
    c->full = on;
    wm_win_set_full(c->win, on);
    return was;
}

bool cz_ui_set_window_max(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return false;
    bool was = c->win ? wm_win_is_max(c->win) : c->max;
    c->max = on;
    wm_win_set_max(c->win, on);
    return was;
}

bool cz_ui_set_lcd_panel(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return false;
    bool was = c->panel;
    c->panel = on;
    wm_win_set_lcd_panel(c->win, on);
    return was;
}

bool cz_ui_lcd_begin(void)
{
    app_ctx_t *c = self_ctx();
    cz_gfx_ctx_t *lcd = c && !c->drew ? wm_win_lcd_panel(c->win) : NULL;
    if (!lcd)
        return false;
    c->drew = cz_gfx_ctx_bind(NULL, lcd);
    return true;
}

void cz_ui_lcd_end(void)
{
    app_ctx_t *c = self_ctx();
    if (!c || !c->drew)
        return;
    cz_gfx_ctx_bind(NULL, c->drew);
    c->drew = NULL;
    wm_win_lcd_panel_done(c->win);
}

bool cz_ui_over_ready(void)
{
    app_ctx_t *c = self_ctx();
    return c && wm_win_over_ready(c->win);
}

bool cz_ui_set_over(const cz_ui_over_t *o)
{
    app_ctx_t *c = self_ctx();
    return c && wm_win_set_over(c->win, o);
}

void cz_ui_over_last(void)
{
    app_ctx_t *c = self_ctx();
    if (c)
        wm_win_over_last(c->win);
}

bool cz_ui_over_frame(const void *px)
{
    app_ctx_t *c = self_ctx();
    return c && wm_win_over_frame(c->win, px);
}

bool ui_modal_ok(void)
{
    return ui_started && caller_ctx() != NULL;
}

void cz_ui_set_title(const char *title)
{
    app_ctx_t *me = self_ctx();
    if (me && me->win)
        wm_win_set_title(me->win, title);
    if (me && me != fg)
        return;                         /* background app: not on the LCD */
    ui_status_set_title(title);
    if (ui_started)
        ui_post(UI_MF_PRESENT);
}

/* ======================================================================
 * app lifecycle
 * ====================================================================== */
static void app_entry(void *arg)
{
    app_ctx_t *c = arg;
    c->thread = cz_thread_self();
    CZ_LOGI(UI_TAG, "app %s started", c->app->id);
    if (c->app->run)
        c->app->run(c->app, c->arg);
    else
        c->app->main(c->arg);
    cz_timer_stop(&c->tick_timer);
    c->running = false;
    CZ_LOGI(UI_TAG, "app %s exited", c->app->id);
    cz_sem_post(&c->done);
    ui_post(UI_MF_EXITED);
}

static app_ctx_t *ctx_alloc(void)
{
    for (int i = 0; i < MAX_CTX; i++) {
        app_ctx_t *c = &ctxs[i];
        if (c->used && !c->running && c != fg) {
            if (c->win)               /* reap finished contexts */
                wm_win_destroy(c->win);
            c->win = NULL;
            c->used = false;
            cz_thread_local_replace(CZ_TLS_UI, c, NULL);
        }
        if (!c->used && !c->waiters) {
            memset(c, 0, sizeof(*c));
            c->used = true;
            cz_waitq_init(&c->wq);
            cz_sem_init(&c->done, 0);
            return c;
        }
    }
    return NULL;
}

/* Wait for an app that was told to quit.  An ELF app that does not is ended
 * by force: after a second when it keeps the CPU (a loop without a wait),
 * else when the time is up. */
static bool wait_done(app_ctx_t *c)
{
    c->waiters++;
    bool ok = cz_sem_wait(&c->done, HOG_GRACE_MS) == 0;
    if (!ok) {
        if (c->running && cz_elfapp_abort(c->thread, true))
            CZ_LOGW(UI_TAG, "app %s keeps the CPU and does not quit; ending it", c->app->id);
        ok = cz_sem_wait(&c->done, QUIT_TIMEOUT_MS - HOG_GRACE_MS) == 0;
        if (!ok && c->running && cz_elfapp_abort(c->thread, false)) {
            CZ_LOGW(UI_TAG, "app %s does not quit; ending it", c->app->id);
            ok = cz_sem_wait(&c->done, HOG_GRACE_MS) == 0;
        }
    }
    c->waiters--;
    return ok;
}

/* Ask the foreground app to quit and wait (bounded) for it. */
static void stop_foreground(void)
{
    app_ctx_t *c = fg;
    if (!c)
        return;
    fg = NULL;
    if (c->running) {
        c->quit = true;
        cz_waitq_wake_all(&c->wq);
        if (!wait_done(c)) {
            CZ_LOGW(UI_TAG, "app %s did not quit within %d ms; detaching it", c->app->id, QUIT_TIMEOUT_MS);
            c->detached = true;
            cz_timer_stop(&c->tick_timer);
        }
    }
}

static app_ctx_t *find_running(const cz_app_t *app)
{
    for (int i = 0; i < MAX_CTX; i++)
        if (ctxs[i].used && ctxs[i].running && !ctxs[i].quit && !ctxs[i].detached && ctxs[i].app == app)
            return &ctxs[i];
    return NULL;
}

static int start_app(const cz_app_t *app, void *arg)
{
    if (wm_active()) {
        /* desktop: apps run side by side; a running one comes to the front */
        app_ctx_t *r = find_running(app);
        if (r && r->win) {
            wm_win_focus(r->win);
            return 0;
        }
    } else {
        stop_foreground();
    }
    app_ctx_t *c = ctx_alloc();
    if (!c) {
        CZ_LOGE(UI_TAG, "no free app slot for %s", app->id);
        return -CZ_ENOMEM;
    }
    c->app = app;
    c->arg = arg;
    c->running = true;
    c->fullscreen = (app->flags & CZ_APP_F_FULLSCREEN) != 0;
    c->started_ms = cz_time_ms();
    if (wm_active()) {
        c->win = wm_win_create(c, app, c->fullscreen);
        if (!c->win) {
            c->running = false;
            c->used = false;
            cz_ui_toast("Too many windows", 1500);
            return -CZ_ENOMEM;
        }
    }
    fg = c;

    /* fresh screen for the new app */
    const cz_theme_t *t = cz_theme();
    apply_layout();
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_target(NULL);
    cz_gfx_set_clip(NULL);
    cz_gfx_clear(t->bg);
    cz_gfx_restore(&st);
    cz_gfx_set_target(NULL);
    cz_gfx_set_clip(NULL);
    ui_status_set_title(app->title ? app->title : app->id);
    if (!c->fullscreen)
        ui_status_refresh(true);

    char name[24] = "app:";
    strlcat(name, app->id, sizeof(name));
    cz_thread_t *th = cz_thread_create(name, app_entry, c, APP_STACK, CZ_PRIO_NORMAL);
    if (!th) {
        CZ_LOGE(UI_TAG, "cannot create thread for %s", app->id);
        c->running = false;
        c->used = false;
        if (c->win)
            wm_win_destroy(c->win);
        c->win = NULL;
        fg = NULL;
        return -CZ_ENOMEM;
    }
    c->thread = th;
    cz_thread_set_local(th, CZ_TLS_UI, c);
    cz_thread_set_local(th, CZ_TLS_GFX, NULL);
    if (c->win) {
        cz_gfx_ctx_bind(th, wm_win_gctx(c->win));
        wm_win_focus(c->win);
    }
    return 0;
}

/* ======================================================================
 * desktop mode (wm.c)
 * ====================================================================== */
void ui_wm_focus(void *owner)
{
    app_ctx_t *c = owner;
    if (!c || !c->used || c == fg)
        return;
    fg = c;
    apply_layout();
    ui_status_set_title(c->app->title ? c->app->title : c->app->id);
    if (!c->fullscreen)
        ui_status_refresh(true);
}

void ui_wm_unfocus(const char *title)
{
    fg = NULL;                           /* keys go to no app; the app keeps running */
    apply_layout();
    ui_status_set_title(title);
    ui_status_refresh(true);
}

void ui_wm_close(void *owner)
{
    app_ctx_t *c = owner;
    if (!c || !c->used || !c->running)
        return;
    c->quit = true;
    cz_waitq_wake_all(&c->wq);
}

void ui_wm_redraw(void *owner)
{
    app_ctx_t *c = owner;
    if (!c || !c->used || !c->running)
        return;
    c->redraw = true;
    cz_waitq_wake_all(&c->wq);
}

static void lcd_clear_app_area(void)
{
    cz_gfx_ctx_t *was = cz_gfx_ctx_bind(NULL, cz_gfx_ctx_default());
    cz_gfx_state_t st;
    cz_gfx_save(&st);
    cz_gfx_set_target(NULL);
    cz_gfx_set_clip(NULL);
    cz_gfx_clear(cz_theme()->bg);
    cz_gfx_restore(&st);
    cz_gfx_ctx_bind(NULL, was);
}

static volatile bool wm_restart_req;

/* `wm restart`: apply wm.* settings through the manager, which also starts
 * or stops the desktop as wm.enable now says */
void ui_wm_restart(void)
{
    wm_restart_req = true;
    ui_post(UI_MF_DESKTOP);
}

void cz_ui_desktop_apply(void) { ui_wm_restart(); }

static void desktop_update(void)
{
    bool want = cz_hdmi_connected() && cz_setting_get_int("wm.enable", 1) != 0;
    bool restart = wm_restart_req;
    wm_restart_req = false;
    if (want && !wm_active()) {
        if (wm_start() != 0)
            return;
        /* every running app gets a window and repaints into it */
        for (int i = 0; i < MAX_CTX; i++) {
            app_ctx_t *c = &ctxs[i];
            if (!c->used || !c->running || c->detached)
                continue;
            c->win = wm_win_create(c, c->app, c->fullscreen);
            if (!c->win)
                continue;
            wm_win_set_reflow(c->win, c->reflow);
            wm_win_set_max(c->win, c->max);
            wm_win_set_full(c->win, c->full);
            wm_win_set_lcd_panel(c->win, c->panel);
            cz_gfx_ctx_bind(c->thread, wm_win_gctx(c->win));
            c->redraw = true;
            cz_waitq_wake_all(&c->wq);
        }
        if (fg && fg->win)
            wm_win_focus(fg->win);
    } else if (want && (restart || wm_mode_changed())) {
        wm_restart();                    /* another monitor, or new settings */
    } else if (!want && wm_active()) {
        /* the focused app comes back to the LCD, the others are closed */
        if (!fg)
            ui_wm_focus(wm_any_owner());     /* an empty workspace was shown */
        for (int i = 0; i < MAX_CTX; i++) {
            app_ctx_t *c = &ctxs[i];
            if (!c->used || !c->win)
                continue;
            cz_gfx_ctx_t *wc = wm_win_gctx(c->win);
            c->win = NULL;
            if (c == fg) {
                cz_gfx_ctx_rebind_all(wc, NULL);           /* its helper threads too */
                c->redraw = true;
            } else if (c->running) {
                cz_gfx_ctx_rebind_all(wc, wm_sink_ctx());
                c->quit = true;
            }
            cz_waitq_wake_all(&c->wq);
        }
        wm_stop();
        apply_layout();
        lcd_clear_app_area();
        if (fg && !fg->fullscreen)
            ui_status_refresh(true);
        if (!fg)
            start_app(launcher_app(), NULL);
    }
}

static void hdmi_cb(bool connected, void *arg)
{
    (void)arg;
    /* a monitor plugged in while the display sleeps: wake up, as for a key (else its
     * picture would stay on until the next sleep) */
    if (connected && !wm_active() && UI_HAVE(cz_pm_state) && UI_HAVE(cz_pm_activity) && cz_pm_state() == CZ_PM_SLEEP &&
        cz_setting_get_int("wm.enable", 1))
        cz_pm_activity();
    ui_post(UI_MF_DESKTOP);
}

static const cz_app_t *launcher_app(void)
{
    const cz_app_t *a = cz_app_find("launcher");
    if (a && launcher_fast_exits < 3)
        return a;
    return &fallback_app;
}

/* the app list changed: the launcher (wherever it runs) rebuilds its tiles */
static void apps_changed(void)
{
    app_gen++;
    app_ctx_t *l = find_running(launcher_app());
    if (l) {
        l->redraw = true;
        cz_waitq_wake_all(&l->wq);
    }
}

int cz_app_launch(const char *id, void *arg)
{
    const cz_app_t *a = cz_app_find(id);
    if (!a) {
        if (id && strcmp(id, fallback_app.id) == 0)
            a = &fallback_app;
        else
            return -CZ_ENOENT;
    }
    if (!ui_started)
        return -CZ_ENODEV;
    /* already in front (on the desktop its window may be minimised: raise it) */
    if (fg && fg->app == a && fg->running && !fg->quit && !(fg->win && wm_active()))
        return 0;
    pending_app = a;
    pending_arg = arg;
    ui_post(UI_MF_LAUNCH);
    return 0;
}

int cz_app_quit(const char *id)
{
    for (int i = 0; i < MAX_CTX; i++) {
        app_ctx_t *c = &ctxs[i];
        if (!c->used || !c->running || !id || strcmp(c->app->id, id))
            continue;
        if (c->thread == cz_thread_self())
            return -CZ_EINVAL;
        c->quit = true;                     /* as ui_wm_close: the app returns, the UI follows */
        cz_waitq_wake_all(&c->wq);
        if (!wait_done(c))
            return -CZ_ETIMEDOUT;
        cz_sem_post(&c->done);              /* for stop_foreground, should it wait too */
        return 0;
    }
    return -CZ_ENOENT;
}

void cz_ui_home(void) { ui_post(UI_MF_HOME); }

/* ======================================================================
 * input thread: global keys + routing
 * ====================================================================== */
bool cz_ui_set_text_input(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c)
        return false;
    bool prev = c->text_input;
    c->text_input = on;
    return prev;
}

bool cz_ui_nav_keys_active(void)
{
    app_ctx_t *c = fg;
    if (!c || !c->running || c->quit || c->text_input || (c->app->flags & CZ_APP_F_TEXT_INPUT))
        return false;
    return cz_setting_get_int("input.nav_keys", 1) != 0;
}

/* Arrows without Fn (see cz_ui_set_text_input): F Z X C, the inverted T of the
 * Fn layer, become Up Left Down Right.  Decided at the press; the repeats and
 * the release of that key follow the decision even if the mode changed.  An
 * external keyboard (CZ_KEY_SRC_EXT) has arrow keys: its letters stay letters. */
static const u16 nav_from[4] = { CZ_KEY_F, CZ_KEY_Z, CZ_KEY_X, CZ_KEY_C };
static const u16 nav_to[4] = { CZ_KEY_UP, CZ_KEY_LEFT, CZ_KEY_DOWN, CZ_KEY_RIGHT };
static u8 nav_latched;                 /* bit i: nav_from[i] is down as an arrow */

static void nav_remap(cz_key_event_t *ev)
{
    int i = 0;
    while (i < 4 && ev->code != nav_from[i])
        i++;
    if (i == 4)
        return;
    if (ev->action == CZ_KEY_PRESSED) {
        bool plain = !(ev->mods & (CZ_MOD_SHIFT | CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_SYM | CZ_MOD_FN)) &&
                     ev->src != CZ_KEY_SRC_EXT;
        if (plain && cz_ui_nav_keys_active())
            nav_latched |= (u8)(1u << i);
        else
            nav_latched &= (u8)~(1u << i);
    }
    if (!(nav_latched & (1u << i)))
        return;
    ev->code = nav_to[i];
    ev->ch = 0;
    if (ev->action == CZ_KEY_RELEASED)
        nav_latched &= (u8)~(1u << i);
}

/* The Home key of an external keyboard is an editing key (line start, first
 * item) for the app: HOME is Fn+Esc there too, or the Windows key alone
 * (ext_meta_tap). */
static bool is_global_code(const cz_key_event_t *ev)
{
    return (ev->code == CZ_KEY_HOME && ev->src != CZ_KEY_SRC_EXT) || ev->code == CZ_KEY_BRIGHTNESSUP ||
           ev->code == CZ_KEY_BRIGHTNESSDOWN || ev->code == CZ_KEY_VOLUMEUP ||
           ev->code == CZ_KEY_VOLUMEDOWN || ev->code == CZ_KEY_MUTE ||
           (ev->code == CZ_KEY_ESC && (ev->mods & CZ_MOD_FN));
}

/* An external keyboard's Windows / Command key pressed and released with no
 * other key or modifier in between is HOME.  Decided here, after the power
 * manager's input hook: a tap that only woke the screen never arrives. */
static bool meta_tap;

static bool ext_meta_tap(const cz_key_event_t *ev)
{
    bool meta = ev->src == CZ_KEY_SRC_EXT && (ev->code == CZ_KEY_LEFTMETA || ev->code == CZ_KEY_RIGHTMETA);
    if (!meta) {
        if (ev->action != CZ_KEY_RELEASED)
            meta_tap = false;                    /* another key (or its repeat) */
        return false;
    }
    if (ev->action == CZ_KEY_PRESSED) {
        meta_tap = !(ev->mods & (CZ_MOD_SHIFT | CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_SYM));
        return false;
    }
    if (ev->action != CZ_KEY_RELEASED || !meta_tap || (ev->mods & CZ_MOD_FN))
        return false;                            /* the other Windows key is still down */
    meta_tap = false;
    return true;
}

/* CZ_APP_F_RAW_HOME: the keyboard's Fn+K goes to the app; the release follows
 * its press even if Fn was let go first. */
static bool home_to_app;

static bool handle_global(const cz_key_event_t *ev)
{
    if (ev->code == CZ_KEY_HOME) {
        if (ev->action != CZ_KEY_RELEASED)
            home_to_app = (ev->mods & CZ_MOD_FN) && fg && fg->running && !fg->quit &&
                          (fg->app->flags & CZ_APP_F_RAW_HOME);
        if (home_to_app)
            return false;
    }
    if (!is_global_code(ev))
        return false;
    if (ev->action == CZ_KEY_RELEASED)
        return true;                    /* swallow the matching release */
    switch (ev->code) {
    case CZ_KEY_HOME:
    case CZ_KEY_ESC:
        if (ev->action == CZ_KEY_PRESSED)
            ui_post(UI_MF_HOME);
        return true;
    case CZ_KEY_BRIGHTNESSUP:
    case CZ_KEY_BRIGHTNESSDOWN: {
        int b = cz_display_get_backlight();
        b = (b + 5) / 10 * 10 + (ev->code == CZ_KEY_BRIGHTNESSUP ? 10 : -10);
        b = CZ_CLAMP(b, 10, 100);
        cz_display_set_backlight(b);
        cz_setting_set_int("display.brightness", b);
        cz_ui_osd("Brightness", b, 0);
        return true;
    }
    case CZ_KEY_VOLUMEUP:
    case CZ_KEY_VOLUMEDOWN: {
        int v = cz_audio_get_volume();
        v = (v + 2) / 5 * 5 + (ev->code == CZ_KEY_VOLUMEUP ? 5 : -5);
        v = CZ_CLAMP(v, 0, 100);
        cz_audio_set_volume(v);
        cz_setting_set_int("audio.volume", v);
        cz_ui_osd(v ? "Volume" : "Muted", v, 0);
        return true;
    }
    case CZ_KEY_MUTE: {
        if (ev->action != CZ_KEY_PRESSED)
            return true;
        int v = cz_audio_get_volume();
        if (v > 0) {
            cz_setting_set_int("audio.unmute_volume", v);
            v = 0;
        } else {
            v = CZ_CLAMP(cz_setting_get_int("audio.unmute_volume", 50), 5, 100);
        }
        cz_audio_set_volume(v);
        cz_setting_set_int("audio.volume", v);
        cz_ui_osd(v ? "Volume" : "Muted", v, 0);
        return true;
    }
    }
    return false;
}

static void check_display_wake(void)
{
    bool on = cz_display_is_on();
    if (on && !display_was_on) {
        /* panel content may be stale or lost: repaint everything */
        display_was_on = true;
        CZ_LOGD(UI_TAG, "display on: repaint");
        cz_gfx_invalidate(NULL);
        ui_status_refresh(true);
        cz_ui_request_redraw();
        ui_post(UI_MF_PRESENT);
    } else if (!on) {
        display_was_on = false;
    }
}

/* Key click (audio.keyclick, Settings > Sound / Keyboard): a 4 ms tick at
 * 2.4 kHz on every key press, from every keyboard (built-in, USB, the
 * emulator), mixed into what plays.  The setting is re-read at most every
 * 2 s, like input.repeat_*.  Weak: the UI links without the audio driver. */
extern int  cz_audio_beep(u32 freq, u32 ms) __attribute__((weak));

static void key_click(const cz_key_event_t *ev)
{
    static u64 read_ms;
    static bool read_once, on;
    if (ev->action != CZ_KEY_PRESSED || !cz_audio_beep)
        return;
    u64 now = cz_time_ms();
    if (!read_once || now - read_ms >= 2000) {
        read_once = true;
        read_ms = now;
        on = cz_setting_get_int("audio.keyclick", 0) != 0;
    }
    if (on)
        cz_audio_beep(2400, 4);
}

static void input_thread(void *arg)
{
    cz_key_event_t ev;
    for (;;) {
        if (cz_input_get(&ev, -1) <= 0)
            continue;
        check_display_wake();
        key_click(&ev);
        if (ev.action == CZ_KEY_PRESSED)
            ui_pointer_key();
        nav_remap(&ev);
        if (ext_meta_tap(&ev))
            ui_post(UI_MF_HOME);                 /* the release itself still goes on */
        if (handle_global(&ev))
            continue;
        if (wm_active() && wm_handle_key(&ev))
            continue;
        if (fg && fg->running)
            ctx_push_key(fg, &ev);
    }
}

/* ======================================================================
 * manager thread
 * ====================================================================== */
static void status_timer_cb(cz_timer_t *t, void *arg) { ui_post(UI_MF_STATUS); }

/* App ticks stop while the display sleeps (apps with
 * CZ_APP_F_BACKGROUND_TICK keep theirs): a periodic timer would wake the
 * CPU for nothing, once per open window on the HDMI desktop. */
static void ticks_pause(bool pause)
{
    for (int i = 0; i < MAX_CTX; i++) {
        app_ctx_t *c = &ctxs[i];
        if (!c->used || !c->running || !c->tick_ms || (c->app->flags & CZ_APP_F_BACKGROUND_TICK))
            continue;
        cz_timer_stop(&c->tick_timer);
        if (!pause)
            cz_timer_start(&c->tick_timer, (u32)c->tick_ms, (u32)c->tick_ms, tick_cb, c);
    }
}

/* Power manager notifications (optional module): stop the 1 s status poll
 * while the display sleeps, repaint immediately on wake. */
static void pm_cb(int old_state, int new_state)
{
    if (new_state == CZ_PM_SLEEP) {
        status_polling = false;
        cz_timer_stop(&status_timer);
        ticks_pause(true);
        wm_power(false);                 /* the HDMI desktop sleeps with the LCD */
        ui_post(UI_MF_STATUS);           /* notes display_was_on = false */
    } else if (old_state == CZ_PM_SLEEP) {
        ticks_pause(false);
        wm_power(true);
        status_polling = true;
        cz_timer_start(&status_timer, 1000, 1000, status_timer_cb, NULL);
        ui_post(UI_MF_STATUS);           /* wake: repaint + REDRAW now */
    }
}

static void manager_thread(void *arg)
{
    start_app(launcher_app(), NULL);
    cz_gfx_present();
    for (;;) {
        cz_wait_event(&mgr_wq, mgr_flags != 0, -1);
        u32 f = mgr_flags;
        mgr_flags = 0;

        if (f & UI_MF_DESKTOP)
            desktop_update();
        if (f & UI_MF_HOME) {
            const cz_app_t *l = launcher_app();
            pending_app = NULL;
            if (wm_active())
                wm_menu_toggle();
            else if (!fg || fg->app != l || !fg->running)
                start_app(l, NULL);
        }
        if ((f & UI_MF_LAUNCH) && pending_app) {
            const cz_app_t *a = pending_app;
            pending_app = NULL;
            start_app(a, pending_arg);
        }
        if (f & UI_MF_EXITED) {
            /* desktop: close the windows of apps that ended */
            for (int i = 0; i < MAX_CTX; i++) {
                app_ctx_t *c = &ctxs[i];
                if (c->used && !c->running && c->win) {
                    wm_win_destroy(c->win);
                    c->win = NULL;
                    if (c != fg) {
                        c->used = false;
                        cz_thread_local_replace(CZ_TLS_UI, c, NULL);
                    }
                }
            }
            if (fg && !fg->running && !pending_app) {
                /* A launcher that ends by itself within a second, three times in a row, is
                 * broken: the built-in menu takes over.  Closing its window (quit) is no sign
                 * of that, and one that ran for a while starts the count again. */
                if (fg->app == launcher_app() && !fg->quit)
                    launcher_fast_exits = cz_time_ms() - fg->started_ms < 1000 ? launcher_fast_exits + 1 : 0;
                fg->used = false;
                cz_thread_local_replace(CZ_TLS_UI, fg, NULL);
                fg = NULL;
                app_ctx_t *next = wm_active() ? wm_top_owner() : NULL;
                if (next && next->win)
                    wm_win_focus(next->win);
                else if (wm_active() && wm_window_count() > 0)
                    wm_focus_none();             /* the others are on other workspaces: stay here */
                else
                    start_app(launcher_app(), NULL);
            } else if (fg && !fg->running && pending_app) {
                fg->used = false;
                fg = NULL;
            }
        }
        if (f & UI_MF_STATUS) {
            check_display_wake();
            if (cz_display_is_on()) {
                ui_status_refresh(false);
                wm_status_changed();
                /* seconds in the clock: poll just after each wall-clock
                 * second instead of at whatever phase the timer started */
                int d = ui_status_align_ms();
                if (d > 0 && status_polling)
                    cz_timer_start(&status_timer, (u32)d, 1000, status_timer_cb, NULL);
            }
        }
        if (f & UI_MF_OVERLAY)
            ui_overlay_tick();
        cz_gfx_present();
    }
}

static int cz_ui_init(void)
{
    /* probe: is there a display?  (flushes the blank frame buffer) */
    cz_rect_t all = cz_rect_xywh(0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT);
    if (cz_display_flush(cz_gfx()->fb, &all) == -CZ_ENODEV) {
        CZ_LOGI(UI_TAG, "no display backend: UI not started");
        return 0;
    }
    cz_waitq_init(&mgr_wq);
    ui_theme_load();
    ui_status_init();
    ui_overlay_init();
    ui_pointer_init();
    display_was_on = cz_display_is_on();
    ui_started = true;
    CZ_LOGI(UI_TAG, "%d apps registered", cz_app_count());
    if (!cz_thread_create("ui", manager_thread, NULL, 32 * 1024, CZ_PRIO_NORMAL) ||
        !cz_thread_create("uiinput", input_thread, NULL, 16 * 1024, CZ_PRIO_HIGH)) {
        CZ_LOGE(UI_TAG, "cannot start UI threads");
        ui_started = false;
        return -CZ_ENOMEM;
    }
    status_polling = true;
    cz_timer_start(&status_timer, 1000, 1000, status_timer_cb, NULL);
    if (UI_HAVE(cz_pm_add_listener) && cz_pm_add_listener(pm_cb) == 0)
        CZ_LOGD(UI_TAG, "power manager listener installed");
    cz_hdmi_add_listener(hdmi_cb, NULL);
    ui_post(UI_MF_DESKTOP);              /* a monitor connected at boot */
    return 0;
}
CZ_INIT(cz_ui_init, CZ_INIT_APP);

/* ======================================================================
 * built-in fallback launcher (used when no "launcher" app is linked)
 * ====================================================================== */
static void fallback_main(void *arg)
{
    const cz_app_t *apps[32];
    const char *names[32];
    int n = 0;
    for (int i = 0; i < cz_app_count() && n < 32; i++) {
        const cz_app_t *a = cz_app_get(i);
        if (cz_app_listed(a))
            apps[n++] = a;
    }
    /* sort by order, then title */
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0; j--) {
            const cz_app_t *x = apps[j - 1], *y = apps[j];
            int c = x->order != y->order ? x->order - y->order
                                         : strcmp(x->title ? x->title : x->id, y->title ? y->title : y->id);
            if (c <= 0)
                break;
            apps[j - 1] = y;
            apps[j] = x;
        }
    for (int i = 0; i < n; i++)
        names[i] = apps[i]->title ? apps[i]->title : apps[i]->id;
    int sel = 0;
    while (!cz_ui_should_quit()) {
        cz_gfx_clear(cz_theme()->bg);
        cz_gfx_present();
        if (n == 0) {
            cz_ui_message("CardputerOS", "No apps are installed.");
            continue;
        }
        int i = cz_ui_menu("Apps", names, n, sel);
        if (i < 0)
            continue;
        sel = i;
        cz_app_launch(apps[i]->id, NULL);
        cz_ui_event_t ev;
        while (!wm_active() && cz_ui_get_event(&ev, -1) != CZ_UI_EV_QUIT)
            ;                           /* replaced by the app (no desktop) */
    }
}
