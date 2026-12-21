/* Host unit test for drivers/input/hidkbd.c (external USB keyboards: HID
 * usages -> key events, US / JIS layouts, locks, keypad, GUI tap, repeat).
 * Build + run: tests/host/input/run.sh */
#include <stdio.h>
#include <string.h>
#include "hidkbd.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MAXEV 256
static cz_key_event_t evs[MAXEV];
static int nev;
static int timer_ms = -1;
static int leds = -1, led_calls;
static hidkbd_t K;

static void op_emit(void *ctx, const cz_key_event_t *ev) { (void)ctx; if (nev < MAXEV) evs[nev++] = *ev; }
static void op_timer(void *ctx, int id, int ms) { (void)ctx; (void)id; timer_ms = ms < 0 ? -1 : ms; }
static void op_leds(void *ctx, u8 l) { (void)ctx; leds = l; led_calls++; }
static const hidkbd_ops_t ops = { op_emit, op_timer, op_leds };

#define KB(id) HIDKBD_USAGE(HIDKBD_PAGE_KEYBOARD, id)
#define CC(id) HIDKBD_USAGE(HIDKBD_PAGE_CONSUMER, id)
enum { U_A = 0x04, U_B = 0x05, U_C = 0x06, U_F = 0x09, U_K = 0x0E, U_Z = 0x1D, U_1 = 0x1E, U_2 = 0x1F, U_0 = 0x27,
       U_ENTER = 0x28, U_ESC = 0x29, U_BS = 0x2A, U_TAB = 0x2B, U_SPACE = 0x2C, U_MINUS = 0x2D, U_EQUAL = 0x2E,
       U_LBRACE = 0x2F, U_RBRACE = 0x30, U_BSLASH = 0x31, U_HASH = 0x32, U_SEMI = 0x33, U_APOS = 0x34,
       U_GRAVE = 0x35, U_SLASH = 0x38, U_CAPS = 0x39, U_F1 = 0x3A, U_F12 = 0x45, U_SCROLL = 0x47, U_HOME = 0x4A,
       U_DEL = 0x4C, U_RIGHT = 0x4F, U_UP = 0x52, U_NUM = 0x53, U_KPSLASH = 0x54, U_KPENTER = 0x58, U_KP1 = 0x59,
       U_KP5 = 0x5D, U_KP7 = 0x5F, U_KPDOT = 0x63, U_RO = 0x87, U_YEN = 0x89, U_HENKAN = 0x8A,
       U_LCTRL = 0xE0, U_LSHIFT = 0xE1, U_LALT = 0xE2, U_LGUI = 0xE3, U_RCTRL = 0xE4, U_RSHIFT = 0xE5,
       U_RGUI = 0xE7 };

static void reset_all(void)
{
    hidkbd_init(&K, &ops, NULL);
    nev = 0;
    timer_ms = -1;
    leds = -1;
    led_calls = 0;
}
static void clear(void) { nev = 0; }
static void down(u32 u) { hidkbd_usage(&K, u, true); }
static void up(u32 u) { hidkbd_usage(&K, u, false); }
static bool is_mod_code(u16 c) { return cz_key_is_modifier(c); }
/* the press event of the last non-modifier key */
static const cz_key_event_t *last_press(void)
{
    for (int i = nev - 1; i >= 0; i--)
        if (evs[i].action == CZ_KEY_PRESSED && !is_mod_code(evs[i].code))
            return &evs[i];
    return NULL;
}
/* tap a key (with optional held modifier usage, 0 none) -> its press event */
static cz_key_event_t tap(u32 u, u32 mod)
{
    clear();
    if (mod)
        down(mod);
    down(u);
    up(u);
    if (mod)
        up(mod);
    const cz_key_event_t *e = last_press();
    cz_key_event_t r = { 0 };
    if (e)
        r = *e;
    return r;
}

