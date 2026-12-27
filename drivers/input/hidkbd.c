/* Portable core for external (USB HID) keyboards: see hidkbd.h.
 *
 * The usage -> key code table follows the HID Usage Tables (keyboard page
 * 0x07, consumer page 0x0C) and the Linux key numbering of cz/keys.h. */
#include "hidkbd.h"
#include "kbd_core.h"

#define MOD_FIRST 0xE0u      /* LeftControl .. RightGUI = 0xE0 .. 0xE7 */

/* keyboard page 0x00..0x67 -> key code (0 = none) */
static const u8 page7[0x68] = {
    [0x04] = CZ_KEY_A, [0x05] = CZ_KEY_B, [0x06] = CZ_KEY_C, [0x07] = CZ_KEY_D, [0x08] = CZ_KEY_E,
    [0x09] = CZ_KEY_F, [0x0A] = CZ_KEY_G, [0x0B] = CZ_KEY_H, [0x0C] = CZ_KEY_I, [0x0D] = CZ_KEY_J,
    [0x0E] = CZ_KEY_K, [0x0F] = CZ_KEY_L, [0x10] = CZ_KEY_M, [0x11] = CZ_KEY_N, [0x12] = CZ_KEY_O,
    [0x13] = CZ_KEY_P, [0x14] = CZ_KEY_Q, [0x15] = CZ_KEY_R, [0x16] = CZ_KEY_S, [0x17] = CZ_KEY_T,
    [0x18] = CZ_KEY_U, [0x19] = CZ_KEY_V, [0x1A] = CZ_KEY_W, [0x1B] = CZ_KEY_X, [0x1C] = CZ_KEY_Y,
    [0x1D] = CZ_KEY_Z,
    [0x1E] = CZ_KEY_1, [0x1F] = CZ_KEY_2, [0x20] = CZ_KEY_3, [0x21] = CZ_KEY_4, [0x22] = CZ_KEY_5,
    [0x23] = CZ_KEY_6, [0x24] = CZ_KEY_7, [0x25] = CZ_KEY_8, [0x26] = CZ_KEY_9, [0x27] = CZ_KEY_0,
    [0x28] = CZ_KEY_ENTER, [0x29] = CZ_KEY_ESC, [0x2A] = CZ_KEY_BACKSPACE, [0x2B] = CZ_KEY_TAB,
    [0x2C] = CZ_KEY_SPACE, [0x2D] = CZ_KEY_MINUS, [0x2E] = CZ_KEY_EQUAL, [0x2F] = CZ_KEY_LEFTBRACE,
    [0x30] = CZ_KEY_RIGHTBRACE, [0x31] = CZ_KEY_BACKSLASH,
    [0x32] = CZ_KEY_BACKSLASH,          /* non-US # ~ (the JIS ] } key) */
    [0x33] = CZ_KEY_SEMICOLON, [0x34] = CZ_KEY_APOSTROPHE, [0x35] = CZ_KEY_GRAVE, [0x36] = CZ_KEY_COMMA,
    [0x37] = CZ_KEY_DOT, [0x38] = CZ_KEY_SLASH, [0x39] = CZ_KEY_CAPSLOCK,
    [0x3A] = CZ_KEY_F1, [0x3B] = CZ_KEY_F2, [0x3C] = CZ_KEY_F3, [0x3D] = CZ_KEY_F4, [0x3E] = CZ_KEY_F5,
    [0x3F] = CZ_KEY_F6, [0x40] = CZ_KEY_F7, [0x41] = CZ_KEY_F8, [0x42] = CZ_KEY_F9, [0x43] = CZ_KEY_F10,
    [0x44] = CZ_KEY_F11, [0x45] = CZ_KEY_F12,
    [0x46] = CZ_KEY_SYSRQ, [0x47] = CZ_KEY_SCROLLLOCK, [0x48] = CZ_KEY_PAUSE, [0x49] = CZ_KEY_INSERT,
    [0x4A] = CZ_KEY_HOME, [0x4B] = CZ_KEY_PAGEUP, [0x4C] = CZ_KEY_DELETE, [0x4D] = CZ_KEY_END,
    [0x4E] = CZ_KEY_PAGEDOWN, [0x4F] = CZ_KEY_RIGHT, [0x50] = CZ_KEY_LEFT, [0x51] = CZ_KEY_DOWN,
    [0x52] = CZ_KEY_UP, [0x53] = CZ_KEY_NUMLOCK,
    [0x54] = CZ_KEY_KPSLASH, [0x55] = CZ_KEY_KPASTERISK, [0x56] = CZ_KEY_KPMINUS, [0x57] = CZ_KEY_KPPLUS,
    [0x58] = CZ_KEY_KPENTER, [0x59] = CZ_KEY_KP1, [0x5A] = CZ_KEY_KP2, [0x5B] = CZ_KEY_KP3,
    [0x5C] = CZ_KEY_KP4, [0x5D] = CZ_KEY_KP5, [0x5E] = CZ_KEY_KP6, [0x5F] = CZ_KEY_KP7, [0x60] = CZ_KEY_KP8,
    [0x61] = CZ_KEY_KP9, [0x62] = CZ_KEY_KP0, [0x63] = CZ_KEY_KPDOT, [0x64] = CZ_KEY_102ND,
    [0x65] = CZ_KEY_MENU,               /* Application (as the emulator's host keyboard) */
    [0x67] = CZ_KEY_KPEQUAL,
};

