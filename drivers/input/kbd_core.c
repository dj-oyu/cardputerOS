/* Portable keyboard core (see kbd_core.h).  Compiled for the kernel and for
 * the host unit test: only <cz/keys.h>/<cz/types.h>, no kernel calls.      */
#include "kbd_core.h"

/* ---------------------------------------------------------------------------
 * Keymaps: the three tables of cardputerzero-v5-overlay.dts (linux,keymap,
 * linux,keymap1, linux,keymap2) as [row][col] = Linux key code.
 * 0 = no key (unused matrix position or KEY_RESERVED in the overlay).
 * (4,1) Shift, (4,2) Fn and (4,3) Sym are handled by the modifier FSMs and
 * never looked up in the Sym/Fn tables.
 * ------------------------------------------------------------------------- */
static const u16 keymaps[KBD_NLAYERS][KBD_ROWS][KBD_COLS] = {
    [KBD_LAYER_BASE] = {
        { CZ_KEY_2, CZ_KEY_3, CZ_KEY_4, CZ_KEY_5, CZ_KEY_6, CZ_KEY_7, CZ_KEY_8, CZ_KEY_9,
          CZ_KEY_0, CZ_KEY_BACKSPACE },
        { CZ_KEY_Q, CZ_KEY_W, CZ_KEY_E, CZ_KEY_R, CZ_KEY_T, CZ_KEY_Y, CZ_KEY_U, CZ_KEY_I,
          CZ_KEY_O, CZ_KEY_P },
        { CZ_KEY_A, CZ_KEY_S, CZ_KEY_D, CZ_KEY_F, CZ_KEY_G, CZ_KEY_H, CZ_KEY_J, CZ_KEY_K,
          CZ_KEY_L, CZ_KEY_ENTER },
        { CZ_KEY_LEFTCTRL, CZ_KEY_LEFTALT, CZ_KEY_Z, CZ_KEY_X, CZ_KEY_C, CZ_KEY_V, CZ_KEY_B,
          CZ_KEY_N, CZ_KEY_M, CZ_KEY_SPACE },
        { CZ_KEY_ESC, CZ_KEY_LEFTSHIFT, CZ_KEY_FN, CZ_KEY_SYM, CZ_KEY_1, 0, 0, 0, 0, CZ_KEY_TAB },
    },
    [KBD_LAYER_SYM] = {
        { CZ_KEY_RIGHTBRACE, CZ_KEY_SEMICOLON, CZ_KEY_APOSTROPHE, CZ_KEY_GRAVE, CZ_KEY_BACKSLASH,
          CZ_KEY_COMMA, CZ_KEY_DOT, CZ_KEY_SLASH, CZ_KEY_MUHENKAN, CZ_KEY_BACKSPACE },
        { CZ_KEY_KPASTERISK, CZ_KEY_NUMLOCK, CZ_KEY_SCROLLLOCK, CZ_KEY_KP7, CZ_KEY_KP8, CZ_KEY_KP9,
          CZ_KEY_KPMINUS, CZ_KEY_KP4, CZ_KEY_KP5, CZ_KEY_KP6 },
        { CZ_KEY_KP1, CZ_KEY_KP2, CZ_KEY_KP3, 0, CZ_KEY_KP0, CZ_KEY_KPDOT, CZ_KEY_ZENKAKUHANKAKU,
          CZ_KEY_102ND, CZ_KEY_RO, CZ_KEY_ENTER },
        { CZ_KEY_LEFTCTRL, CZ_KEY_LEFTALT, 0, 0, 0, CZ_KEY_KATAKANA, CZ_KEY_HIRAGANA, CZ_KEY_HENKAN,
          CZ_KEY_KATAKANAHIRAGANA, CZ_KEY_SPACE },
        { CZ_KEY_ESC, CZ_KEY_KPPLUS, CZ_KEY_FN, CZ_KEY_SYM, CZ_KEY_LEFTBRACE, 0, 0, 0, 0, CZ_KEY_TAB },
    },
    [KBD_LAYER_FN] = {
        { CZ_KEY_F2, CZ_KEY_F3, CZ_KEY_F4, CZ_KEY_F5, CZ_KEY_F6, CZ_KEY_F7, CZ_KEY_F8, CZ_KEY_F9,
          CZ_KEY_F10, CZ_KEY_DELETE },
        { CZ_KEY_PLAYPAUSE, CZ_KEY_PREVIOUSSONG, CZ_KEY_NEXTSONG, CZ_KEY_R, CZ_KEY_T, CZ_KEY_Y,
          CZ_KEY_BRIGHTNESSDOWN, CZ_KEY_BRIGHTNESSUP, CZ_KEY_F11, CZ_KEY_F12 },
        { CZ_KEY_MUTE, CZ_KEY_VOLUMEDOWN, CZ_KEY_VOLUMEUP, CZ_KEY_UP, CZ_KEY_G, CZ_KEY_HELP,
          CZ_KEY_SYSRQ, CZ_KEY_HOME, CZ_KEY_PAGEUP, CZ_KEY_ENTER },
        { CZ_KEY_LEFTCTRL, CZ_KEY_LEFTALT, CZ_KEY_LEFT, CZ_KEY_DOWN, CZ_KEY_RIGHT, CZ_KEY_V,
          CZ_KEY_INSERT, CZ_KEY_END, CZ_KEY_PAGEDOWN, CZ_KEY_SPACE },
        { CZ_KEY_ESC, CZ_KEY_LEFTSHIFT, CZ_KEY_FN, CZ_KEY_SYM, CZ_KEY_F1, 0, 0, 0, 0, CZ_KEY_TAB },
    },
};

