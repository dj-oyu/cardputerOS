/* Host unit test for drivers/input/kbd_core.c (keymaps, modifier FSM,
 * Unicode translation, key repeat).  Build + run: tests/host/input/run.sh */
#include <stdio.h>
#include <string.h>
#include "kbd_core.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- fake glue ------------------------------------------------------------- */
#define MAXEV 256
static cz_key_event_t evs[MAXEV];
static int nev;
static int timer_ms[KBD_NTIMERS];      /* -1 = not armed */
static int led_sym, led_caps, led_fn, led_calls, state_calls;
static kbd_core_t K;

static void op_emit(void *ctx, const cz_key_event_t *ev) { (void)ctx; if (nev < MAXEV) evs[nev++] = *ev; }
static void op_leds(void *ctx, u8 s, u8 c, u8 f) { (void)ctx; led_sym = s; led_caps = c; led_fn = f; led_calls++; }
static void op_timer(void *ctx, int id, int ms) { (void)ctx; timer_ms[id] = ms < 0 ? -1 : ms; }
static void op_state(void *ctx) { (void)ctx; state_calls++; }
static const kbd_core_ops_t ops = { op_emit, op_leds, op_timer, op_state };

static void reset_all(void)
{
    kbd_core_init(&K, &ops, NULL);
    for (int i = 0; i < KBD_NTIMERS; i++)
        timer_ms[i] = -1;
    nev = 0;
    led_sym = led_caps = led_fn = led_calls = state_calls = 0;
}
static void clear(void) { nev = 0; }
static void down(int r, int c) { kbd_core_matrix(&K, r, c, true); }
static void up(int r, int c) { kbd_core_matrix(&K, r, c, false); }
static void tap(int r, int c) { down(r, c); up(r, c); }
/* Let a pending timer expire (as the kernel timer thread would). */
static bool fire(int id)
{
    if (timer_ms[id] < 0)
        return false;
    timer_ms[id] = -1;
    kbd_core_timeout(&K, id);
    return true;
}
/* Let all modifier timers expire (wait > 300 ms with nothing pressed). */
static void wait_tap(void) { for (int i = 0; i < KBD_NFSM; i++) fire(i); }

/* first PRESSED event of a non-modifier key in evs[] */
static const cz_key_event_t *first_press(void)
{
    for (int i = 0; i < nev; i++) {
        u16 c = evs[i].code;
        if (evs[i].action == CZ_KEY_PRESSED && c != CZ_KEY_LEFTSHIFT && c != CZ_KEY_SYM && c != CZ_KEY_FN &&
            c != CZ_KEY_LEFTCTRL && c != CZ_KEY_LEFTALT)
            return &evs[i];
    }
    return NULL;
}
/* press+release (r,c) and return the produced press event */
static cz_key_event_t type_key(int r, int c)
{
    static const cz_key_event_t none = { 0, 0, 0, 0, 0 };
    clear();
    tap(r, c);
    const cz_key_event_t *e = first_press();
    return e ? *e : none;
}

#define SHIFT 4, 1
#define FN    4, 2
#define SYM   4, 3
#define CTRL  3, 0
#define ALT   3, 1

/* position of a base-layer letter */
static void pos_of(char ch, int *r, int *c)
{
    static const char *rows[4] = { "234567890", "qwertyuiop", "asdfghjkl", "  zxcvbnm" };
    if (ch == '1') { *r = 4; *c = 4; return; }
    for (int i = 0; i < 4; i++) {
        const char *p = strchr(rows[i], ch);
        if (p && ch != ' ') { *r = i; *c = (int)(p - rows[i]); return; }
    }
    *r = *c = -1;
}