static const u16 mod_code[8] = {
    CZ_KEY_LEFTCTRL, CZ_KEY_LEFTSHIFT, CZ_KEY_LEFTALT, CZ_KEY_LEFTMETA,
    CZ_KEY_RIGHTCTRL, CZ_KEY_RIGHTSHIFT, CZ_KEY_RIGHTALT, CZ_KEY_RIGHTMETA,
};

u16 hidkbd_usage_code(u32 usage)
{
    u32 page = usage >> 16, id = usage & 0xFFFFu;
    if (page == HIDKBD_PAGE_KEYBOARD) {
        if (id < sizeof(page7))
            return page7[id];
        if (id >= MOD_FIRST && id <= MOD_FIRST + 7)
            return mod_code[id - MOD_FIRST];
        switch (id) {
        case 0x75: return CZ_KEY_HELP;
        case 0x7F: return CZ_KEY_MUTE;
        case 0x80: return CZ_KEY_VOLUMEUP;
        case 0x81: return CZ_KEY_VOLUMEDOWN;
        case 0x85: return CZ_KEY_KPCOMMA;
        case 0x87: return CZ_KEY_RO;                 /* International1: ろ \ _ */
        case 0x88: return CZ_KEY_KATAKANAHIRAGANA;   /* International2 */
        case 0x89: return CZ_KEY_YEN;                /* International3: ¥ | */
        case 0x8A: return CZ_KEY_HENKAN;             /* International4 */
        case 0x8B: return CZ_KEY_MUHENKAN;           /* International5 */
        case 0x8C: return CZ_KEY_KPJPCOMMA;          /* International6 */
        case 0x92: return CZ_KEY_KATAKANA;           /* LANG3 */
        case 0x93: return CZ_KEY_HIRAGANA;           /* LANG4 */
        case 0x94: return CZ_KEY_ZENKAKUHANKAKU;     /* LANG5 */
        default: return 0;
        }
    }
    if (page == HIDKBD_PAGE_CONSUMER) {
        switch (id) {
        case 0x6F: return CZ_KEY_BRIGHTNESSUP;
        case 0x70: return CZ_KEY_BRIGHTNESSDOWN;
        case 0xB0:                                    /* Play */
        case 0xB1:                                    /* Pause */
        case 0xCD: return CZ_KEY_PLAYPAUSE;
        case 0xB5: return CZ_KEY_NEXTSONG;
        case 0xB6: return CZ_KEY_PREVIOUSSONG;
        case 0xB7: return CZ_KEY_STOPCD;
        case 0xE2: return CZ_KEY_MUTE;
        case 0xE9: return CZ_KEY_VOLUMEUP;
        case 0xEA: return CZ_KEY_VOLUMEDOWN;
        default: return 0;
        }
    }
    return 0;
}

