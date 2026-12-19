/* Portable keyboard core: Cardputer Zero keymaps (3 layers), the Sym/Shift/Fn
 * modifier state machine, Ctrl/Alt, Unicode translation and key repeat.
 *
 * No kernel dependencies: the same file is compiled into the kernel
 * (drivers/input/keyboard.c provides the glue) and into the host unit test
 * (tests/host/input).  All entry points must be called from ONE thread.
 *
 * Behaviour of the Sym (4,3), Aa/Shift (4,1) and Fn (4,2) keys follows the
 * vendor Linux driver (m5stack tca8418_fsm.c), reimplemented here:
 *
 *   press ............................. layer on (HELD)
 *   release, nothing typed, < 300 ms .. layer stays on for a short window;
 *                                       after 300 ms it becomes ONE-SHOT for
 *                                       the next key (or the next key typed
 *                                       inside the window uses it up)
 *   second press inside the window .... LOCKED until the key is tapped again
 *   held > 300 ms or keys typed while
 *   held ............................... layer ends with the release
 *   tap during ONE-SHOT ................ cancels it
 * Locked Shift is Caps Lock (letters only).  Sym is exclusive with Shift/Fn
 * (Caps Lock does not block Sym).  Ctrl and Alt are plain "held" modifiers. */
#pragma once
#include <cz/keys.h>

#define KBD_ROWS     5
#define KBD_COLS     10
#define KBD_TAP_MS   300   /* vendor FSM timeout */

/* layer tables */
enum { KBD_LAYER_BASE = 0, KBD_LAYER_SYM = 1, KBD_LAYER_FN = 2, KBD_NLAYERS = 3 };
/* modifier state machines (also timer ids 0..2) */
enum { KBD_FSM_SYM = 0, KBD_FSM_SHIFT = 1, KBD_FSM_FN = 2, KBD_NFSM = 3 };
enum { KBD_TIMER_REPEAT = 3, KBD_NTIMERS = 4 };

/* matrix positions of the special keys */
#define KBD_POS_SHIFT_R 4
#define KBD_POS_SHIFT_C 1
#define KBD_POS_FN_R    4
#define KBD_POS_FN_C    2
#define KBD_POS_SYM_R   4
#define KBD_POS_SYM_C   3

/* public-facing layer state (same numbers as CZ_KBD_LAYER_* in cz/input_kbd.h) */
enum { KBD_LS_OFF = 0, KBD_LS_HELD = 1, KBD_LS_ONESHOT = 2, KBD_LS_LOCKED = 3 };
/* LED modes, as the vendor driver shows them (same numbers as CZ_IOE_LED_*):
 * ON while held / inside the 300 ms tap window, BLINK one-shot, FAST locked. */
enum { KBD_LED_OFF = 0, KBD_LED_BLINK = 1, KBD_LED_FAST = 2, KBD_LED_ON = 3 };

typedef struct {
    /* An event for the input queue. */
    void (*emit)(void *ctx, const cz_key_event_t *ev);
    /* Indicator LED modes (KBD_LED_*) changed (called only on change). May be NULL. */
    void (*leds)(void *ctx, u8 sym, u8 caps, u8 fn);
    /* Arm one-shot timer `id` to fire in `ms` (replacing a pending one), or
     * cancel it if ms < 0.  On expiry call kbd_core_timeout(k, id). */
    void (*timer)(void *ctx, int id, int ms);
    /* Layer / modifier state changed (after leds). May be NULL. */
    void (*state)(void *ctx);
} kbd_core_ops_t;

typedef struct {
    u8   st;          /* internal FSM state */
    bool layer;       /* layer currently applied */
    bool used;        /* a key went through the layer since the modifier press */
} kbd_fsm_t;

typedef struct {
    bool down;
    bool modifier;            /* Sym/Shift/Fn/Ctrl/Alt */
    cz_key_event_t ev;        /* what the press produced (code 0 = nothing) */
} kbd_keyrec_t;

typedef struct {
    const kbd_core_ops_t *ops;
    void *ctx;
    kbd_fsm_t fsm[KBD_NFSM];
    kbd_keyrec_t key[KBD_ROWS][KBD_COLS];
    bool ctrl, alt;
    int  repeat_delay_ms, repeat_rate_ms;   /* <= 0 disables repeat */
    int  rep_row, rep_col;                  /* key being repeated, -1 none */
    u8   leds_reported[KBD_NFSM];           /* KBD_LED_* per FSM (sym, shift=caps, fn) */
    u8   mods_reported;
    u8   ls_reported[KBD_NFSM];
} kbd_core_t;

void kbd_core_init(kbd_core_t *k, const kbd_core_ops_t *ops, void *ctx);
void kbd_core_set_repeat(kbd_core_t *k, int delay_ms, int rate_ms);
/* One matrix transition (row 0..4, col 0..9). Duplicates are ignored. */
void kbd_core_matrix(kbd_core_t *k, int row, int col, bool pressed);
/* Timer `id` (KBD_FSM_* or KBD_TIMER_REPEAT) expired. */
void kbd_core_timeout(kbd_core_t *k, int id);
/* Release every held key and drop all layers (FIFO overflow, suspend). */
void kbd_core_reset(kbd_core_t *k);

/* Modifiers the next key press would carry (CZ_MOD_*). */
u8   kbd_core_mods(const kbd_core_t *k);
/* KBD_LS_* of a modifier FSM. */
int  kbd_core_layer_state(const kbd_core_t *k, int fsm);
/* KBD_LED_* the LED of a modifier FSM should show. */
int  kbd_core_led_mode(const kbd_core_t *k, int fsm);
bool kbd_core_key_down(const kbd_core_t *k, int row, int col);

/* Raw dts keymap entry (Linux key code) for a layer and position. */
u16  kbd_keymap_raw(int layer, int row, int col);
/* Translate a raw layer code into (code, ch) for the given modifiers.
 * Returns the CZ_KEY_* code to report; *ch gets the Unicode char (0 if none). */
u16  kbd_translate(int layer, u16 raw, u8 mods, u32 *ch);
/* US layout character of a key code (shift = shifted level, caps = Caps Lock). */
u32  kbd_us_char(u16 code, bool shift, bool caps);