/* ---- tests ---------------------------------------------------------------- */
static void test_base(void)
{
    reset_all();
    const char *all = "1234567890qwertyuiopasdfghjklzxcvbnm";
    for (const char *p = all; *p; p++) {
        int r, c;
        pos_of(*p, &r, &c);
        cz_key_event_t e = type_key(r, c);
        CHECK(e.ch == (u32)*p && e.mods == 0, "base '%c' -> ch=%u mods=%x", *p, e.ch, e.mods);
    }
    cz_key_event_t e;
    e = type_key(3, 9); CHECK(e.code == CZ_KEY_SPACE && e.ch == ' ', "space");
    e = type_key(2, 9); CHECK(e.code == CZ_KEY_ENTER && e.ch == '\r', "enter ch=%u", e.ch);
    e = type_key(0, 9); CHECK(e.code == CZ_KEY_BACKSPACE && e.ch == '\b', "backspace");
    e = type_key(4, 0); CHECK(e.code == CZ_KEY_ESC && e.ch == 0x1b, "esc side button");
    e = type_key(4, 9); CHECK(e.code == CZ_KEY_TAB && e.ch == '\t', "tab side button");
    e = type_key(2, 0); CHECK(e.code == CZ_KEY_A, "A code");
    /* press + release pairing */
    clear();
    tap(1, 0);
    CHECK(nev == 2 && evs[0].action == CZ_KEY_PRESSED && evs[1].action == CZ_KEY_RELEASED &&
          evs[1].code == CZ_KEY_Q && evs[1].ch == 0, "q press/release (nev=%d)", nev);
    /* duplicate press / stray release ignored */
    clear();
    down(1, 1); down(1, 1); up(1, 1); up(1, 1);
    CHECK(nev == 2, "duplicates ignored (nev=%d)", nev);
    /* unused matrix positions */
    clear();
    tap(4, 5); tap(4, 8);
    CHECK(nev == 0, "unused positions silent");
    CHECK(K.repeat_delay_ms == 400 && K.repeat_rate_ms == 60, "repeat defaults");
}