static void t_table(void)
{
    CHECK(hidkbd_usage_code(KB(U_A)) == CZ_KEY_A && hidkbd_usage_code(KB(U_Z)) == CZ_KEY_Z, "letters");
    CHECK(hidkbd_usage_code(KB(U_1)) == CZ_KEY_1 && hidkbd_usage_code(KB(U_0)) == CZ_KEY_0, "digits");
    CHECK(hidkbd_usage_code(KB(U_ENTER)) == CZ_KEY_ENTER && hidkbd_usage_code(KB(U_ESC)) == CZ_KEY_ESC &&
              hidkbd_usage_code(KB(U_BS)) == CZ_KEY_BACKSPACE && hidkbd_usage_code(KB(U_TAB)) == CZ_KEY_TAB,
          "control keys");
    CHECK(hidkbd_usage_code(KB(U_F1)) == CZ_KEY_F1 && hidkbd_usage_code(KB(U_F12)) == CZ_KEY_F12, "F keys");
    CHECK(hidkbd_usage_code(KB(U_HOME)) == CZ_KEY_HOME && hidkbd_usage_code(KB(U_UP)) == CZ_KEY_UP &&
              hidkbd_usage_code(KB(U_RIGHT)) == CZ_KEY_RIGHT && hidkbd_usage_code(KB(U_DEL)) == CZ_KEY_DELETE,
          "navigation");
    CHECK(hidkbd_usage_code(KB(U_HASH)) == CZ_KEY_BACKSLASH && hidkbd_usage_code(KB(U_RO)) == CZ_KEY_RO &&
              hidkbd_usage_code(KB(U_YEN)) == CZ_KEY_YEN && hidkbd_usage_code(KB(U_HENKAN)) == CZ_KEY_HENKAN,
          "international keys");
    CHECK(hidkbd_usage_code(KB(U_LGUI)) == CZ_KEY_LEFTMETA && hidkbd_usage_code(KB(U_RCTRL)) == CZ_KEY_RIGHTCTRL,
          "modifiers");
    CHECK(hidkbd_usage_code(CC(0xE9)) == CZ_KEY_VOLUMEUP && hidkbd_usage_code(CC(0xCD)) == CZ_KEY_PLAYPAUSE &&
              hidkbd_usage_code(CC(0x6F)) == CZ_KEY_BRIGHTNESSUP && hidkbd_usage_code(CC(0x238)) == 0,
          "consumer keys");
    CHECK(hidkbd_usage_code(KB(0)) == 0 && hidkbd_usage_code(KB(1)) == 0 && hidkbd_usage_code(KB(0xFF)) == 0 &&
              hidkbd_usage_code(HIDKBD_USAGE(0x09, 1)) == 0, "no key");
    CHECK(hidkbd_usage_is_jis(KB(U_RO)) && hidkbd_usage_is_jis(KB(U_HENKAN)) && !hidkbd_usage_is_jis(KB(U_A)) &&
              !hidkbd_usage_is_jis(CC(0x88)), "JIS-only keys");
}

static void t_us(void)
{
    reset_all();
    cz_key_event_t e = tap(KB(U_A), 0);
    CHECK(e.code == CZ_KEY_A && e.ch == 'a' && e.mods == 0 && e.src == CZ_KEY_SRC_EXT, "a: %u %u", e.code, e.ch);
    e = tap(KB(U_A), KB(U_LSHIFT));
    CHECK(e.ch == 'A' && e.mods == CZ_MOD_SHIFT, "A");
    e = tap(KB(U_2), KB(U_RSHIFT));
    CHECK(e.code == CZ_KEY_2 && e.ch == '@' && (e.mods & CZ_MOD_SHIFT), "right shift 2 -> @");
    static const struct { u8 u; u32 lo, hi; } sym[] = {
        { U_MINUS, '-', '_' }, { U_EQUAL, '=', '+' }, { U_LBRACE, '[', '{' }, { U_RBRACE, ']', '}' },
        { U_BSLASH, '\\', '|' }, { U_SEMI, ';', ':' }, { U_APOS, '\'', '"' }, { U_GRAVE, '`', '~' },
        { U_SLASH, '/', '?' }, { U_SPACE, ' ', ' ' }, { 0x64, '\\', '|' },
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(sym); i++) {
        e = tap(KB(sym[i].u), 0);
        CHECK(e.ch == sym[i].lo, "us %02x -> %u", sym[i].u, e.ch);
        e = tap(KB(sym[i].u), KB(U_LSHIFT));
        CHECK(e.ch == sym[i].hi, "us shift %02x -> %u", sym[i].u, e.ch);
    }
    e = tap(KB(U_ENTER), 0);
    CHECK(e.ch == '\r', "enter");
    e = tap(KB(U_BS), 0);
    CHECK(e.ch == '\b', "backspace");
    e = tap(KB(U_ESC), 0);
    CHECK(e.ch == 0x1b && e.code == CZ_KEY_ESC, "esc");
    e = tap(KB(U_UP), 0);
    CHECK(e.code == CZ_KEY_UP && e.ch == 0 && e.mods == 0, "up: no Fn mod");
    e = tap(KB(U_HOME), 0);
    CHECK(e.code == CZ_KEY_HOME && e.src == CZ_KEY_SRC_EXT, "home");
    /* ctrl / alt */
    e = tap(KB(U_C), KB(U_LCTRL));
    CHECK(e.code == CZ_KEY_C && e.ch == 'c' && e.mods == CZ_MOD_CTRL, "ctrl+c: ch the letter");
    e = tap(KB(U_C), KB(U_RCTRL));
    CHECK(e.mods == CZ_MOD_CTRL, "right ctrl");
    e = tap(KB(U_TAB), KB(U_LALT));
    CHECK(e.code == CZ_KEY_TAB && e.mods == CZ_MOD_ALT, "alt+tab");
    /* modifier events themselves */
    clear();
    down(KB(U_LSHIFT));
    CHECK(nev == 1 && evs[0].code == CZ_KEY_LEFTSHIFT && evs[0].action == CZ_KEY_PRESSED && evs[0].ch == 0 &&
              evs[0].mods == CZ_MOD_SHIFT, "shift press event");
    down(KB(U_RSHIFT));
    up(KB(U_LSHIFT));
    CHECK(hidkbd_mods(&K) == CZ_MOD_SHIFT, "still shifted by the right shift");
    up(KB(U_RSHIFT));
    CHECK(hidkbd_mods(&K) == 0 && evs[nev - 1].code == CZ_KEY_RIGHTSHIFT && evs[nev - 1].action == CZ_KEY_RELEASED,
          "both released");
    /* release repeats the press */
    clear();
    down(KB(U_LSHIFT));
    down(KB(U_A));
    up(KB(U_LSHIFT));
    up(KB(U_A));
    CHECK(nev == 4 && evs[3].code == CZ_KEY_A && evs[3].action == CZ_KEY_RELEASED && evs[3].mods == CZ_MOD_SHIFT &&
              evs[3].ch == 0, "release: press code + mods, ch 0");
    /* unknown usages: nothing */
    clear();
    down(KB(0x01));
    up(KB(0x01));
    down(HIDKBD_USAGE(0x0C, 0x238));
    CHECK(nev == 0, "no events for usages without a key");
}

