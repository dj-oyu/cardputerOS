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
 */
#include "ui_priv.h"
#include <cz/appmod.h>
#include <cz/gfx.h>
#include <cz/hal.h>
#include <string.h>

/* ======================================================================
 * app registry (linker section .cz_app.*, then the user apps on the card)
 * ====================================================================== */
extern const cz_app_t __app_start[], __app_end[];

static int builtin_count(void) { return (int)(__app_end - __app_start); }

int cz_app_count(void) { return builtin_count() + cz_appmod_count(); }

const cz_app_t *cz_app_get(int index)
{
    if (index < 0)
        return NULL;
    if (index >= builtin_count())
        return cz_appmod_get(index - builtin_count());
    return &__app_start[index];
}

const cz_app_t *cz_app_find(const char *id)
{
    if (!id)
        return NULL;
    const cz_app_t *a;
    for (int i = 0; (a = cz_app_get(i)); i++)
        if (a->id && strcmp(a->id, id) == 0)
            return a;
    return NULL;
}

/* ======================================================================
 * app contexts
 * ====================================================================== */
#define MAX_CTX   4
#define EVQ       32
#define QUIT_TIMEOUT_MS 3000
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
    bool fullscreen;
    cz_waitq_t wq;
    cz_key_event_t q[EVQ];
    u32 qh, qt;
    cz_timer_t tick_timer;
    int tick_ms;
    cz_sem_t done;
    u64 started_ms;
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
static const cz_app_t fallback_app = {
    .id = "ui.menu", .title = "Apps", .glyph = 'A', .main = fallback_main, .flags = CZ_APP_F_HIDDEN,
};

static app_ctx_t *self_ctx(void)
{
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
        if (c->tick_pending) {
            c->tick_pending = false;
            ev->type = CZ_UI_EV_TICK;
            return ev->type;
        }
        u64 now = cz_time_ms();
        if (timeout_ms >= 0 && now >= deadline)
            return CZ_UI_EV_NONE;
        cz_waitq_wait(&c->wq, timeout_ms < 0 ? -1 : (int)(deadline - now));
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
bool ui_is_fullscreen(void) { return fg && fg->fullscreen; }

cz_rect_t ui_app_rect(void)
{
    if (ui_is_fullscreen())
        return cz_rect_xywh(0, 0, CZ_LCD_WIDTH, CZ_LCD_HEIGHT);
    return cz_rect_xywh(0, CZ_UI_APP_Y, CZ_LCD_WIDTH, CZ_UI_APP_H);
}

int cz_ui_app_y(void) { return ui_is_fullscreen() ? 0 : CZ_UI_APP_Y; }

/* screen limit = app area; keeps an off-screen target of the caller intact */
static void apply_layout(void)
{
    cz_rect_t r = ui_app_rect();
    cz_gfx_t *prev = cz_gfx_set_target(NULL);
    cz_gfx_set_limit(&r);
    cz_gfx_set_target(prev);
    ui_status_hidden(ui_is_fullscreen());
}

void cz_ui_set_fullscreen(bool on)
{
    app_ctx_t *c = caller_ctx();
    if (!c || c->fullscreen == on)
        return;
    c->fullscreen = on;
    if (c != fg)
        return;
    apply_layout();
    if (!on)
        ui_status_refresh(true);
}

bool ui_modal_ok(void)
{
    return ui_started && caller_ctx() != NULL;
}

void cz_ui_set_title(const char *title)
{
    app_ctx_t *me = self_ctx();
    if (me && me != fg)
        return;                         /* background app: not on screen */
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
    if (c->app->flags & CZ_APP_F_EXTERNAL) {
        char err[96] = "";
        if (cz_appmod_run(c->app, c->arg, err, sizeof(err)) < 0) {
            CZ_LOGE(UI_TAG, "app %s: %s", c->app->id, err);
            cz_ui_message("Cannot start the app", err);
        }
    } else {
        c->app->main(c->arg);
    }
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
        if (c->used && !c->running && c != fg)
            c->used = false;          /* reap finished contexts */
        if (!c->used) {
            memset(c, 0, sizeof(*c));
            c->used = true;
            cz_waitq_init(&c->wq);
            cz_sem_init(&c->done, 0);
            return c;
        }
    }
    return NULL;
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
        if (cz_sem_wait(&c->done, QUIT_TIMEOUT_MS) != 0) {
            CZ_LOGW(UI_TAG, "app %s did not quit within %d ms; detaching it", c->app->id, QUIT_TIMEOUT_MS);
            c->detached = true;
            cz_timer_stop(&c->tick_timer);
        }
    }
}