static void test_shift(void)
{
    cz_key_event_t e;
    /* held shift */
    reset_all();
    down(SHIFT);
    CHECK(led_caps == KBD_LED_ON, "caps LED on while shift held");
    e = type_key(2, 0);
    CHECK(e.ch == 'A' && (e.mods & CZ_MOD_SHIFT), "shift+a -> 'A' (ch=%c mods=%x)", e.ch, e.mods);
    e = type_key(4, 4);
    CHECK(e.ch == '!' && e.code == CZ_KEY_1, "shift+1 -> '!' (%c)", e.ch);
    const char *d = "234567890", *s = "@#$%^&*()";
    for (int i = 0; i < 9; i++) {
        e = type_key(0, i);
        CHECK(e.ch == (u32)s[i], "shift+%c -> %c (got %c)", d[i], s[i], e.ch);
    }
    up(SHIFT);
    CHECK(led_caps == 0 && kbd_core_mods(&K) == 0, "shift used while held -> off on release");
    e = type_key(2, 0);
    CHECK(e.ch == 'a', "after shift release 'a'");

    /* quick tap, then key within 300 ms (no timeout): shift applies once */
    reset_all();
    tap(SHIFT);
    CHECK(timer_ms[KBD_FSM_SHIFT] == KBD_TAP_MS, "tap timer armed");
    CHECK(kbd_core_layer_state(&K, KBD_FSM_SHIFT) == KBD_LS_ONESHOT, "tap -> oneshot state");
    CHECK(led_caps == KBD_LED_ON, "LED on (not blinking) inside the 300 ms window");
    e = type_key(1, 0);
    CHECK(e.ch == 'Q', "tap shift, q -> 'Q'");
    CHECK(kbd_core_mods(&K) == 0 && led_caps == 0, "shift consumed");
    CHECK(timer_ms[KBD_FSM_SHIFT] == -1, "timer cancelled after consume");
    e = type_key(1, 0);
    CHECK(e.ch == 'q', "next key lower case");

    /* tap, wait > 300 ms -> one-shot, next key shifted, following not */
    reset_all();
    tap(SHIFT);
    wait_tap();
    CHECK(kbd_core_layer_state(&K, KBD_FSM_SHIFT) == KBD_LS_ONESHOT && led_caps == KBD_LED_BLINK,
          "one-shot armed, LED blinks (%d)", led_caps);
    e = type_key(2, 1);
    CHECK(e.ch == 'S', "one-shot s -> S");
    e = type_key(2, 1);
    CHECK(e.ch == 's', "one-shot used up");
    CHECK(led_caps == 0, "caps led off");

    /* one-shot cancelled by tapping shift again */
    reset_all();
    tap(SHIFT);
    wait_tap();
    tap(SHIFT);
    CHECK(kbd_core_mods(&K) == 0 && led_caps == 0, "one-shot cancelled");
    e = type_key(2, 1);
    CHECK(e.ch == 's', "after cancel lower");

    /* hold > 300 ms without typing -> ends on release */
    reset_all();
    down(SHIFT);
    fire(KBD_FSM_SHIFT);
    CHECK(kbd_core_layer_state(&K, KBD_FSM_SHIFT) == KBD_LS_HELD && led_caps == KBD_LED_ON, "hold state");
    up(SHIFT);
    CHECK(kbd_core_mods(&K) == 0, "hold released -> off");

    /* double tap -> caps lock */
    reset_all();
    tap(SHIFT);
    tap(SHIFT);
    CHECK(kbd_core_layer_state(&K, KBD_FSM_SHIFT) == KBD_LS_LOCKED, "double tap -> locked");
    CHECK(kbd_core_mods(&K) == CZ_MOD_CAPS && led_caps == KBD_LED_FAST, "caps mod + LED fast blink");
    CHECK(timer_ms[KBD_FSM_SHIFT] == -1, "no timer while locked");
    e = type_key(2, 0);
    CHECK(e.ch == 'A' && e.mods == CZ_MOD_CAPS, "caps a -> A");
    e = type_key(2, 1);
    CHECK(e.ch == 'S', "caps stays on");
    e = type_key(0, 0);
    CHECK(e.ch == '2', "caps lock does not shift digits (%c)", e.ch);
    e = type_key(3, 9);
    CHECK(e.ch == ' ', "caps space");
    /* Sym still works while caps locked */
    tap(SYM);
    e = type_key(1, 2);
    CHECK(e.ch == '_' && (e.mods & CZ_MOD_SYM), "sym while caps (%c)", e.ch);
    e = type_key(2, 2);
    CHECK(e.ch == 'D', "caps still on after sym");
    /* unlock with a tap */
    tap(SHIFT);
    CHECK(kbd_core_mods(&K) == 0 && led_caps == 0, "caps off");
    e = type_key(2, 0);
    CHECK(e.ch == 'a', "after caps off");
}