/* The Sym layer reuses odd Linux codes; the vendor console keymap
 * (tca8418_keypad_m5stack_keymap.map) turns them into ASCII symbols.  We
 * report the US-layout key that types the symbol (like the emulator's
 * host keyboard path does), and the symbol itself in ch.                    */
static const struct { u16 raw, us; u8 shifted; } sym_xlat[] = {
    { CZ_KEY_LEFTBRACE,        CZ_KEY_1,          1 },  /* ! */
    { CZ_KEY_RIGHTBRACE,       CZ_KEY_2,          1 },  /* @ */
    { CZ_KEY_SEMICOLON,        CZ_KEY_3,          1 },  /* # */
    { CZ_KEY_APOSTROPHE,       CZ_KEY_4,          1 },  /* $ */
    { CZ_KEY_GRAVE,            CZ_KEY_5,          1 },  /* % */
    { CZ_KEY_BACKSLASH,        CZ_KEY_6,          1 },  /* ^ */
    { CZ_KEY_COMMA,            CZ_KEY_7,          1 },  /* & */
    { CZ_KEY_DOT,              CZ_KEY_8,          1 },  /* * */
    { CZ_KEY_SLASH,            CZ_KEY_9,          1 },  /* ( */
    { CZ_KEY_MUHENKAN,         CZ_KEY_0,          1 },  /* ) */
    { CZ_KEY_KPASTERISK,       CZ_KEY_GRAVE,      1 },  /* ~ */
    { CZ_KEY_NUMLOCK,          CZ_KEY_GRAVE,      0 },  /* ` */
    { CZ_KEY_SCROLLLOCK,       CZ_KEY_MINUS,      1 },  /* _ */
    { CZ_KEY_KP7,              CZ_KEY_MINUS,      0 },  /* - */
    { CZ_KEY_KP8,              CZ_KEY_EQUAL,      1 },  /* + */
    { CZ_KEY_KP9,              CZ_KEY_EQUAL,      0 },  /* = */
    { CZ_KEY_KPMINUS,          CZ_KEY_LEFTBRACE,  0 },  /* [ */
    { CZ_KEY_KP4,              CZ_KEY_RIGHTBRACE, 0 },  /* ] */
    { CZ_KEY_KP5,              CZ_KEY_LEFTBRACE,  1 },  /* { */
    { CZ_KEY_KP6,              CZ_KEY_RIGHTBRACE, 1 },  /* } */
    { CZ_KEY_KP1,              CZ_KEY_SEMICOLON,  0 },  /* ; */
    { CZ_KEY_KP2,              CZ_KEY_SEMICOLON,  1 },  /* : */
    { CZ_KEY_KP3,              CZ_KEY_APOSTROPHE, 0 },  /* ' */
    { CZ_KEY_KP0,              CZ_KEY_APOSTROPHE, 1 },  /* " */
    { CZ_KEY_KPDOT,            CZ_KEY_COMMA,      1 },  /* < */
    { CZ_KEY_ZENKAKUHANKAKU,   CZ_KEY_DOT,        1 },  /* > */
    { CZ_KEY_102ND,            CZ_KEY_BACKSLASH,  0 },  /* \ */
    { CZ_KEY_RO,               CZ_KEY_BACKSLASH,  1 },  /* | */
    { CZ_KEY_KATAKANA,         CZ_KEY_COMMA,      0 },  /* , */
    { CZ_KEY_HIRAGANA,         CZ_KEY_DOT,        0 },  /* . */
    { CZ_KEY_HENKAN,           CZ_KEY_SLASH,      0 },  /* / */
    { CZ_KEY_KATAKANAHIRAGANA, CZ_KEY_SLASH,      1 },  /* ? */
};