bool hidkbd_usage_is_jis(u32 usage)
{
    if (usage >> 16 != HIDKBD_PAGE_KEYBOARD)
        return false;
    u32 id = usage & 0xFFFFu;
    return id >= 0x87 && id <= 0x8B;
}

/* ---- characters --------------------------------------------------------------- */
/* Japanese (JIS, 106/109 keys): the keys whose symbols differ from US */
static const struct {
    u16 code;
    char lo, hi;            /* hi 0: nothing with Shift */
} jp_keys[] = {
    { CZ_KEY_2, '2', '"' },          { CZ_KEY_6, '6', '&' },          { CZ_KEY_7, '7', '\'' },
    { CZ_KEY_8, '8', '(' },          { CZ_KEY_9, '9', ')' },          { CZ_KEY_0, '0', 0 },
    { CZ_KEY_MINUS, '-', '=' },      { CZ_KEY_EQUAL, '^', '~' },      { CZ_KEY_YEN, '\\', '|' },
    { CZ_KEY_LEFTBRACE, '@', '`' },  { CZ_KEY_RIGHTBRACE, '[', '{' }, { CZ_KEY_SEMICOLON, ';', '+' },
    { CZ_KEY_APOSTROPHE, ':', '*' }, { CZ_KEY_BACKSLASH, ']', '}' },  { CZ_KEY_RO, '\\', '_' },
    { CZ_KEY_GRAVE, 0, 0 },          /* 半角/全角 */
};

u32 hidkbd_char(int layout, u16 code, bool shift, bool caps)
{
    if (layout == HIDKBD_LAYOUT_JP) {
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(jp_keys); i++)
            if (jp_keys[i].code == code)
                return (u32)(u8)(shift ? jp_keys[i].hi : jp_keys[i].lo);
    }
    switch (code) {
    case CZ_KEY_102ND:
    case CZ_KEY_YEN: return shift ? '|' : '\\';
    case CZ_KEY_RO:  return shift ? '_' : '\\';
    default:         return kbd_us_char(code, shift, caps);
    }
}

/* keypad keys: as the main keys (Num Lock on: digits; off: navigation) */
static u16 keypad(u16 code, bool num, u32 *ch)
{
    static const struct { u16 kp, digit, nav; } pad[] = {
        { CZ_KEY_KP1, CZ_KEY_1, CZ_KEY_END },    { CZ_KEY_KP2, CZ_KEY_2, CZ_KEY_DOWN },
        { CZ_KEY_KP3, CZ_KEY_3, CZ_KEY_PAGEDOWN },{ CZ_KEY_KP4, CZ_KEY_4, CZ_KEY_LEFT },
        { CZ_KEY_KP5, CZ_KEY_5, CZ_KEY_KP5 },    { CZ_KEY_KP6, CZ_KEY_6, CZ_KEY_RIGHT },
        { CZ_KEY_KP7, CZ_KEY_7, CZ_KEY_HOME },   { CZ_KEY_KP8, CZ_KEY_8, CZ_KEY_UP },
        { CZ_KEY_KP9, CZ_KEY_9, CZ_KEY_PAGEUP }, { CZ_KEY_KP0, CZ_KEY_0, CZ_KEY_INSERT },
        { CZ_KEY_KPDOT, CZ_KEY_DOT, CZ_KEY_DELETE },
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(pad); i++) {
        if (pad[i].kp != code)
            continue;
        if (!num) {
            *ch = 0;
            return pad[i].nav;
        }
        *ch = kbd_us_char(pad[i].digit, false, false);
        return pad[i].digit;
    }
    switch (code) {
    case CZ_KEY_KPSLASH:    *ch = '/'; return CZ_KEY_SLASH;
    case CZ_KEY_KPASTERISK: *ch = '*'; return CZ_KEY_KPASTERISK;
    case CZ_KEY_KPMINUS:    *ch = '-'; return CZ_KEY_MINUS;
    case CZ_KEY_KPPLUS:     *ch = '+'; return CZ_KEY_KPPLUS;
    case CZ_KEY_KPENTER:    *ch = '\r'; return CZ_KEY_ENTER;
    case CZ_KEY_KPEQUAL:    *ch = '='; return CZ_KEY_EQUAL;
    case CZ_KEY_KPCOMMA:
    case CZ_KEY_KPJPCOMMA:  *ch = ','; return CZ_KEY_COMMA;
    default:                return 0;
    }
}