static void test_sym(void)
{
    static const struct { int r, c; char ch; u16 code; } tab[] = {
        { 4, 4, '!', CZ_KEY_1 }, { 0, 0, '@', CZ_KEY_2 }, { 0, 1, '#', CZ_KEY_3 }, { 0, 2, '$', CZ_KEY_4 },
        { 0, 3, '%', CZ_KEY_5 }, { 0, 4, '^', CZ_KEY_6 }, { 0, 5, '&', CZ_KEY_7 }, { 0, 6, '*', CZ_KEY_8 },
        { 0, 7, '(', CZ_KEY_9 }, { 0, 8, ')', CZ_KEY_0 },
        { 1, 0, '~', CZ_KEY_GRAVE }, { 1, 1, '`', CZ_KEY_GRAVE }, { 1, 2, '_', CZ_KEY_MINUS },
        { 1, 3, '-', CZ_KEY_MINUS }, { 1, 4, '+', CZ_KEY_EQUAL }, { 1, 5, '=', CZ_KEY_EQUAL },
        { 1, 6, '[', CZ_KEY_LEFTBRACE }, { 1, 7, ']', CZ_KEY_RIGHTBRACE }, { 1, 8, '{', CZ_KEY_LEFTBRACE },
        { 1, 9, '}', CZ_KEY_RIGHTBRACE },
        { 2, 0, ';', CZ_KEY_SEMICOLON }, { 2, 1, ':', CZ_KEY_SEMICOLON }, { 2, 2, '\'', CZ_KEY_APOSTROPHE },
        { 2, 4, '"', CZ_KEY_APOSTROPHE }, { 2, 5, '<', CZ_KEY_COMMA }, { 2, 6, '>', CZ_KEY_DOT },
        { 2, 7, '\\', CZ_KEY_BACKSLASH }, { 2, 8, '|', CZ_KEY_BACKSLASH },
        { 3, 5, ',', CZ_KEY_COMMA }, { 3, 6, '.', CZ_KEY_DOT }, { 3, 7, '/', CZ_KEY_SLASH },
        { 3, 8, '?', CZ_KEY_SLASH },
    };
    char seen[128] = { 0 };
    reset_all();
    for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        tap(SYM);                 /* tap: key typed inside the 300 ms window */
        CHECK(led_sym == KBD_LED_ON, "sym LED");
        cz_key_event_t e = type_key(tab[i].r, tab[i].c);
        CHECK(e.ch == (u32)tab[i].ch && e.code == tab[i].code && (e.mods & CZ_MOD_SYM),
              "sym (%d,%d) -> '%c' code %u (got ch=%u code=%u mods=%x)", tab[i].r, tab[i].c, tab[i].ch,
              tab[i].code, e.ch, e.code, e.mods);
        CHECK(kbd_core_mods(&K) == 0 && led_sym == 0, "sym used up");
        seen[(int)tab[i].ch] = 1;
    }
    int punct = 0;
    for (int c = 33; c < 127; c++)
        if (seen[c]) punct++;
    CHECK(punct == 32, "all 32 ASCII punctuation chars reachable (%d)", punct);

    /* sym layer keeps Enter / Backspace / Space / Esc / Tab; reserved keys are silent */
    reset_all();
    tap(SYM); CHECK(type_key(2, 9).code == CZ_KEY_ENTER, "sym enter");
    tap(SYM); CHECK(type_key(0, 9).code == CZ_KEY_BACKSPACE, "sym bs");
    tap(SYM); CHECK(type_key(3, 9).ch == ' ', "sym space");
    tap(SYM); CHECK(type_key(4, 0).code == CZ_KEY_ESC, "sym esc");
    tap(SYM); CHECK(type_key(4, 9).code == CZ_KEY_TAB, "sym tab");
    clear();
    tap(SYM); tap(2, 3); tap(SYM); tap(3, 2); tap(SYM); tap(3, 3); tap(SYM); tap(3, 4);
    int nonmod = 0;
    for (int i = 0; i < nev; i++)
        if (evs[i].code != CZ_KEY_SYM) nonmod++;
    CHECK(nonmod == 0, "sym F/Z/X/C reserved (nev=%d)", nonmod);
    CHECK(kbd_core_mods(&K) == 0, "reserved key still uses up the sym tap");

    /* held sym: several symbols */
    reset_all();
    down(SYM);
    CHECK(type_key(1, 3).ch == '-' && type_key(1, 3).ch == '-', "held sym repeats layer");
    up(SYM);
    CHECK(type_key(1, 3).ch == 'r', "after held sym");

    /* sym lock */
    reset_all();
    tap(SYM); tap(SYM);
    CHECK(kbd_core_layer_state(&K, KBD_FSM_SYM) == KBD_LS_LOCKED && led_sym == KBD_LED_FAST, "sym lock");
    CHECK(type_key(0, 0).ch == '@' && type_key(0, 1).ch == '#', "sym lock symbols");
    /* shift and fn are blocked while sym is on */
    tap(SHIFT);
    CHECK(!(kbd_core_mods(&K) & CZ_MOD_SHIFT), "shift blocked by sym");
    tap(FN);
    CHECK(!(kbd_core_mods(&K) & CZ_MOD_FN), "fn blocked by sym");
    tap(SYM);
    CHECK(kbd_core_mods(&K) == 0 && !led_sym, "sym unlock");
    CHECK(type_key(0, 0).ch == '2', "after sym unlock");

    /* sym is blocked while (non-locked) shift or fn is on */
    reset_all();
    down(SHIFT);
    tap(SYM);
    CHECK(!(kbd_core_mods(&K) & CZ_MOD_SYM), "sym blocked by shift");
    CHECK(type_key(1, 2).ch == 'E', "still shift");
    up(SHIFT);
}