u16 kbd_keymap_raw(int layer, int row, int col)
{
    if (layer < 0 || layer >= KBD_NLAYERS || row < 0 || row >= KBD_ROWS || col < 0 || col >= KBD_COLS)
        return 0;
    return keymaps[layer][row][col];
}

/* ---- US layout characters -------------------------------------------------- */
static const char row_qp[] = "qwertyuiop";      /* KEY_Q (16) .. KEY_P (25) */
static const char row_al[] = "asdfghjkl";       /* KEY_A (30) .. KEY_L (38) */
static const char row_zm[] = "zxcvbnm";         /* KEY_Z (44) .. KEY_M (50) */
static const char digits[] = "1234567890";      /* KEY_1 (2) .. KEY_0 (11) */
static const char digits_sh[] = "!@#$%^&*()";

u32 kbd_us_char(u16 code, bool shift, bool caps)
{
    char c = 0;
    if (code >= CZ_KEY_Q && code <= CZ_KEY_P)
        c = row_qp[code - CZ_KEY_Q];
    else if (code >= CZ_KEY_A && code <= CZ_KEY_L)
        c = row_al[code - CZ_KEY_A];
    else if (code >= CZ_KEY_Z && code <= CZ_KEY_M)
        c = row_zm[code - CZ_KEY_Z];
    if (c)
        return (u32)((shift != caps) ? c - 'a' + 'A' : c);
    if (code >= CZ_KEY_1 && code <= CZ_KEY_0)
        return (u32)(shift ? digits_sh : digits)[code - CZ_KEY_1];
    switch (code) {
    case CZ_KEY_MINUS:      return shift ? '_' : '-';
    case CZ_KEY_EQUAL:      return shift ? '+' : '=';
    case CZ_KEY_LEFTBRACE:  return shift ? '{' : '[';
    case CZ_KEY_RIGHTBRACE: return shift ? '}' : ']';
    case CZ_KEY_SEMICOLON:  return shift ? ':' : ';';
    case CZ_KEY_APOSTROPHE: return shift ? '"' : '\'';
    case CZ_KEY_GRAVE:      return shift ? '~' : '`';
    case CZ_KEY_BACKSLASH:  return shift ? '|' : '\\';
    case CZ_KEY_COMMA:      return shift ? '<' : ',';
    case CZ_KEY_DOT:        return shift ? '>' : '.';
    case CZ_KEY_SLASH:      return shift ? '?' : '/';
    case CZ_KEY_SPACE:      return ' ';
    /* control characters, same values the emulator's PV keyboard sends */
    case CZ_KEY_ENTER:      return '\r';
    case CZ_KEY_TAB:        return '\t';
    case CZ_KEY_BACKSPACE:  return '\b';
    case CZ_KEY_ESC:        return 0x1b;
    default:                return 0;
    }
}