static void t_jp(void)
{
    reset_all();
    hidkbd_set_layout(&K, HIDKBD_LAYOUT_JP);
    static const struct { u8 u; u32 lo, hi; } sym[] = {
        { U_2, '2', '"' }, { 0x23, '6', '&' }, { 0x24, '7', '\'' }, { 0x25, '8', '(' }, { 0x26, '9', ')' },
        { U_0, '0', 0 }, { U_MINUS, '-', '=' }, { U_EQUAL, '^', '~' }, { U_YEN, '\\', '|' },
        { U_LBRACE, '@', '`' }, { U_RBRACE, '[', '{' }, { U_SEMI, ';', '+' }, { U_APOS, ':', '*' },
        { U_HASH, ']', '}' }, { U_RO, '\\', '_' }, { 0x1E, '1', '!' }, { 0x20, '3', '#' }, { 0x36, ',', '<' },
        { U_SLASH, '/', '?' },
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(sym); i++) {
        cz_key_event_t e = tap(KB(sym[i].u), 0);
        CHECK(e.ch == sym[i].lo, "jp %02x -> %u", sym[i].u, e.ch);
        e = tap(KB(sym[i].u), KB(U_LSHIFT));
        CHECK(e.ch == sym[i].hi, "jp shift %02x -> %u", sym[i].u, e.ch);
    }
    cz_key_event_t e = tap(KB(U_GRAVE), 0);
    CHECK(e.code == CZ_KEY_ZENKAKUHANKAKU && e.ch == 0, "hankaku/zenkaku");
    e = tap(KB(U_HENKAN), 0);
    CHECK(e.code == CZ_KEY_HENKAN && e.ch == 0, "henkan");
    e = tap(KB(U_A), KB(U_LSHIFT));
    CHECK(e.ch == 'A', "letters as US");
    hidkbd_set_layout(&K, HIDKBD_LAYOUT_US);
    e = tap(KB(U_RO), KB(U_LSHIFT));
    CHECK(e.code == CZ_KEY_RO && e.ch == '_', "ro on the US layout");
}

