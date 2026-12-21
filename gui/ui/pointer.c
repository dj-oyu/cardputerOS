/* Pointing devices (cz/pointer.h): the cursor, clicks and the wheel
 * (owner: gui/ui).
 *
 * Drivers call cz_pointer_report() from their thread (USB completions run on
 * the controller's worker).  Motion is summed until the "uiptr" thread takes
 * it; every button change is queued with the motion that came before it, so
 * a quick move-click-move keeps its order.  The thread then
 *   - wakes the display if it sleeps (that event is swallowed: a click that
 *     wakes the screen must not press anything);
 *   - on the HDMI desktop hands the event to the window manager (cursor,
 *     title bars, taskbar, menu, the window under the cursor);
 *   - else moves a small cursor over the LCD (an overlay, hidden 4 s after
 *     the last movement) and passes the event to the foreground app, which
 *     sees CZ_UI_EV_POINTER if it asked for it (else the wheel turns into
 *     arrow keys, see ui.c).
 * The thread sleeps on a semaphore: no device, no wakeups.  mouse.speed
 * (1..10, default 5) scales the motion; fast moves are accelerated: by
 * speed (counts per millisecond), not by report, so a hand movement moves
 * the cursor as far whatever the device's report rate, and when the USB
 * polls come late because the CPU is busy.
 */
#include "ui_priv.h"
#include <cz/pointer.h>
#include <cz/power_pm.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <string.h>
#include <stdlib.h>

#define PTR_TAG      "mouse"
#define BQ           16
#define HIDE_MS      4000
#define DCLICK_MS    400
#define DCLICK_PX    6          /* LCD / desktop logical pixels */
#define ACCEL_CPMS   1          /* counts per ms beyond which motion counts double
                                 * (4 per report at 250 reports/s) */
#define MOVE_GAP_MS  300        /* reports further apart start a new movement (`mouse`) */

void cz_pm_activity(void) __attribute__((weak));

typedef struct {
    i32 dx, dy;                 /* motion before this change, 1/16 counts */
    bool abs;
    u16 ax, ay;
    u8 buttons;                 /* held after it */
} bchange_t;

/* the last movement of a mouse, for `mouse` (checking a mouse's resolution) */
typedef struct {
    u32 reports;
    u64 t0_us, t1_us;
    i32 sx, sy;                 /* counts, summed */
    u32 ax, ay;                 /* |counts|, summed */
    u32 max;                    /* the most counts in one report (either axis) */
} move_t;

static struct {
    /* filled by the drivers */
    i32 dx, dy, wheel, pan;     /* motion in 1/16 counts (accelerated) */
    u64 rel_us;                 /* the last relative report */
    move_t mv, last_mv;
    bool abs;
    u16 ax, ay;
    u8 btn_now;
    bchange_t bq[BQ];
    u32 bh, bt;
    volatile bool hide_due;
    int devices;
    u32 reports, clicks;
    /* the thread */
    cz_sem_t sem;
    bool started;
    u8 buttons;                 /* as dispatched */
    int lx16, ly16;             /* LCD cursor, 1/16 pixels */
    bool lcd_shown;
    bool on_desktop;
    cz_timer_t hide_timer;
    int rx16, ry16;             /* sub-pixel rest of scaled motion */
    u64 down_ms;                /* double clicks */
    u8 down_btn;
    int down_x, down_y;
} pt;

/* X style acceleration by speed: of the d counts of a report that came
 * dt_us after the one before, those beyond ACCEL_CPMS per ms move twice as
 * far.  1/16 counts. */
static i32 accel16(int d, u32 dt_us)
{
    i32 a = (d < 0 ? -d : d) * 16, thr = (i32)(dt_us * ACCEL_CPMS * 16u / 1000u);
    if (a > thr)
        a = thr + (a - thr) * 2;
    return d < 0 ? -a : a;
}

static void count_move(const cz_pointer_report_t *r, u64 now)
{
    move_t *m = &pt.mv;
    if (m->reports && now - m->t1_us > MOVE_GAP_MS * 1000u) {
        pt.last_mv = *m;
        memset(m, 0, sizeof(*m));
    }
    if (!r->dx && !r->dy)
        return;
    if (!m->reports)
        m->t0_us = now;
    m->t1_us = now;
    m->reports++;
    m->sx += r->dx;
    m->sy += r->dy;
    u32 ax = (u32)abs(r->dx), ay = (u32)abs(r->dy);
    m->ax += ax;
    m->ay += ay;
    m->max = CZ_MAX(m->max, CZ_MAX(ax, ay));
}