u16 kbd_translate(int layer, u16 raw, u8 mods, u32 *ch)
{
    if (layer == KBD_LAYER_SYM) {
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(sym_xlat); i++) {
            if (sym_xlat[i].raw == raw) {
                *ch = kbd_us_char(sym_xlat[i].us, sym_xlat[i].shifted, false);
                return sym_xlat[i].us;
            }
        }
    }
    *ch = kbd_us_char(raw, (mods & CZ_MOD_SHIFT) != 0, (mods & CZ_MOD_CAPS) != 0);
    return raw;
}

/* ---------------------------------------------------------------------------
 * Modifier state machine (behaviour of the vendor tca8418_fsm.c)
 * ------------------------------------------------------------------------- */
enum {
    S_IDLE = 0,
    S_ACTIVE,          /* held, < 300 ms so far                                  */
    S_WAIT,            /* released quickly: layer still on, 300 ms decision window */
    S_ONESHOT,         /* applies to the next key                                */
    S_HOLD,            /* held > 300 ms: ends on release                         */
    S_LOCKED,          /* double tap, key still down                             */
    S_LOCKED_WAIT,     /* locked                                                 */
    S_LOCKED_LEAVE,    /* locked, tapped again: ends on release                  */
};
enum { E_PRESS, E_RELEASE, E_OTHER_RELEASE, E_TIMEOUT, E_OTHER_PRESS };

static bool st_locked(u8 st) { return st == S_LOCKED || st == S_LOCKED_WAIT || st == S_LOCKED_LEAVE; }
static bool st_timed(u8 st)  { return st == S_ACTIVE || st == S_WAIT; }

static void fsm_goto(kbd_fsm_t *f, u8 next)
{
    if (f->st == S_ONESHOT || f->st == S_HOLD || f->st == S_LOCKED_LEAVE)
        f->layer = false;                       /* leaving the layer */
    f->st = next;
    if (next == S_ACTIVE) {
        f->used = false;
        f->layer = true;
    }
}

/* A key went through the layer while held / inside the 300 ms window: the
 * layer is used up, no one-shot for the following key. */
static void fsm_consume(kbd_fsm_t *f)
{
    f->layer = false;
    f->st = S_IDLE;
}

static void fsm_event(kbd_fsm_t *f, int e)
{
    switch (f->st) {
    case S_IDLE:
        if (e == E_PRESS)
            fsm_goto(f, S_ACTIVE);
        break;
    case S_ACTIVE:
        if (e == E_RELEASE) {
            if (f->used)
                fsm_consume(f);
            else
                fsm_goto(f, S_WAIT);
        } else if (e == E_OTHER_PRESS) {
            f->used = true;
        } else if (e == E_TIMEOUT) {
            fsm_goto(f, S_HOLD);
        }
        break;
    case S_WAIT:
        if (e == E_TIMEOUT)
            fsm_goto(f, S_ONESHOT);
        else if (e == E_OTHER_PRESS)
            f->used = true;
        else if (e == E_OTHER_RELEASE && f->used)
            fsm_consume(f);
        else if (e == E_PRESS)
            fsm_goto(f, S_LOCKED);
        break;
    case S_ONESHOT:
        if (e == E_OTHER_RELEASE)
            fsm_goto(f, S_IDLE);
        break;
    case S_HOLD:
        if (e == E_RELEASE)
            fsm_goto(f, S_IDLE);
        break;
    case S_LOCKED:
        if (e == E_RELEASE)
            fsm_goto(f, S_LOCKED_WAIT);
        break;
    case S_LOCKED_WAIT:
        if (e == E_PRESS)
            fsm_goto(f, S_LOCKED_LEAVE);
        break;
    case S_LOCKED_LEAVE:
        if (e == E_RELEASE)
            fsm_goto(f, S_IDLE);
        break;
    default:
        break;
    }
}