static void t_locks(void)
{
    reset_all();
    CHECK(hidkbd_leds(&K) == HIDKBD_LED_NUM, "num lock on at start");
    cz_key_event_t e = tap(KB(U_CAPS), 0);
    CHECK(hidkbd_leds(&K) == (HIDKBD_LED_NUM | HIDKBD_LED_CAPS) && leds == (HIDKBD_LED_NUM | HIDKBD_LED_CAPS) &&
              led_calls == 1, "caps on: leds %d", leds);
    CHECK(nev == 2 && evs[0].code == CZ_KEY_CAPSLOCK && evs[0].ch == 0 && (evs[0].mods & CZ_MOD_CAPS),
          "caps lock event");
    e = tap(KB(U_A), 0);
    CHECK(e.ch == 'A' && e.mods == CZ_MOD_CAPS, "caps a -> A");
    e = tap(KB(U_A), KB(U_LSHIFT));
    CHECK(e.ch == 'a' && e.mods == (CZ_MOD_CAPS | CZ_MOD_SHIFT), "caps shift a -> a");
    e = tap(KB(U_1), 0);
    CHECK(e.ch == '1', "caps: digits stay");
    e = tap(KB(U_1), KB(U_LSHIFT));
    CHECK(e.ch == '!', "caps shift 1 -> !");
    tap(KB(U_CAPS), 0);
    CHECK(!(hidkbd_leds(&K) & HIDKBD_LED_CAPS) && led_calls == 2, "caps off");
    e = tap(KB(U_A), 0);
    CHECK(e.ch == 'a' && e.mods == 0, "a again");
    /* caps lock does not repeat or toggle twice when held */
    clear();
    down(KB(U_CAPS));
    CHECK(timer_ms < 0, "lock keys do not repeat");
    up(KB(U_CAPS));
    tap(KB(U_CAPS), 0);
    CHECK(!(hidkbd_leds(&K) & HIDKBD_LED_CAPS), "two taps: off");
    tap(KB(U_SCROLL), 0);
    CHECK(hidkbd_leds(&K) & HIDKBD_LED_SCROLL, "scroll lock");
    tap(KB(U_SCROLL), 0);
    /* keypad */
    e = tap(KB(U_KP1), 0);
    CHECK(e.code == CZ_KEY_1 && e.ch == '1', "kp1 with num lock: %u %u", e.code, e.ch);
    e = tap(KB(U_KPDOT), 0);
    CHECK(e.code == CZ_KEY_DOT && e.ch == '.', "kp dot");
    e = tap(KB(U_KP1), KB(U_LSHIFT));
    CHECK(e.ch == '1', "kp: shift does not change the digit");
    e = tap(KB(U_KPENTER), 0);
    CHECK(e.code == CZ_KEY_ENTER && e.ch == '\r', "kp enter");
    e = tap(KB(U_KPSLASH), 0);
    CHECK(e.code == CZ_KEY_SLASH && e.ch == '/', "kp slash");
    tap(KB(U_NUM), 0);
    CHECK(hidkbd_leds(&K) == 0 && leds == 0, "num lock off");
    e = tap(KB(U_KP1), 0);
    CHECK(e.code == CZ_KEY_END && e.ch == 0, "kp1 without num lock: end");
    e = tap(KB(U_KP7), 0);
    CHECK(e.code == CZ_KEY_HOME, "kp7: home");
    e = tap(KB(U_KPDOT), 0);
    CHECK(e.code == CZ_KEY_DELETE, "kp dot: delete");
    e = tap(KB(U_KP5), 0);
    CHECK(e.code == CZ_KEY_KP5 && e.ch == 0, "kp5: nothing to type");
    e = tap(KB(U_KPENTER), 0);
    CHECK(e.code == CZ_KEY_ENTER, "kp enter without num lock");
    /* the locks survive a reset */
    tap(KB(U_CAPS), 0);
    hidkbd_reset(&K);
    CHECK(hidkbd_leds(&K) == HIDKBD_LED_CAPS, "locks kept by reset");
}