/* ---- drivers ------------------------------------------------------------- */
static void report(const cz_pointer_report_t *r, bool accelerate)
{
    if (!r || !pt.started)
        return;
    pt.reports++;
    if (r->absolute) {
        pt.abs = true;
        pt.ax = r->x;
        pt.ay = r->y;
    } else if (accelerate) {
        u64 now = cz_time_us();
        /* mice report every 1..10 ms while they move; a pause before a
         * report counts as 10 ms */
        u32 dt = (u32)CZ_CLAMP(now - pt.rel_us, 1000u, 10000u);
        pt.rel_us = now;
        pt.dx += accel16(r->dx, dt);
        pt.dy += accel16(r->dy, dt);
        count_move(r, now);
    } else {
        pt.dx += r->dx * 16;
        pt.dy += r->dy * 16;
    }
    pt.wheel += r->wheel;
    pt.pan += r->pan;
    if (r->buttons != pt.btn_now) {
        if (pt.bh - pt.bt >= BQ)
            pt.bh--;                    /* full: the newest state wins */
        bchange_t *b = &pt.bq[pt.bh % BQ];
        b->dx = pt.dx;
        b->dy = pt.dy;
        b->abs = pt.abs;
        b->ax = pt.ax;
        b->ay = pt.ay;
        b->buttons = r->buttons;
        pt.bh++;
        pt.dx = pt.dy = 0;
        pt.abs = false;
        if (r->buttons & ~pt.btn_now)
            pt.clicks++;
        pt.btn_now = r->buttons;
    }
    cz_sem_post(&pt.sem);
}

void cz_pointer_report(const cz_pointer_report_t *r) { report(r, true); }

void cz_pointer_attach(bool on)
{
    pt.devices += on ? 1 : -1;
    if (pt.devices < 0)
        pt.devices = 0;
    CZ_LOGI(PTR_TAG, "pointing device %s (%d attached)", on ? "attached" : "removed", pt.devices);
    if (!pt.devices) {
        pt.btn_now = 0;
        pt.hide_due = true;              /* the thread lets go of the buttons and hides it */
        cz_sem_post(&pt.sem);
    }
}

int cz_pointer_info(cz_pointer_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->devices = pt.devices;
    out->reports = pt.reports;
    out->clicks = pt.clicks;
    out->desktop = pt.on_desktop;
    if (pt.on_desktop) {
        out->visible = wm_cursor(&out->x, &out->y);
    } else {
        out->visible = pt.lcd_shown;
        out->x = pt.lx16 >> 4;
        out->y = pt.ly16 >> 4;
    }
    return 0;
}

/* ---- motion ----------------------------------------------------------------- */
/* accelerated counts (1/16) -> pixels, for a screen `div` times smaller
 * than the desktop's physical pixels */
static void scale(i32 dx, i32 dy, int div, int *ox, int *oy)
{
    int sp = CZ_CLAMP(cz_setting_get_int("mouse.speed", 5), 1, 10);
    pt.rx16 += dx * sp / 5 / div;
    pt.ry16 += dy * sp / 5 / div;
    *ox = pt.rx16 / 16;
    *oy = pt.ry16 / 16;
    pt.rx16 -= *ox * 16;
    pt.ry16 -= *oy * 16;
}

/* ---- the LCD cursor ------------------------------------------------------- */
static void hide_cb(cz_timer_t *t, void *arg)
{
    pt.hide_due = true;
    cz_sem_post(&pt.sem);
}

static void lcd_cursor(bool show)
{
    pt.lcd_shown = show;
    ui_overlay_cursor(show, pt.lx16 >> 4, pt.ly16 >> 4);
    cz_timer_stop(&pt.hide_timer);
    if (show)
        cz_timer_start(&pt.hide_timer, HIDE_MS, 0, hide_cb, NULL);
}

/* the event for an app (NULL: the foreground one) at its logical x, y;
 * double clicks are counted here */