/* ---- helpers ------------------------------------------------------------------ */
static void timer_set(kbd_core_t *k, int id, int ms)
{
    if (k->ops && k->ops->timer)
        k->ops->timer(k->ctx, id, ms);
}

static void fsm_sync_timer(kbd_core_t *k, int id)
{
    timer_set(k, id, st_timed(k->fsm[id].st) ? KBD_TAP_MS : -1);
}

static void emit(kbd_core_t *k, const cz_key_event_t *ev)
{
    if (k->ops && k->ops->emit)
        k->ops->emit(k->ctx, ev);
}

u8 kbd_core_mods(const kbd_core_t *k)
{
    u8 m = 0;
    if (k->fsm[KBD_FSM_SHIFT].layer)
        m |= st_locked(k->fsm[KBD_FSM_SHIFT].st) ? CZ_MOD_CAPS : CZ_MOD_SHIFT;
    if (k->fsm[KBD_FSM_SYM].layer)
        m |= CZ_MOD_SYM;
    if (k->fsm[KBD_FSM_FN].layer)
        m |= CZ_MOD_FN;
    if (k->ctrl)
        m |= CZ_MOD_CTRL;
    if (k->alt)
        m |= CZ_MOD_ALT;
    return m;
}

int kbd_core_layer_state(const kbd_core_t *k, int id)
{
    if (id < 0 || id >= KBD_NFSM || !k->fsm[id].layer)
        return KBD_LS_OFF;
    switch (k->fsm[id].st) {
    case S_WAIT:
    case S_ONESHOT:
        return KBD_LS_ONESHOT;
    case S_LOCKED:
    case S_LOCKED_WAIT:
    case S_LOCKED_LEAVE:
        return KBD_LS_LOCKED;
    default:
        return KBD_LS_HELD;
    }
}

bool kbd_core_key_down(const kbd_core_t *k, int row, int col)
{
    if (row < 0 || row >= KBD_ROWS || col < 0 || col >= KBD_COLS)
        return false;
    return k->key[row][col].down;
}

int kbd_core_led_mode(const kbd_core_t *k, int id)
{
    if (id < 0 || id >= KBD_NFSM || !k->fsm[id].layer)
        return KBD_LED_OFF;
    if (k->fsm[id].st == S_ONESHOT)
        return KBD_LED_BLINK;
    if (st_locked(k->fsm[id].st))
        return KBD_LED_FAST;
    return KBD_LED_ON;            /* held, hold, 300 ms window */
}

/* Tell the glue about LED / modifier state changes. */
static void report(kbd_core_t *k)
{
    bool led_changed = false;
    for (int i = 0; i < KBD_NFSM; i++) {
        u8 m = (u8)kbd_core_led_mode(k, i);
        if (m != k->leds_reported[i]) {
            k->leds_reported[i] = m;
            led_changed = true;
        }
    }
    if (led_changed && k->ops && k->ops->leds)
        k->ops->leds(k->ctx, k->leds_reported[KBD_FSM_SYM], k->leds_reported[KBD_FSM_SHIFT],
                     k->leds_reported[KBD_FSM_FN]);
    bool changed = false;
    u8 mods = kbd_core_mods(k);
    if (mods != k->mods_reported) {
        k->mods_reported = mods;
        changed = true;
    }
    for (int i = 0; i < KBD_NFSM; i++) {
        u8 ls = (u8)kbd_core_layer_state(k, i);
        if (ls != k->ls_reported[i]) {
            k->ls_reported[i] = ls;
            changed = true;
        }
    }
    if (changed && k->ops && k->ops->state)
        k->ops->state(k->ctx);
}