/* ---- state ---------------------------------------------------------------------- */
static void emit(hidkbd_t *k, cz_key_event_t ev)
{
    ev.src = CZ_KEY_SRC_EXT;
    if (k->ops && k->ops->emit)
        k->ops->emit(k->ctx, &ev);
}

static void timer_set(hidkbd_t *k, int id, int ms)
{
    if (k->ops && k->ops->timer)
        k->ops->timer(k->ctx, id, ms);
}

static void repeat_stop(hidkbd_t *k)
{
    if (k->rep >= 0)
        timer_set(k, HIDKBD_TIMER_REPEAT, -1);
    k->rep = -1;
}

u8 hidkbd_mods(const hidkbd_t *k)
{
    u8 m = 0;
    if (k->modc[0] || k->modc[4])
        m |= CZ_MOD_CTRL;
    if (k->modc[1] || k->modc[5])
        m |= CZ_MOD_SHIFT;
    if (k->modc[2] || k->modc[6])
        m |= CZ_MOD_ALT;
    if (k->modc[3] || k->modc[7])
        m |= CZ_MOD_FN;
    if (k->locks & HIDKBD_LED_CAPS)
        m |= CZ_MOD_CAPS;
    return m;
}

u8 hidkbd_leds(const hidkbd_t *k) { return k->locks; }

static hidkbd_key_t *find(hidkbd_t *k, u32 usage)
{
    for (int i = 0; i < HIDKBD_MAX_DOWN; i++)
        if (k->down[i].count && k->down[i].usage == usage)
            return &k->down[i];
    return NULL;
}

static void modifier(hidkbd_t *k, int i, bool pressed)
{
    if (pressed) {
        if (k->modc[i] == 255 || k->modc[i]++)
            return;
    } else {
        if (!k->modc[i] || --k->modc[i])
            return;
    }
    cz_key_event_t ev = {
        .code = mod_code[i],
        .action = pressed ? CZ_KEY_PRESSED : CZ_KEY_RELEASED,
        .mods = hidkbd_mods(k),
    };
    emit(k, ev);
}

static void set_locks(hidkbd_t *k, u8 locks)
{
    if (locks == k->locks)
        return;
    k->locks = locks;
    if (k->ops && k->ops->leds)
        k->ops->leds(k->ctx, locks);
}