static void test_fn(void)
{
    static const struct { int r, c; u16 code; } tab[] = {
        { 2, 3, CZ_KEY_UP }, { 3, 2, CZ_KEY_LEFT }, { 3, 3, CZ_KEY_DOWN }, { 3, 4, CZ_KEY_RIGHT },
        { 4, 4, CZ_KEY_F1 }, { 0, 0, CZ_KEY_F2 }, { 0, 8, CZ_KEY_F10 }, { 1, 8, CZ_KEY_F11 },
        { 1, 9, CZ_KEY_F12 }, { 0, 9, CZ_KEY_DELETE }, { 2, 7, CZ_KEY_HOME }, { 3, 7, CZ_KEY_END },
        { 2, 8, CZ_KEY_PAGEUP }, { 3, 8, CZ_KEY_PAGEDOWN }, { 3, 6, CZ_KEY_INSERT },
        { 1, 0, CZ_KEY_PLAYPAUSE }, { 1, 1, CZ_KEY_PREVIOUSSONG }, { 1, 2, CZ_KEY_NEXTSONG },
        { 2, 0, CZ_KEY_MUTE }, { 2, 1, CZ_KEY_VOLUMEDOWN }, { 2, 2, CZ_KEY_VOLUMEUP },
        { 1, 6, CZ_KEY_BRIGHTNESSDOWN }, { 1, 7, CZ_KEY_BRIGHTNESSUP },
        { 2, 5, CZ_KEY_HELP }, { 2, 6, CZ_KEY_SYSRQ },
    };
    reset_all();
    for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        tap(FN);
        CHECK(led_fn == KBD_LED_ON, "fn LED");
        cz_key_event_t e = type_key(tab[i].r, tab[i].c);
        CHECK(e.code == tab[i].code && e.ch == 0 && (e.mods & CZ_MOD_FN),
              "fn (%d,%d) -> %u (got %u ch=%u)", tab[i].r, tab[i].c, tab[i].code, e.code, e.ch);
        CHECK(led_fn == 0, "fn used up");
    }
    /* letters that stay letters in the Fn layer */
    tap(FN); CHECK(type_key(1, 3).ch == 'r', "fn r");
    tap(FN); CHECK(type_key(3, 5).ch == 'v', "fn v");

    /* held Fn: arrow navigation, several keys */
    reset_all();
    down(FN);
    CHECK(type_key(2, 3).code == CZ_KEY_UP && type_key(3, 3).code == CZ_KEY_DOWN, "held fn arrows");
    up(FN);
    CHECK(type_key(2, 3).ch == 'f', "after fn release");

    /* Fn lock */
    reset_all();
    tap(FN); tap(FN);
    CHECK(kbd_core_layer_state(&K, KBD_FSM_FN) == KBD_LS_LOCKED && led_fn == KBD_LED_FAST, "fn lock");
    CHECK(type_key(3, 2).code == CZ_KEY_LEFT && type_key(3, 4).code == CZ_KEY_RIGHT, "fn lock arrows");
    /* Fn + Shift combine */
    down(SHIFT);
    cz_key_event_t e = type_key(3, 4);
    CHECK(e.code == CZ_KEY_RIGHT && (e.mods & CZ_MOD_SHIFT) && (e.mods & CZ_MOD_FN), "fn+shift+right");
    up(SHIFT);
    tap(FN);
    CHECK(kbd_core_mods(&K) == 0 && led_fn == 0, "fn unlock");
}

