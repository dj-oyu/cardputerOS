/* Keyboard state API (owner: drivers/input).
 *
 * The built-in keyboard (TCA8418 on hardware, CZPV_EV_MATRIX in the
 * emulator) goes through one translation path: cz_keyboard_matrix_event()
 * (cz/hal.h) -> keymaps + Sym/Shift/Fn state machine -> cz_input_push().
 * Use this header to show modifier indicators (status bar) or to reset the
 * keyboard state.  See docs/modules/input.md for the key layout.          */
#pragma once
#include <cz/types.h>
#include <cz/keys.h>

/* State of one layer key (Aa/Shift, Sym, Fn). */
enum {
    CZ_KBD_LAYER_OFF     = 0,
    CZ_KBD_LAYER_HELD    = 1,   /* key held down                               */
    CZ_KBD_LAYER_ONESHOT = 2,   /* tapped: applies to the next key             */
    CZ_KBD_LAYER_LOCKED  = 3,   /* double tapped: stays on (Shift: Caps Lock)  */
};

typedef struct {
    u8   mods;          /* CZ_MOD_* the next key press would carry          */
    u8   shift, sym, fn;/* CZ_KBD_LAYER_*                                   */
    bool led_sym, led_caps, led_fn;     /* LED lit (any mode but off) */
    u8   led_mode_sym, led_mode_caps, led_mode_fn;   /* CZ_IOE_LED_*: 0 off, 1 blink
                                                       * (one-shot), 2 fast (locked), 3 on */
} cz_kbd_state_t;

void cz_keyboard_get_state(cz_kbd_state_t *st);

/* Listener for modifier/layer changes, called from the "kbd" thread (keep it
 * short, do not block).  Up to 4 listeners. Returns 0 or -CZ_ENOSPC.        */
typedef void (*cz_kbd_state_cb_t)(const cz_kbd_state_t *st, void *arg);
int  cz_keyboard_add_state_listener(cz_kbd_state_cb_t cb, void *arg);

/* Release all held keys and drop Shift/Sym/Fn/Caps (e.g. before suspend).
 * Asynchronous; safe from any thread context. */
void cz_keyboard_reset(void);

/* Key repeat comes from the settings input.repeat_delay_ms (default 400,
 * 0 = off) and input.repeat_rate_ms (default 60); picked up within ~2 s. */

/* Statistics / diagnostics (shell "kbd" command). */
typedef struct {
    bool hw_present;        /* TCA8418 found on I2C */
    u32  irqs;              /* TCA8418 interrupts   */
    u32  hw_events;         /* events read from the TCA8418 FIFO */
    u32  overflows;         /* FIFO overflows (events lost) */
    u32  i2c_errors;
    u32  matrix_events;     /* matrix transitions processed (HW + PV) */
    u32  dropped;           /* internal queue full */
} cz_kbd_stats_t;
void cz_keyboard_get_stats(cz_kbd_stats_t *st);
