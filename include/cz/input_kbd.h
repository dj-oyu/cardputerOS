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
    /* external keyboards (below) */
    u8   ext_keyboards;     /* attached */
    u8   ext_leds;          /* CZ_KBD_EXT_LED_*: their lock LEDs */
    u8   ext_layout;        /* CZ_KBD_LAYOUT_US / _JP in use */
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

/* ---- external keyboards (USB HID) ---------------------------------------
 * Keyboard drivers (drivers/usb/usbh/usbh_hid.c) report key transitions as
 * HID usages: page << 16 | id, the keyboard page 0x07 (keys and the
 * modifiers 0xE0..0xE7) and the consumer page 0x0C (media, volume,
 * brightness).  The kbd thread turns them into key events with
 * src = CZ_KEY_SRC_EXT (cz/keys.h; layout from the setting
 * input.ext_layout: 0 auto, 1 US, 2 Japanese).  Caps / Num / Scroll Lock
 * are shared by all external keyboards: cz_kbd_state_t.ext_leds, and state
 * listeners hear when they change.  Any thread context, IRQ-safe.
 * docs/modules/input.md, "External keyboards".                            */
#define CZ_KBD_USAGE(page, id) ((u32)(page) << 16 | (u32)(id))
enum { CZ_KBD_EXT_LED_NUM = 1, CZ_KBD_EXT_LED_CAPS = 2, CZ_KBD_EXT_LED_SCROLL = 4 };
enum { CZ_KBD_LAYOUT_US = 0, CZ_KBD_LAYOUT_JP = 1 };
void cz_keyboard_hid_usage(u32 usage, bool pressed);
/* A keyboard came (on) or went.  country = bCountryCode of its HID
 * descriptor (15 = Japanese: picks the JIS layout in auto mode).  A driver
 * releases the keys a keyboard still holds before it reports it gone. */
void cz_keyboard_hid_attach(bool on, u8 country);

/* Statistics / diagnostics (shell "kbd" command). */
typedef struct {
    bool hw_present;        /* TCA8418 found on I2C */
    u32  irqs;              /* TCA8418 interrupts   */
    u32  hw_events;         /* events read from the TCA8418 FIFO */
    u32  overflows;         /* FIFO overflows (events lost) */
    u32  i2c_errors;
    u32  matrix_events;     /* matrix transitions processed (HW + PV) */
    u32  dropped;           /* internal queue full */
    u32  ext_events;        /* external keyboard transitions (HID usages) */
} cz_kbd_stats_t;
void cz_keyboard_get_stats(cz_kbd_stats_t *st);