static void test_ctrl_alt(void)
{
    reset_all();
    clear();
    down(CTRL);
    CHECK(nev == 1 && evs[0].code == CZ_KEY_LEFTCTRL && evs[0].ch == 0 && (evs[0].mods & CZ_MOD_CTRL),
          "ctrl key event");
    cz_key_event_t e = type_key(3, 4);
    CHECK(e.code == CZ_KEY_C && e.ch == 'c' && e.mods == CZ_MOD_CTRL, "ctrl+c (ch=%u mods=%x)", e.ch, e.mods);
    clear();
    up(CTRL);
    CHECK(nev == 1 && evs[0].action == CZ_KEY_RELEASED && evs[0].mods == 0, "ctrl release");
    CHECK(type_key(3, 4).mods == 0, "ctrl released");

    down(ALT);
    e = type_key(3, 3);
    CHECK(e.ch == 'x' && e.mods == CZ_MOD_ALT, "alt+x");
    up(ALT);

    /* ctrl does not consume a pending one-shot shift */
    reset_all();
    tap(SHIFT);
    wait_tap();
    down(CTRL);
    up(CTRL);
    CHECK(kbd_core_mods(&K) == CZ_MOD_SHIFT, "one-shot survives ctrl tap");
    down(CTRL);
    e = type_key(1, 9);
    CHECK(e.ch == 'P' && e.mods == (CZ_MOD_CTRL | CZ_MOD_SHIFT), "ctrl+shift+p");
    up(CTRL);
    CHECK(kbd_core_mods(&K) == 0, "one-shot used");

    /* ctrl + sym symbol (Ctrl+[ ) */
    down(CTRL);
    tap(SYM);
    e = type_key(1, 6);
    CHECK(e.ch == '[' && (e.mods & CZ_MOD_CTRL), "ctrl+[");
    up(CTRL);
}

static void test_tap_window(void)
{
    cz_key_event_t e;
    /* modifier held while typing: no one-shot afterwards (vendor "Sym stays on" fix) */
    reset_all();
    down(SYM);
    e = type_key(0, 0);
    CHECK(e.ch == '@', "held sym @");
    up(SYM);
    CHECK(kbd_core_mods(&K) == 0, "sym off after held use");

    /* key pressed inside the window, released after it -> used up when released */
    reset_all();
    tap(SHIFT);
    clear();
    down(2, 0);
    fire(KBD_FSM_SHIFT);      /* window expires while A is held */
    up(2, 0);
    CHECK(evs[0].ch == 'A', "A shifted");
    CHECK(kbd_core_mods(&K) == 0, "shift used up by key that crossed the window");

    /* a key already held before the modifier tap does not consume it */
    reset_all();
    down(2, 0);
    tap(SHIFT);
    up(2, 0);
    CHECK(kbd_core_mods(&K) == CZ_MOD_SHIFT, "pre-held key does not consume one-shot");
    e = type_key(2, 1);
    CHECK(e.ch == 'S', "one-shot applies to next key");
}

static void test_repeat(void)
{
    reset_all();
    kbd_core_set_repeat(&K, 400, 60);
    clear();
    down(2, 0);
    CHECK(timer_ms[KBD_TIMER_REPEAT] == 400, "repeat delay armed (%d)", timer_ms[KBD_TIMER_REPEAT]);
    fire(KBD_TIMER_REPEAT);
    CHECK(nev == 2 && evs[1].action == CZ_KEY_REPEAT && evs[1].ch == 'a' && evs[1].code == CZ_KEY_A,
          "first repeat");
    CHECK(timer_ms[KBD_TIMER_REPEAT] == 60, "repeat rate armed");
    fire(KBD_TIMER_REPEAT);
    fire(KBD_TIMER_REPEAT);
    CHECK(nev == 4 && evs[3].action == CZ_KEY_REPEAT, "more repeats");
    up(2, 0);
    CHECK(timer_ms[KBD_TIMER_REPEAT] == -1, "repeat cancelled on release");
    CHECK(evs[nev - 1].action == CZ_KEY_RELEASED, "release after repeats");

    /* repeat of a shifted / Fn key keeps press-time translation */
    reset_all();
    down(FN);
    clear();
    down(2, 3);
    up(FN);
    fire(KBD_TIMER_REPEAT);
    CHECK(evs[nev - 1].action == CZ_KEY_REPEAT && evs[nev - 1].code == CZ_KEY_UP, "fn+up repeats as UP");
    up(2, 3);

    /* second key takes over the repeat */
    reset_all();
    down(2, 0);
    down(2, 1);
    clear();
    fire(KBD_TIMER_REPEAT);
    CHECK(nev == 1 && evs[0].code == CZ_KEY_S && evs[0].action == CZ_KEY_REPEAT, "repeat follows last key");
    up(2, 1);
    CHECK(timer_ms[KBD_TIMER_REPEAT] == -1, "no repeat for older key");
    up(2, 0);

    /* modifiers never repeat */
    reset_all();
    down(CTRL); down(SHIFT); down(SYM); down(ALT);
    CHECK(timer_ms[KBD_TIMER_REPEAT] == -1, "modifiers do not repeat");

    /* disabled */
    reset_all();
    kbd_core_set_repeat(&K, 0, 60);
    down(2, 0);
    CHECK(timer_ms[KBD_TIMER_REPEAT] == -1, "repeat disabled");
}