void ui_pointer_app_event(void *owner, int x, int y, u8 pressed, u8 released, int wheel, int pan)
{
    cz_ui_pointer_t p = { 0 };
    p.x = (i16)x;
    p.y = (i16)y;
    p.buttons = pt.buttons;
    p.pressed = pressed;
    p.released = released;
    p.wheel = (i8)CZ_CLAMP(wheel, -127, 127);
    p.pan = (i8)CZ_CLAMP(pan, -127, 127);
    if (pressed) {
        u64 now = cz_time_ms();
        bool dbl = pressed == pt.down_btn && now - pt.down_ms < DCLICK_MS && abs(x - pt.down_x) <= DCLICK_PX &&
                   abs(y - pt.down_y) <= DCLICK_PX;
        p.clicks = dbl ? 2 : 1;
        pt.down_ms = dbl ? 0 : now;
        pt.down_btn = pressed;
        pt.down_x = x;
        pt.down_y = y;
    }
    ui_pointer_to_app(owner, &p);
}

static void lcd_event(i32 dx, i32 dy, bool absolute, u16 ax, u16 ay, u8 pressed, u8 released, int wheel, int pan)
{
    int ox = pt.lx16, oy = pt.ly16;
    if (absolute) {
        pt.lx16 = (int)ax * (CZ_LCD_WIDTH - 1) / CZ_PTR_ABS_MAX * 16;
        pt.ly16 = (int)ay * (CZ_LCD_HEIGHT - 1) / CZ_PTR_ABS_MAX * 16;
    } else if (dx || dy) {
        int mx, my;
        scale(dx, dy, 3, &mx, &my);      /* the LCD is small: a third of the desktop speed */
        pt.lx16 = CZ_CLAMP(pt.lx16 + mx * 16, 0, (CZ_LCD_WIDTH - 1) * 16);
        pt.ly16 = CZ_CLAMP(pt.ly16 + my * 16, 0, (CZ_LCD_HEIGHT - 1) * 16);
    }
    bool moved = (ox >> 4) != (pt.lx16 >> 4) || (oy >> 4) != (pt.ly16 >> 4);
    if (moved || !pt.lcd_shown || pressed)
        lcd_cursor(true);
    if (moved || pressed || released || wheel || pan)
        ui_pointer_app_event(NULL, pt.lx16 >> 4, pt.ly16 >> 4, pressed, released, wheel, pan);
}

/* ---- dispatch ------------------------------------------------------------- */
static void dispatch(i32 dx, i32 dy, bool absolute, u16 ax, u16 ay, u8 buttons, int wheel, int pan)
{
    u8 pressed = buttons & ~pt.buttons, released = pt.buttons & ~buttons;
    /* one button per event: the lowest that changed (the rest follow) */
    pressed &= (u8)-pressed;
    released &= (u8)-released;
    u8 after = (pt.buttons | pressed) & ~released;
    if (wm_output_on()) {
        if (pt.lcd_shown)
            lcd_cursor(false);
        pt.on_desktop = true;
        int mx = 0, my = 0;
        if (!absolute && (dx || dy))
            scale(dx, dy, 1, &mx, &my);
        ui_ptr_t e = { .dx = mx, .dy = my, .abs = absolute, .ax = ax, .ay = ay, .buttons = after,
                       .pressed = pressed, .released = released, .wheel = wheel, .pan = pan };
        pt.buttons = after;
        wm_pointer(&e);
    } else {
        pt.on_desktop = false;
        pt.buttons = after;
        lcd_event(dx, dy, absolute, ax, ay, pressed, released, wheel, pan);
    }
    if (after != buttons)                /* more than one button changed at once */
        dispatch(0, 0, false, 0, 0, buttons, 0, 0);
}

/* the event that wakes the display does nothing else */
static void swallow(void)
{
    pt.dx = pt.dy = pt.wheel = pt.pan = 0;
    pt.abs = false;
    pt.bt = pt.bh;
    pt.buttons = pt.btn_now;
}