static int fsm_of(int row, int col)
{
    if (row == KBD_POS_SYM_R && col == KBD_POS_SYM_C)
        return KBD_FSM_SYM;
    if (row == KBD_POS_SHIFT_R && col == KBD_POS_SHIFT_C)
        return KBD_FSM_SHIFT;
    if (row == KBD_POS_FN_R && col == KBD_POS_FN_C)
        return KBD_FSM_FN;
    return -1;
}

/* Sym needs Shift and Fn off (a locked Shift = Caps Lock does not count);
 * Shift and Fn need Sym off.  Pressing a modifier whose layer is already on
 * is always allowed (tap to cancel / lock). */
static bool fsm_can_activate(const kbd_core_t *k, int id)
{
    const kbd_fsm_t *sh = &k->fsm[KBD_FSM_SHIFT];
    if (k->fsm[id].layer)
        return true;
    if (id == KBD_FSM_SYM)
        return !(sh->layer && !st_locked(sh->st)) && !k->fsm[KBD_FSM_FN].layer;
    return !k->fsm[KBD_FSM_SYM].layer;
}

static bool ordinary_keys_down(const kbd_core_t *k)
{
    for (int r = 0; r < KBD_ROWS; r++)
        for (int c = 0; c < KBD_COLS; c++)
            if (k->key[r][c].down && !k->key[r][c].modifier)
                return true;
    return false;
}

static void repeat_stop(kbd_core_t *k)
{
    if (k->rep_row >= 0) {
        k->rep_row = k->rep_col = -1;
        timer_set(k, KBD_TIMER_REPEAT, -1);
    }
}

/* ---- key handlers ---------------------------------------------------------------- */
static void modifier_fsm_key(kbd_core_t *k, int id, bool pressed)
{
    kbd_fsm_t *f = &k->fsm[id];
    if (!pressed && f->st == S_ONESHOT) {
        /* tapped again while one-shot was pending: cancel it */
        fsm_event(f, E_OTHER_RELEASE);
        fsm_sync_timer(k, id);
        return;
    }
    if (pressed && !fsm_can_activate(k, id))
        return;
    fsm_event(f, pressed ? E_PRESS : E_RELEASE);
    fsm_sync_timer(k, id);
}

static void ordinary_key(kbd_core_t *k, int row, int col, bool pressed)
{
    kbd_keyrec_t *r = &k->key[row][col];
    if (pressed) {
        int layer = k->fsm[KBD_FSM_SYM].layer ? KBD_LAYER_SYM
                  : k->fsm[KBD_FSM_FN].layer ? KBD_LAYER_FN : KBD_LAYER_BASE;
        u8 mods = kbd_core_mods(k);
        u32 ch = 0;
        u16 code = kbd_translate(layer, keymaps[layer][row][col], mods, &ch);
        r->ev.code = code;
        r->ev.action = CZ_KEY_PRESSED;
        r->ev.mods = mods;
        r->ev.ch = code ? ch : 0;
        for (int i = 0; i < KBD_NFSM; i++)
            fsm_event(&k->fsm[i], E_OTHER_PRESS);
        repeat_stop(k);
        if (code) {
            emit(k, &r->ev);
            if (k->repeat_delay_ms > 0 && k->repeat_rate_ms > 0) {
                k->rep_row = row;
                k->rep_col = col;
                timer_set(k, KBD_TIMER_REPEAT, k->repeat_delay_ms);
            }
        }
    } else {
        if (k->rep_row == row && k->rep_col == col)
            repeat_stop(k);
        if (r->ev.code) {
            cz_key_event_t ev = r->ev;
            ev.action = CZ_KEY_RELEASED;
            ev.ch = 0;
            emit(k, &ev);
        }
        if (!ordinary_keys_down(k)) {
            /* ends ONE-SHOT, and the 300 ms window once a key used it */
            for (int i = 0; i < KBD_NFSM; i++) {
                u8 before = k->fsm[i].st;
                if (before != S_ONESHOT && before != S_WAIT)
                    continue;
                fsm_event(&k->fsm[i], E_OTHER_RELEASE);
                if (k->fsm[i].st != before)
                    fsm_sync_timer(k, i);
            }
        }
    }
}

