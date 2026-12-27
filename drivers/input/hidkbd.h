/* Portable core for external (USB HID) keyboards: HID usages -> key events.
 *
 * No kernel dependencies: compiled into the kernel (drivers/input/keyboard.c
 * is the glue, the "kbd" thread calls it) and into the host unit test
 * (tests/host/input).  All entry points must be called from ONE thread.
 *
 * Input: key transitions as HID usages (page << 16 | id) from every external
 * keyboard, the keyboard page (0x07, the modifiers 0xE0..0xE7 included) and
 * the consumer page (0x0C: media, volume, brightness).  Two keyboards holding
 * the same key count as one.
 *
 * Output: cz_key_event_t with src = CZ_KEY_SRC_EXT, following the built-in
 * keyboard's conventions (cz/keys.h):
 *   - code = the key pressed (Linux numbering); keypad keys come as the main
 *     keys (KP1 -> CZ_KEY_1 with Num Lock, CZ_KEY_END without; KP Enter ->
 *     CZ_KEY_ENTER), ch = the character of the layout (US or Japanese JIS)
 *     after Shift and Caps Lock (letters only);
 *   - Ctrl+letter: ch = the letter; Windows / Command (GUI) = Fn (CZ_MOD_FN),
 *     ch 0 while it is held (the UI takes a tap of it alone as HOME, after
 *     the power manager: gui/ui/ui.c);
 *   - modifiers and lock keys send press / release with ch 0 (mods = the new
 *     state); releases repeat the press's code and mods with ch 0;
 *   - a held key repeats (repeat_delay_ms, then every repeat_rate_ms).
 * Caps Lock, Num Lock (on at start) and Scroll Lock are shared by all
 * external keyboards; their LEDs are reported through ops->leds.
 */
#pragma once
#include <cz/keys.h>

#define HIDKBD_PAGE_KEYBOARD 0x07u
#define HIDKBD_PAGE_CONSUMER 0x0Cu
#define HIDKBD_USAGE(page, id) ((u32)(page) << 16 | (u32)(id))
#define HIDKBD_MAX_DOWN 16          /* keys held at once (modifiers not counted) */

enum { HIDKBD_LAYOUT_US = 0, HIDKBD_LAYOUT_JP = 1 };
/* lock LEDs: bit (usage - 1) of the HID LED page, as in a boot keyboard's
 * output report */
enum { HIDKBD_LED_NUM = 1, HIDKBD_LED_CAPS = 2, HIDKBD_LED_SCROLL = 4 };
enum { HIDKBD_TIMER_REPEAT = 0, HIDKBD_NTIMERS = 1 };

typedef struct {
    void (*emit)(void *ctx, const cz_key_event_t *ev);
    /* Arm one-shot timer `id` in `ms` (replacing a pending one), or cancel it
     * if ms < 0.  On expiry call hidkbd_timeout(k, id). */
    void (*timer)(void *ctx, int id, int ms);
    /* Lock state changed (HIDKBD_LED_*).  May be NULL. */
    void (*leds)(void *ctx, u8 leds);
} hidkbd_ops_t;

typedef struct {
    u32 usage;                /* 0 = free */
    u8  count;                /* keyboards holding it */
    bool repeats;
    cz_key_event_t ev;        /* what the press produced */
} hidkbd_key_t;

typedef struct {
    const hidkbd_ops_t *ops;
    void *ctx;
    int  layout;              /* HIDKBD_LAYOUT_* */
    u8   modc[8];             /* keyboards holding each modifier (usages E0..E7) */
    u8   locks;               /* HIDKBD_LED_* */
    hidkbd_key_t down[HIDKBD_MAX_DOWN];
    int  rep;                 /* index in down[] that repeats, -1 none */
    int  repeat_delay_ms, repeat_rate_ms;   /* delay <= 0: no repeat */
    u32  events;              /* key transitions handled */
} hidkbd_t;

void hidkbd_init(hidkbd_t *k, const hidkbd_ops_t *ops, void *ctx);
void hidkbd_set_layout(hidkbd_t *k, int layout);
void hidkbd_set_repeat(hidkbd_t *k, int delay_ms, int rate_ms);
/* One transition of a HID usage (page << 16 | id). */
void hidkbd_usage(hidkbd_t *k, u32 usage, bool pressed);
void hidkbd_timeout(hidkbd_t *k, int id);
/* Release every held key and modifier (sleep, all keyboards gone).  The
 * locks stay. */
void hidkbd_reset(hidkbd_t *k);

u8   hidkbd_mods(const hidkbd_t *k);       /* CZ_MOD_* of the next key press */
u8   hidkbd_leds(const hidkbd_t *k);       /* HIDKBD_LED_* */
/* The key code of a usage (Linux numbering), 0 = not a key we report. */
u16  hidkbd_usage_code(u32 usage);
/* The character of `code` in a layout (0 = none). */
u32  hidkbd_char(int layout, u16 code, bool shift, bool caps);
/* True for keys only Japanese (JIS) keyboards have: Ro, Yen, Henkan,
 * Muhenkan, Katakana/Hiragana (input.ext_layout auto). */
bool hidkbd_usage_is_jis(u32 usage);