static void drain(void)
{
    if (pt.hide_due) {
        pt.hide_due = false;
        if (!pt.devices && pt.buttons)
            dispatch(0, 0, false, 0, 0, 0, 0, 0);   /* unplugged with a button held */
        if (pt.lcd_shown)
            lcd_cursor(false);
        if (!pt.devices)
            wm_cursor_hide();
        ui_post(UI_MF_PRESENT);
    }
    if (pt.bh == pt.bt && !pt.dx && !pt.dy && !pt.abs && !pt.wheel && !pt.pan)
        return;
    if (!cz_display_is_on()) {
        if (UI_HAVE(cz_pm_activity))
            cz_pm_activity();
        swallow();
        return;
    }
    if (UI_HAVE(cz_pm_activity))
        cz_pm_activity();               /* the screen stays on while the mouse is used */
    while (pt.bt != pt.bh) {
        bchange_t b = pt.bq[pt.bt % BQ];
        pt.bt++;
        dispatch(b.dx, b.dy, b.abs, b.ax, b.ay, b.buttons, 0, 0);
    }
    i32 dx = pt.dx, dy = pt.dy, wh = pt.wheel, pn = pt.pan;
    bool absolute = pt.abs;
    u16 ax = pt.ax, ay = pt.ay;
    pt.dx = pt.dy = pt.wheel = pt.pan = 0;
    pt.abs = false;
    if (dx || dy || absolute || wh || pn)
        dispatch(dx, dy, absolute, ax, ay, pt.buttons, wh, pn);
    ui_post(UI_MF_PRESENT);
}

static void pointer_thread(void *arg)
{
    for (;;) {
        cz_sem_wait(&pt.sem, -1);
        while (cz_sem_wait(&pt.sem, 0) == 0) {}
        drain();
    }
}

void ui_pointer_init(void)
{
    cz_sem_init(&pt.sem, 0);
    pt.lx16 = CZ_LCD_WIDTH / 2 * 16;
    pt.ly16 = CZ_LCD_HEIGHT / 2 * 16;
    if (!cz_thread_create("uiptr", pointer_thread, NULL, 16 * 1024, CZ_PRIO_HIGH)) {
        CZ_LOGE(PTR_TAG, "cannot start the pointer thread");
        return;
    }
    pt.started = true;
}

/* A key was typed: the cursor gets out of the way (desktop and LCD). */
void ui_pointer_key(void)
{
    if (pt.lcd_shown) {
        pt.hide_due = true;
        cz_sem_post(&pt.sem);
    }
}

/* ======================================================================
 * shell: mouse [move DX DY | at X Y | to X Y | click [left|right|middle] |
 *               dclick B | down B | up B | wheel N | pan N]
 * at: screen logical pixels; to: 0..32767 like a tablet.
 * Drives the cursor without a device (scripts, tests, SSH sessions).
 * ====================================================================== */
static u8 btn_of(const char *s)
{
    if (!s || !strcmp(s, "left") || !strcmp(s, "l"))
        return CZ_PTR_LEFT;
    if (!strcmp(s, "right") || !strcmp(s, "r"))
        return CZ_PTR_RIGHT;
    if (!strcmp(s, "middle") || !strcmp(s, "m"))
        return CZ_PTR_MIDDLE;
    return 0;
}

static void inject(const cz_pointer_report_t *r)
{
    report(r, false);
    cz_sleep_ms(20);                    /* let the UI see each step */
}