static void t_gui(void)
{
    reset_all();
    /* Windows / Command = Fn; the UI decides what a tap is (gui/ui/ui.c) */
    clear();
    down(KB(U_LGUI));
    CHECK(nev == 1 && evs[0].code == CZ_KEY_LEFTMETA && evs[0].mods == CZ_MOD_FN && evs[0].ch == 0,
          "meta press: Fn");
    up(KB(U_LGUI));
    CHECK(nev == 2 && evs[1].code == CZ_KEY_LEFTMETA && evs[1].action == CZ_KEY_RELEASED && evs[1].mods == 0,
          "meta release (%d events)", nev);
    CHECK(cz_key_is_modifier(CZ_KEY_LEFTMETA) && cz_key_is_modifier(CZ_KEY_RIGHTMETA) &&
              cz_key_is_modifier(CZ_KEY_RIGHTCTRL) && cz_key_is_modifier(CZ_KEY_RIGHTALT) &&
              cz_key_is_modifier(CZ_KEY_NUMLOCK), "modifier codes");
    /* meta combinations do not type */
    cz_key_event_t e = tap(KB(U_K), KB(U_RGUI));
    CHECK(e.code == CZ_KEY_K && e.ch == 0 && e.mods == CZ_MOD_FN && nev == 4, "meta+k");
    e = tap(KB(U_ESC), KB(U_LGUI));
    CHECK(e.code == CZ_KEY_ESC && e.mods == CZ_MOD_FN && e.ch == 0x1b, "meta+esc = Fn+Esc");
    /* both metas: Fn until the last one goes */
    clear();
    down(KB(U_LGUI));
    down(KB(U_RGUI));
    up(KB(U_LGUI));
    CHECK(nev == 3 && evs[2].code == CZ_KEY_LEFTMETA && evs[2].mods == CZ_MOD_FN, "one meta still down");
    up(KB(U_RGUI));
    CHECK(nev == 4 && evs[3].code == CZ_KEY_RIGHTMETA && evs[3].mods == 0, "both up");
}

static void t_repeat(void)
{
    reset_all();
    hidkbd_set_repeat(&K, 400, 60);
    clear();
    down(KB(U_A));
    CHECK(timer_ms == 400, "repeat armed");
    hidkbd_timeout(&K, HIDKBD_TIMER_REPEAT);
    CHECK(nev == 2 && evs[1].action == CZ_KEY_REPEAT && evs[1].ch == 'a' && timer_ms == 60, "first repeat");
    hidkbd_timeout(&K, HIDKBD_TIMER_REPEAT);
    CHECK(nev == 3 && evs[2].action == CZ_KEY_REPEAT, "second repeat");
    down(KB(U_B));                               /* a new key takes over */
    CHECK(timer_ms == 400 && evs[nev - 1].code == CZ_KEY_B, "b takes the repeat");
    hidkbd_timeout(&K, HIDKBD_TIMER_REPEAT);
    CHECK(evs[nev - 1].code == CZ_KEY_B && evs[nev - 1].action == CZ_KEY_REPEAT, "b repeats");
    up(KB(U_A));
    CHECK(timer_ms == 60, "releasing a keeps b repeating");
    up(KB(U_B));
    CHECK(timer_ms == -1, "released: stopped");
    clear();
    hidkbd_timeout(&K, HIDKBD_TIMER_REPEAT);
    CHECK(nev == 0, "stale expiry ignored");
    down(KB(U_LSHIFT));
    CHECK(timer_ms == -1, "modifiers do not repeat");
    up(KB(U_LSHIFT));
    hidkbd_set_repeat(&K, 0, 60);
    down(KB(U_A));
    CHECK(timer_ms == -1, "delay 0: no repeat");
    up(KB(U_A));
}

static void t_multi(void)
{
    reset_all();
    /* the same key on two keyboards: one press, one release */
    clear();
    down(KB(U_A));
    down(KB(U_A));
    up(KB(U_A));
    CHECK(nev == 1, "second keyboard's press ignored");
    up(KB(U_A));
    CHECK(nev == 2 && evs[1].action == CZ_KEY_RELEASED, "released with the last");
    up(KB(U_A));
    CHECK(nev == 2, "a stray release does nothing");
    /* too many keys */
    clear();
    for (int i = 0; i < HIDKBD_MAX_DOWN + 2; i++)
        down(KB(U_A + i));
    CHECK(nev == HIDKBD_MAX_DOWN, "keys over the limit ignored (%d)", nev);
    /* reset releases everything, modifiers too */
    down(KB(U_LCTRL));
    clear();
    hidkbd_reset(&K);
    CHECK(nev == HIDKBD_MAX_DOWN + 1 && evs[nev - 1].code == CZ_KEY_LEFTCTRL &&
              evs[nev - 1].action == CZ_KEY_RELEASED && hidkbd_mods(&K) == 0, "reset releases %d", nev);
    clear();
    up(KB(U_A));
    up(KB(U_LCTRL));
    CHECK(nev == 0, "releases after a reset do nothing");
    /* consumer keys */
    cz_key_event_t e = tap(CC(0xE9), 0);
    CHECK(e.code == CZ_KEY_VOLUMEUP && e.ch == 0, "volume up");
}

int main(void)
{
    t_table();
    t_us();
    t_jp();
    t_locks();
    t_gui();
    t_repeat();
    t_multi();
    printf("test_hidkbd: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
