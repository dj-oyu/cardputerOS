/* Keyboard service.
 *
 * One "kbd" thread owns the portable keyboard core (kbd_core.c: keymaps,
 * Sym/Shift/Fn state machine, key repeat).  Everything that feeds it is
 * funnelled through a small queue so the core always runs in that thread:
 *   - cz_keyboard_matrix_event()  (CZPV_EV_MATRIX from pv_input.c, the
 *                                  shell "kbd matrix" command, ...)
 *   - software timer expiries     (300 ms tap window, key repeat)
 *   - the TCA8418 interrupt       (tca8418.c drains the FIFO in this thread)
 * Nothing runs while the keyboard is idle: the thread sleeps on a semaphore
 * and timers are armed only while a modifier decision or a held key is
 * pending.  LED updates (I2C to the IO expander) happen in this thread too. */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/board.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/input_kbd.h>
#include <cz/power_pm.h>
#include <cz/board_ioe.h>
#include <string.h>
#include <stdlib.h>
#include "kbd_core.h"
#include "input_priv.h"

#define TAG "kbd"

cz_kbd_stats_t kbd_stats;
static kbd_core_t core;
static bool hw_keyboard;

/* ---- queue: any context -> kbd thread ------------------------------------------ */
enum { KQ_MATRIX = 1, KQ_TIMER = 2, KQ_RESET = 3 };
typedef struct {
    u8  type, a, b, c;
    u32 seq;
} kq_ev_t;
#define KQ_SIZE 64
static kq_ev_t kq[KQ_SIZE];
static volatile u32 kq_head, kq_tail;
static cz_sem_t kq_sem = { 0, CZ_WAITQ_INIT(kq_sem.wq) };

static void kq_push(u8 type, u8 a, u8 b, u8 c, u32 seq)
{
    cz_irqflags_t f = cz_irq_save();
    if (kq_head - kq_tail < KQ_SIZE) {
        kq_ev_t *e = &kq[kq_head % KQ_SIZE];
        e->type = type;
        e->a = a;
        e->b = b;
        e->c = c;
        e->seq = seq;
        kq_head++;
    } else {
        kbd_stats.dropped++;
    }
    cz_irq_restore(f);
    cz_sem_post(&kq_sem);
}

static bool kq_pop(kq_ev_t *out)
{
    cz_irqflags_t f = cz_irq_save();
    bool got = kq_head != kq_tail;
    if (got) {
        *out = kq[kq_tail % KQ_SIZE];
        kq_tail++;
    }
    cz_irq_restore(f);
    return got;
}

void kbd_notify(void) { cz_sem_post(&kq_sem); }

/* ---- timers ---------------------------------------------------------------------- */
static cz_timer_t timers[KBD_NTIMERS];
static u32 timer_seq[KBD_NTIMERS];     /* bumped on every (re)arm/cancel: drops stale expiries */

static void timer_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    int id = (int)(uintptr_t)arg;
    kq_push(KQ_TIMER, (u8)id, 0, 0, timer_seq[id]);
}

static void op_timer(void *ctx, int id, int ms)
{
    (void)ctx;
    if (id < 0 || id >= KBD_NTIMERS)
        return;
    timer_seq[id]++;
    if (ms < 0)
        cz_timer_stop(&timers[id]);
    else
        cz_timer_start(&timers[id], (u32)ms, 0, timer_cb, (void *)(uintptr_t)id);
}

/* ---- events, LEDs, state ----------------------------------------------------------- */
static void op_emit(void *ctx, const cz_key_event_t *ev)
{
    (void)ctx;
#ifdef CZ_SELFTEST_INPUT
    CZ_LOGI(TAG, "ev code=%u action=%u mods=%x ch=%u", ev->code, ev->action, ev->mods, (unsigned)ev->ch);
#endif
    cz_input_push(ev);
}

/* Indicator LEDs (Sym, Caps, Fn): the m5ioe1 MCU drives them in one of four
 * modes (off / blink / fast blink / on) and blinks by itself, so one-shot and
 * locked layers cost no CPU wake-ups (cz/board_ioe.h, vendor *-led-mode).
 * Weak reference: no fault if drivers/board is missing (LEDs just stay dark). */
extern __typeof__(cz_ioe_led_mode) cz_ioe_led_mode __attribute__((weak));
static const int led_ioe[3] = { CZ_IOE_KLED_SYM, CZ_IOE_KLED_CAPS, CZ_IOE_KLED_FN };
static u8 led_mode[3];                 /* KBD_LED_* == CZ_IOE_LED_*: sym, caps, fn */
static bool led_valid;

/* Set the three LED modes (CZ_IOE_LED_OFF/BLINK/FAST/ON). kbd/thread context. */
static void set_led_modes(u8 sym, u8 caps, u8 fn)
{
    u8 want[3] = { sym, caps, fn };
    bool changed = !led_valid;
    for (int i = 0; i < 3; i++) {
        if (led_valid && want[i] == led_mode[i])
            continue;
        changed = true;
        led_mode[i] = want[i];
        if (cz_ioe_led_mode && cz_ioe_led_mode(led_ioe[i], want[i]) < 0)
            CZ_LOGD(TAG, "LED %d mode %u failed", led_ioe[i], want[i]);
    }
    led_valid = true;
    if (!changed)
        return;
#if defined(CZ_SELFTEST) || defined(CZ_SELFTEST_INPUT)
    CZ_LOGI(TAG, "leds sym=%u caps=%u fn=%u", sym, caps, fn);
#else
    CZ_LOGD(TAG, "leds sym=%u caps=%u fn=%u", sym, caps, fn);
#endif
}