static int start_app(const cz_app_t *app, void *arg)
{
    stop_foreground();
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
        fg = NULL;
        return -CZ_ENOMEM;
    }
    c->thread = th;
    return 0;
}

static const cz_app_t *launcher_app(void)
{
    const cz_app_t *a = cz_app_find("launcher");
    if (a && launcher_fast_exits < 3)
        return a;
    return &fallback_app;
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
    if (fg && fg->app == a && fg->running && !fg->quit)
        return 0;                       /* already in front */
    pending_app = a;
    pending_arg = arg;
    ui_post(UI_MF_LAUNCH);
    return 0;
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
 * the release of that key follow the decision even if the mode changed. */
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
        bool plain = !(ev->mods & (CZ_MOD_SHIFT | CZ_MOD_CTRL | CZ_MOD_ALT | CZ_MOD_SYM | CZ_MOD_FN));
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

static bool is_global_code(const cz_key_event_t *ev)
{
    return ev->code == CZ_KEY_HOME || ev->code == CZ_KEY_BRIGHTNESSUP ||
           ev->code == CZ_KEY_BRIGHTNESSDOWN || ev->code == CZ_KEY_VOLUMEUP ||
           ev->code == CZ_KEY_VOLUMEDOWN || ev->code == CZ_KEY_MUTE ||
           (ev->code == CZ_KEY_ESC && (ev->mods & CZ_MOD_FN));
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

static void input_thread(void *arg)
{
    cz_key_event_t ev;
    for (;;) {
        if (cz_input_get(&ev, -1) <= 0)
            continue;
        check_display_wake();
        nav_remap(&ev);
        if (handle_global(&ev))
            continue;
        if (fg && fg->running)
            ctx_push_key(fg, &ev);
    }
}

/* ======================================================================
 * manager thread
 * ====================================================================== */
static void status_timer_cb(cz_timer_t *t, void *arg) { ui_post(UI_MF_STATUS); }

/* Power manager notifications (optional module): stop the 1 s status poll
 * while the display sleeps, repaint immediately on wake. */
static void pm_cb(int old_state, int new_state)
{
    if (new_state == CZ_PM_SLEEP) {
        status_polling = false;
        cz_timer_stop(&status_timer);
        ui_post(UI_MF_STATUS);           /* notes display_was_on = false */
    } else if (old_state == CZ_PM_SLEEP) {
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

        if (f & UI_MF_HOME) {
            const cz_app_t *l = launcher_app();
            pending_app = NULL;
            if (!fg || fg->app != l || !fg->running)
                start_app(l, NULL);
        }
        if ((f & UI_MF_LAUNCH) && pending_app) {
            const cz_app_t *a = pending_app;
            pending_app = NULL;
            start_app(a, pending_arg);
        }
        if (f & UI_MF_EXITED) {
            if (fg && !fg->running && !pending_app) {
                if (fg->app == launcher_app() && cz_time_ms() - fg->started_ms < 1000)
                    launcher_fast_exits++;
                fg->used = false;
                fg = NULL;
                start_app(launcher_app(), NULL);
            }
        }
        if (f & UI_MF_STATUS) {
            check_display_wake();
            if (cz_display_is_on()) {
                ui_status_refresh(false);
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
        if (!(a->flags & CZ_APP_F_HIDDEN))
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
        while (cz_ui_get_event(&ev, -1) != CZ_UI_EV_QUIT)
            ;
    }
}