static int cmd_mouse(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2) {
        cz_pointer_info_t i;
        cz_pointer_info(&i);
        cz_tty_printf(tty, "pointing devices: %d, reports %u, clicks %u\n", i.devices, i.reports, i.clicks);
        cz_tty_printf(tty, "cursor: %s %d,%d (%s)\n", i.desktop ? "desktop" : "LCD", i.x, i.y,
                      i.visible ? "shown" : "hidden");
        /* the last movement of a mouse: move it a known distance (10 cm), then
         * counts / distance in inches = its resolution (dpi) */
        const move_t *m = pt.mv.reports && cz_time_us() - pt.mv.t1_us > MOVE_GAP_MS * 1000u ? &pt.mv
                        : pt.last_mv.reports ? &pt.last_mv : pt.mv.reports ? &pt.mv : NULL;
        if (m) {
            u32 ms = (u32)((m->t1_us - m->t0_us) / 1000u);
            cz_tty_printf(tty, "last movement: %u reports in %u ms (one per %u.%u ms), counts %d across, %d down "
                               "(%u and %u in all), at most %u in one report\n",
                          m->reports, ms, m->reports > 1 ? ms / (m->reports - 1) : 0,
                          m->reports > 1 ? ms * 10 / (m->reports - 1) % 10 : 0, (int)m->sx, (int)m->sy,
                          (unsigned)m->ax, (unsigned)m->ay, (unsigned)m->max);
        }
        return 0;
    }
    cz_pointer_report_t r = { 0 };
    r.buttons = pt.btn_now;
    const char *c = argv[1];
    if (!strcmp(c, "move") && argc > 3) {
        /* counts: desktop pixels (physical) at mouse.speed 5, a third of that on the
         * LCD; not accelerated */
        int dx = atoi(argv[2]), dy = atoi(argv[3]);
        int steps = argc > 4 ? CZ_CLAMP(atoi(argv[4]), 1, 10000) : 1, ms = argc > 5 ? CZ_CLAMP(atoi(argv[5]), 0, 1000) : 0;
        /* STEPS reports MS apart, as a mouse sends them: a drag in real time */
        for (int s = 0; s < steps; s++) {
            int ex = dx * (s + 1) / steps - dx * s / steps, ey = dy * (s + 1) / steps - dy * s / steps;
            while (ex || ey) {
                int sx = CZ_CLAMP(ex, -4, 4), sy = CZ_CLAMP(ey, -4, 4);
                r.dx = (i16)sx;
                r.dy = (i16)sy;
                report(&r, false);
                ex -= sx;
                ey -= sy;
            }
            if (ms && s + 1 < steps)
                cz_sleep_ms((u32)ms);
        }
        cz_sleep_ms(20);
    } else if (!strcmp(c, "at") && argc > 3) {
        /* logical pixels of the screen the cursor is on (desktop or LCD) */
        int w = CZ_LCD_WIDTH, h = CZ_LCD_HEIGHT;
        if (wm_output_on())
            wm_logical_size(&w, &h);
        r.absolute = true;
        r.x = (u16)CZ_CLAMP((atoi(argv[2]) * 2 + 1) * CZ_PTR_ABS_MAX / (2 * w), 0, CZ_PTR_ABS_MAX);
        r.y = (u16)CZ_CLAMP((atoi(argv[3]) * 2 + 1) * CZ_PTR_ABS_MAX / (2 * h), 0, CZ_PTR_ABS_MAX);
        inject(&r);
    } else if (!strcmp(c, "to") && argc > 3) {
        /* absolute, 0..32767 across the screen (like a tablet) */
        r.absolute = true;
        r.x = (u16)CZ_CLAMP(atoi(argv[2]), 0, CZ_PTR_ABS_MAX);
        r.y = (u16)CZ_CLAMP(atoi(argv[3]), 0, CZ_PTR_ABS_MAX);
        inject(&r);
    } else if (!strcmp(c, "click") || !strcmp(c, "dclick")) {
        u8 b = btn_of(argc > 2 ? argv[2] : NULL);
        if (!b)
            goto usage;
        for (int n = 0; n < (c[0] == 'd' ? 2 : 1); n++) {
            r.buttons = pt.btn_now | b;
            inject(&r);
            r.buttons = pt.btn_now & ~b;
            inject(&r);
        }
    } else if ((!strcmp(c, "down") || !strcmp(c, "up")) && argc > 2) {
        u8 b = btn_of(argv[2]);
        if (!b)
            goto usage;
        r.buttons = c[0] == 'd' ? (pt.btn_now | b) : (pt.btn_now & ~b);
        inject(&r);
    } else if ((!strcmp(c, "wheel") || !strcmp(c, "pan")) && argc > 2) {
        int n = CZ_CLAMP(atoi(argv[2]), -127, 127);
        if (c[0] == 'w')
            r.wheel = (i8)n;
        else
            r.pan = (i8)n;
        inject(&r);
    } else {
usage:
        cz_tty_printf(tty, "usage: mouse [move DX DY [STEPS MS] | at X Y | to X Y | click|dclick [left|right|middle] | down B | up B "
                           "| wheel N | pan N]\n");
        return 1;
    }
    return 0;
}
CZ_SHELL_CMD(mouse, "mouse [move DX DY|at X Y|click [B]|wheel N] - pointer status, or drive the cursor", cmd_mouse);