void cz_keyboard_set_leds(bool sym, bool caps, bool fn)
{
    set_led_modes(sym ? CZ_IOE_LED_ON : CZ_IOE_LED_OFF, caps ? CZ_IOE_LED_ON : CZ_IOE_LED_OFF,
                  fn ? CZ_IOE_LED_ON : CZ_IOE_LED_OFF);
}

static void op_leds(void *ctx, u8 sym, u8 caps, u8 fn)
{
    (void)ctx;
    set_led_modes(sym, caps, fn);
}

#define MAX_LISTENERS 4
static struct {
    cz_kbd_state_cb_t cb;
    void *arg;
} listeners[MAX_LISTENERS];

void cz_keyboard_get_state(cz_kbd_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->mods = kbd_core_mods(&core);
    st->shift = (u8)kbd_core_layer_state(&core, KBD_FSM_SHIFT);
    st->sym = (u8)kbd_core_layer_state(&core, KBD_FSM_SYM);
    st->fn = (u8)kbd_core_layer_state(&core, KBD_FSM_FN);
    st->led_sym = led_mode[0] != CZ_IOE_LED_OFF;
    st->led_caps = led_mode[1] != CZ_IOE_LED_OFF;
    st->led_fn = led_mode[2] != CZ_IOE_LED_OFF;
    st->led_mode_sym = led_mode[0];
    st->led_mode_caps = led_mode[1];
    st->led_mode_fn = led_mode[2];
}

int cz_keyboard_add_state_listener(cz_kbd_state_cb_t cb, void *arg)
{
    for (int i = 0; i < MAX_LISTENERS; i++) {
        if (!listeners[i].cb) {
            listeners[i].arg = arg;
            listeners[i].cb = cb;
            return 0;
        }
    }
    return -CZ_ENOSPC;
}

static void op_state(void *ctx)
{
    (void)ctx;
    cz_kbd_state_t st;
    cz_keyboard_get_state(&st);
#if defined(CZ_SELFTEST) || defined(CZ_SELFTEST_INPUT)
    CZ_LOGI(TAG, "state mods=%x shift=%u sym=%u fn=%u", st.mods, st.shift, st.sym, st.fn);
#endif
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (listeners[i].cb)
            listeners[i].cb(&st, listeners[i].arg);
}

static const kbd_core_ops_t core_ops = {
    .emit = op_emit,
    .leds = op_leds,
    .timer = op_timer,
    .state = op_state,
};

/* ---- settings ----------------------------------------------------------------------- */
static u64 settings_ms;
static bool settings_valid;

static void refresh_repeat(void)
{
    u64 now = cz_time_ms();
    if (settings_valid && now - settings_ms < 2000)
        return;
    settings_valid = true;
    settings_ms = now;
    int delay = cz_setting_get_int("input.repeat_delay_ms", 400);
    int rate = cz_setting_get_int("input.repeat_rate_ms", 60);
    if (delay > 0)
        delay = CZ_CLAMP(delay, 100, 5000);
    rate = CZ_CLAMP(rate, 10, 2000);
    kbd_core_set_repeat(&core, delay, rate);
}

/* ---- feeding the core (kbd thread) --------------------------------------------------- */
void kbd_feed_matrix(int row, int col, bool pressed)
{
    kbd_stats.matrix_events++;
    if (pressed)
        refresh_repeat();
    kbd_core_matrix(&core, row, col, pressed);
}

void kbd_feed_reset(void) { kbd_core_reset(&core); }

void cz_keyboard_matrix_event(int row, int col, bool pressed)
{
    if (row < 0 || row >= KBD_ROWS || col < 0 || col >= KBD_COLS)
        return;
    kq_push(KQ_MATRIX, (u8)row, (u8)col, pressed ? 1 : 0, 0);
}

void cz_keyboard_reset(void) { kq_push(KQ_RESET, 0, 0, 0, 0); }

void cz_keyboard_get_stats(cz_kbd_stats_t *st) { *st = kbd_stats; }

/* Hardware bring-up runs in the kbd thread so its I2C traffic and the reset
 * pulse (~10 ms) stay out of the boot path.  The LEDs are not GPIOs here:
 * they are driven through the expander's LED-mode registers. */
static void hw_setup(void)
{
    led_valid = false;
    set_led_modes(CZ_IOE_LED_OFF, CZ_IOE_LED_OFF, CZ_IOE_LED_OFF);
    hw_keyboard = tca8418_probe() == 0;
    kbd_stats.hw_present = hw_keyboard;
    CZ_LOGI(TAG, "keyboard ready (%s)", hw_keyboard ? "TCA8418" : "no TCA8418, matrix events only");
}