static void test_reset_leds(void)
{
    reset_all();
    down(CTRL);
    down(2, 0);
    tap(FN); tap(FN);
    CHECK(led_fn == KBD_LED_FAST && !led_sym && !led_caps, "fn led only");
    clear();
    kbd_core_reset(&K);
    CHECK(kbd_core_mods(&K) == 0 && led_fn == KBD_LED_OFF, "reset clears layers + leds");
    int rel = 0;
    for (int i = 0; i < nev; i++)
        if (evs[i].action == CZ_KEY_RELEASED) rel++;
    CHECK(rel == 2, "reset releases held keys (%d)", rel);
    CHECK(!kbd_core_key_down(&K, 2, 0), "key state cleared");
    /* one-shot Fn and Sym blink; using them turns the LED off */
    tap(FN);
    wait_tap();
    CHECK(led_fn == KBD_LED_BLINK && kbd_core_led_mode(&K, KBD_FSM_FN) == KBD_LED_BLINK, "fn one-shot blinks");
    tap(3, 2);
    CHECK(led_fn == KBD_LED_OFF, "fn one-shot used");
    tap(SYM);
    wait_tap();
    CHECK(led_sym == KBD_LED_BLINK, "sym one-shot blinks");
    tap(SYM);
    CHECK(led_sym == KBD_LED_OFF, "sym one-shot cancelled");

    /* LED callback only on change */
    reset_all();
    down(SHIFT);
    int calls = led_calls;
    type_key(2, 0);
    CHECK(led_calls == calls, "no redundant LED updates");
    up(SHIFT);
    CHECK(state_calls > 0, "state callback");
}

static void test_keymap_table(void)
{
    CHECK(kbd_keymap_raw(KBD_LAYER_BASE, 4, 3) == CZ_KEY_SYM, "sym pos");
    CHECK(kbd_keymap_raw(KBD_LAYER_BASE, 4, 2) == CZ_KEY_FN, "fn pos");
    CHECK(kbd_keymap_raw(KBD_LAYER_SYM, 0, 8) == CZ_KEY_MUHENKAN, "dts keymap1 verbatim");
    CHECK(kbd_keymap_raw(KBD_LAYER_FN, 2, 3) == CZ_KEY_UP, "dts keymap2 verbatim");
    CHECK(kbd_keymap_raw(5, 0, 0) == 0 && kbd_keymap_raw(0, 5, 0) == 0, "bounds");
    reset_all();
    kbd_core_matrix(&K, 7, 3, true);
    kbd_core_matrix(&K, -1, 0, true);
    CHECK(nev == 0, "out of range ignored");
}

int main(void)
{
    test_base();
    test_shift();
    test_sym();
    test_fn();
    test_ctrl_alt();
    test_tap_window();
    test_repeat();
    test_reset_leds();
    test_keymap_table();
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "OK", checks, fails);
    return fails ? 1 : 0;
}