void hidkbd_usage(hidkbd_t *k, u32 usage, bool pressed)
{
    u16 code = hidkbd_usage_code(usage);
    if (!code)
        return;
    k->events++;
    u32 id = usage & 0xFFFFu;
    if (usage >> 16 == HIDKBD_PAGE_KEYBOARD && id >= MOD_FIRST && id <= MOD_FIRST + 7) {
        modifier(k, (int)(id - MOD_FIRST), pressed);
        return;
    }
    hidkbd_key_t *d = find(k, usage);
    if (!pressed) {
        if (!d || --d->count)
            return;
        int idx = (int)(d - k->down);
        if (k->rep == idx)
            repeat_stop(k);
        cz_key_event_t ev = d->ev;
        ev.action = CZ_KEY_RELEASED;
        ev.ch = 0;
        d->usage = 0;
        emit(k, ev);
        return;
    }
    if (d) {                                    /* the same key on another keyboard */
        if (d->count < 255)
            d->count++;
        return;
    }
    for (int i = 0; i < HIDKBD_MAX_DOWN && !d; i++)
        if (!k->down[i].count)
            d = &k->down[i];
    if (!d)
        return;                                 /* too many keys held: ignore this one */

    u8 locks = k->locks;
    bool lock = true;
    if (code == CZ_KEY_CAPSLOCK)
        locks ^= HIDKBD_LED_CAPS;
    else if (code == CZ_KEY_NUMLOCK)
        locks ^= HIDKBD_LED_NUM;
    else if (code == CZ_KEY_SCROLLLOCK)
        locks ^= HIDKBD_LED_SCROLL;
    else
        lock = false;
    set_locks(k, locks);

    u8 mods = hidkbd_mods(k);
    u32 ch = 0;
    u16 kp = keypad(code, (k->locks & HIDKBD_LED_NUM) != 0, &ch);
    if (kp) {
        code = kp;
    } else if (!lock) {
        if (k->layout == HIDKBD_LAYOUT_JP && code == CZ_KEY_GRAVE)
            code = CZ_KEY_ZENKAKUHANKAKU;
        ch = hidkbd_char(k->layout, code, (mods & CZ_MOD_SHIFT) != 0, (mods & CZ_MOD_CAPS) != 0);
    }
    if (mods & CZ_MOD_FN)
        ch = 0;                                 /* Windows key combinations do not type */
    if (code == CZ_KEY_ESC)
        ch = 0x1b;                              /* also with Fn: as the built-in Esc */
    d->usage = usage;
    d->count = 1;
    d->repeats = !lock;
    d->ev = (cz_key_event_t){ .code = code, .action = CZ_KEY_PRESSED, .mods = mods, .ch = ch };
    emit(k, d->ev);
    repeat_stop(k);
    if (d->repeats && k->repeat_delay_ms > 0 && k->repeat_rate_ms > 0) {
        k->rep = (int)(d - k->down);
        timer_set(k, HIDKBD_TIMER_REPEAT, k->repeat_delay_ms);
    }
}

void hidkbd_timeout(hidkbd_t *k, int id)
{
    if (id != HIDKBD_TIMER_REPEAT || k->rep < 0)
        return;
    hidkbd_key_t *d = &k->down[k->rep];
    if (!d->count) {
        k->rep = -1;
        return;
    }
    cz_key_event_t ev = d->ev;
    ev.action = CZ_KEY_REPEAT;
    emit(k, ev);
    timer_set(k, HIDKBD_TIMER_REPEAT, k->repeat_rate_ms > 0 ? k->repeat_rate_ms : 60);
}

void hidkbd_reset(hidkbd_t *k)
{
    repeat_stop(k);
    for (int i = 0; i < HIDKBD_MAX_DOWN; i++) {
        hidkbd_key_t *d = &k->down[i];
        if (!d->count)
            continue;
        cz_key_event_t ev = d->ev;
        ev.action = CZ_KEY_RELEASED;
        ev.ch = 0;
        ev.mods = 0;
        d->count = 0;
        d->usage = 0;
        emit(k, ev);
    }
    for (int i = 0; i < 8; i++) {
        if (!k->modc[i])
            continue;
        k->modc[i] = 0;
        emit(k, (cz_key_event_t){ .code = mod_code[i], .action = CZ_KEY_RELEASED, .mods = hidkbd_mods(k) });
    }
}

void hidkbd_set_layout(hidkbd_t *k, int layout) { k->layout = layout; }

void hidkbd_set_repeat(hidkbd_t *k, int delay_ms, int rate_ms)
{
    k->repeat_delay_ms = delay_ms;
    k->repeat_rate_ms = rate_ms;
}

void hidkbd_init(hidkbd_t *k, const hidkbd_ops_t *ops, void *ctx)
{
    for (size_t i = 0; i < sizeof(*k); i++)
        ((u8 *)k)[i] = 0;
    k->ops = ops;
    k->ctx = ctx;
    k->rep = -1;
    k->locks = HIDKBD_LED_NUM;
    k->repeat_delay_ms = 400;
    k->repeat_rate_ms = 60;
}