static void kbd_thread(void *arg)
{
    (void)arg;
    if (cz_platform() == CZ_PLATFORM_HW)
        hw_setup();
    for (;;) {
        cz_sem_wait(&kq_sem, -1);
        kq_ev_t e;
        while (kq_pop(&e)) {
            switch (e.type) {
            case KQ_MATRIX:
                kbd_feed_matrix(e.a, e.b, e.c != 0);
                break;
            case KQ_TIMER:
                if (e.a < KBD_NTIMERS && e.seq == timer_seq[e.a])
                    kbd_core_timeout(&core, e.a);
                break;
            case KQ_RESET:
                kbd_feed_reset();
                break;
            default:
                break;
            }
        }
        if (hw_keyboard)
            tca8418_service();
    }
}

/* Display going to sleep: drop held keys, one-shots and locks so the LEDs
 * go dark and the key that wakes the device starts from a clean state.
 * Weak reference: works (without the hook) if services/power is absent. */
extern __typeof__(cz_pm_add_listener) cz_pm_add_listener __attribute__((weak));

static void pm_listener(int old_state, int new_state)
{
    (void)old_state;
    if (new_state == CZ_PM_SLEEP)
        cz_keyboard_reset();
}

static int keyboard_init(void)
{
    kbd_core_init(&core, &core_ops, NULL);
    if (cz_pm_add_listener)
        cz_pm_add_listener(pm_listener);
    if (!cz_thread_create("kbd", kbd_thread, NULL, 16 * 1024, CZ_PRIO_HIGH)) {
        CZ_LOGE(TAG, "cannot create thread");
        return -CZ_ENOMEM;
    }
    if (cz_platform() != CZ_PLATFORM_HW) {
        cz_keyboard_set_leds(false, false, false);
        CZ_LOGI(TAG, "keyboard ready (matrix events only)");
    }
    return 0;
}
CZ_INIT(keyboard_init, CZ_INIT_DRIVER);

/* ---- shell command ------------------------------------------------------------------- */
static const char *ls_name(int ls)
{
    static const char *n[] = { "off", "held", "one-shot", "locked" };
    return ls >= 0 && ls < 4 ? n[ls] : "?";
}

static int cmd_kbd(cz_tty_t *tty, int argc, char **argv)
{
    if (argc >= 4 && !strcmp(argv[1], "matrix")) {
        int r = atoi(argv[2]), c = atoi(argv[3]);
        if (r < 0 || r >= KBD_ROWS || c < 0 || c >= KBD_COLS) {
            cz_tty_printf(tty, "row 0-%d, col 0-%d\n", KBD_ROWS - 1, KBD_COLS - 1);
            return 1;
        }
        bool only_down = argc >= 5 && !strcmp(argv[4], "down");
        bool only_up = argc >= 5 && !strcmp(argv[4], "up");
        if (!only_up)
            cz_keyboard_matrix_event(r, c, true);
        if (!only_down)
            cz_keyboard_matrix_event(r, c, false);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "reset")) {
        cz_keyboard_reset();
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "leds")) {
        /* modes: 0 off, 1 blink, 2 fast blink, 3 on (until the next layer change) */
        set_led_modes((u8)CZ_CLAMP(atoi(argv[2]), 0, 3), (u8)CZ_CLAMP(atoi(argv[3]), 0, 3),
                      (u8)CZ_CLAMP(atoi(argv[4]), 0, 3));
        return 0;
    }
    if (argc >= 2) {
        cz_tty_printf(tty, "usage: kbd [matrix R C [down|up] | reset | leds SYM CAPS FN (0-3)]\n");
        return 1;
    }
    cz_kbd_state_t st;
    cz_kbd_stats_t s;
    cz_keyboard_get_state(&st);
    cz_keyboard_get_stats(&s);
    cz_tty_printf(tty, "keyboard: %s\n", s.hw_present ? "TCA8418" : "matrix events (emulator/shell)");
    cz_tty_printf(tty, "shift: %s  sym: %s  fn: %s  mods: 0x%02x\n", ls_name(st.shift), ls_name(st.sym),
                  ls_name(st.fn), st.mods);
    static const char *mn[] = { "off", "blink", "fast", "on" };
    cz_tty_printf(tty, "leds: sym=%s caps=%s fn=%s\n", mn[st.led_mode_sym & 3], mn[st.led_mode_caps & 3],
                  mn[st.led_mode_fn & 3]);
    cz_tty_printf(tty, "repeat: delay %d ms, rate %d ms\n", core.repeat_delay_ms, core.repeat_rate_ms);
    cz_tty_printf(tty, "events: %u matrix, %u hw, %u irqs, %u overflows, %u i2c errors, %u dropped\n",
                  (unsigned)s.matrix_events, (unsigned)s.hw_events, (unsigned)s.irqs, (unsigned)s.overflows,
                  (unsigned)s.i2c_errors, (unsigned)s.dropped);
    return 0;
}
CZ_SHELL_CMD(kbd, "kbd [matrix R C [down|up] | reset | leds S C F] - keyboard state / test", cmd_kbd);