void kbd_core_matrix(kbd_core_t *k, int row, int col, bool pressed)
{
    if (row < 0 || row >= KBD_ROWS || col < 0 || col >= KBD_COLS)
        return;
    kbd_keyrec_t *r = &k->key[row][col];
    if (r->down == pressed)
        return;                                  /* duplicate / spurious release */
    r->down = pressed;

    int id = fsm_of(row, col);
    u16 base = keymaps[KBD_LAYER_BASE][row][col];
    if (id >= 0 || base == CZ_KEY_LEFTCTRL || base == CZ_KEY_LEFTALT) {
        r->modifier = true;
        if (id >= 0)
            modifier_fsm_key(k, id, pressed);
        else if (base == CZ_KEY_LEFTCTRL)
            k->ctrl = pressed;
        else
            k->alt = pressed;
        /* the modifier key itself is reported too (ch 0, mods = new state) */
        r->ev.code = base;
        r->ev.action = pressed ? CZ_KEY_PRESSED : CZ_KEY_RELEASED;
        r->ev.mods = kbd_core_mods(k);
        r->ev.ch = 0;
        emit(k, &r->ev);
    } else {
        r->modifier = false;
        ordinary_key(k, row, col, pressed);
    }
    report(k);
}

void kbd_core_timeout(kbd_core_t *k, int id)
{
    if (id == KBD_TIMER_REPEAT) {
        if (k->rep_row < 0)
            return;
        kbd_keyrec_t *r = &k->key[k->rep_row][k->rep_col];
        if (!r->down || !r->ev.code) {
            repeat_stop(k);
            return;
        }
        cz_key_event_t ev = r->ev;
        ev.action = CZ_KEY_REPEAT;
        emit(k, &ev);
        timer_set(k, KBD_TIMER_REPEAT, k->repeat_rate_ms > 0 ? k->repeat_rate_ms : 60);
        return;
    }
    if (id < 0 || id >= KBD_NFSM)
        return;
    if (st_timed(k->fsm[id].st)) {
        fsm_event(&k->fsm[id], E_TIMEOUT);
        if (st_timed(k->fsm[id].st))
            fsm_sync_timer(k, id);
    }
    report(k);
}

void kbd_core_reset(kbd_core_t *k)
{
    repeat_stop(k);
    for (int r = 0; r < KBD_ROWS; r++) {
        for (int c = 0; c < KBD_COLS; c++) {
            kbd_keyrec_t *rec = &k->key[r][c];
            if (rec->down && rec->ev.code) {
                cz_key_event_t ev = rec->ev;
                ev.action = CZ_KEY_RELEASED;
                ev.ch = 0;
                ev.mods = 0;
                emit(k, &ev);
            }
            rec->down = false;
            rec->modifier = false;
            rec->ev.code = 0;
        }
    }
    for (int i = 0; i < KBD_NFSM; i++) {
        bool timed = st_timed(k->fsm[i].st);
        k->fsm[i].st = S_IDLE;
        k->fsm[i].layer = false;
        k->fsm[i].used = false;
        if (timed)
            timer_set(k, i, -1);
    }
    k->ctrl = k->alt = false;
    report(k);
}

void kbd_core_set_repeat(kbd_core_t *k, int delay_ms, int rate_ms)
{
    k->repeat_delay_ms = delay_ms;
    k->repeat_rate_ms = rate_ms;
}

void kbd_core_init(kbd_core_t *k, const kbd_core_ops_t *ops, void *ctx)
{
    for (size_t i = 0; i < sizeof(*k); i++)
        ((u8 *)k)[i] = 0;
    k->ops = ops;
    k->ctx = ctx;
    k->rep_row = k->rep_col = -1;
    k->repeat_delay_ms = 400;
    k->repeat_rate_ms = 60;
    /* leds_reported = KBD_LED_OFF (0): the glue initialises the LEDs to off */
}
