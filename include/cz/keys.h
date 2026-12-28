/* Key codes and key events.
 * Key codes use the Linux input-event-codes numbering so the keymaps in the
 * Cardputer Zero device tree (cardputerzero-v5-overlay.dts) can be reused
 * verbatim.  ch is the Unicode code point the key produces after applying the
 * Shift/Caps/Sym/Fn layers (0 for non-printing keys).                       */
#pragma once
#include <cz/types.h>

enum {
    CZ_KEY_RESERVED = 0, CZ_KEY_ESC = 1,
    CZ_KEY_1 = 2, CZ_KEY_2, CZ_KEY_3, CZ_KEY_4, CZ_KEY_5, CZ_KEY_6, CZ_KEY_7, CZ_KEY_8, CZ_KEY_9, CZ_KEY_0,
    CZ_KEY_MINUS = 12, CZ_KEY_EQUAL = 13, CZ_KEY_BACKSPACE = 14, CZ_KEY_TAB = 15,
    CZ_KEY_Q = 16, CZ_KEY_W, CZ_KEY_E, CZ_KEY_R, CZ_KEY_T, CZ_KEY_Y, CZ_KEY_U, CZ_KEY_I, CZ_KEY_O, CZ_KEY_P,
    CZ_KEY_LEFTBRACE = 26, CZ_KEY_RIGHTBRACE = 27, CZ_KEY_ENTER = 28, CZ_KEY_LEFTCTRL = 29,
    CZ_KEY_A = 30, CZ_KEY_S, CZ_KEY_D, CZ_KEY_F, CZ_KEY_G, CZ_KEY_H, CZ_KEY_J, CZ_KEY_K, CZ_KEY_L,
    CZ_KEY_SEMICOLON = 39, CZ_KEY_APOSTROPHE = 40, CZ_KEY_GRAVE = 41, CZ_KEY_LEFTSHIFT = 42,
    CZ_KEY_BACKSLASH = 43,
    CZ_KEY_Z = 44, CZ_KEY_X, CZ_KEY_C, CZ_KEY_V, CZ_KEY_B, CZ_KEY_N, CZ_KEY_M,
    CZ_KEY_COMMA = 51, CZ_KEY_DOT = 52, CZ_KEY_SLASH = 53, CZ_KEY_RIGHTSHIFT = 54,
    CZ_KEY_KPASTERISK = 55, CZ_KEY_LEFTALT = 56, CZ_KEY_SPACE = 57, CZ_KEY_CAPSLOCK = 58,
    CZ_KEY_F1 = 59, CZ_KEY_F2, CZ_KEY_F3, CZ_KEY_F4, CZ_KEY_F5, CZ_KEY_F6, CZ_KEY_F7, CZ_KEY_F8,
    CZ_KEY_F9, CZ_KEY_F10,
    CZ_KEY_NUMLOCK = 69, CZ_KEY_SCROLLLOCK = 70,
    CZ_KEY_KP7 = 71, CZ_KEY_KP8, CZ_KEY_KP9, CZ_KEY_KPMINUS, CZ_KEY_KP4, CZ_KEY_KP5, CZ_KEY_KP6,
    CZ_KEY_KPPLUS, CZ_KEY_KP1, CZ_KEY_KP2, CZ_KEY_KP3, CZ_KEY_KP0, CZ_KEY_KPDOT = 83,
    CZ_KEY_ZENKAKUHANKAKU = 85, CZ_KEY_102ND = 86, CZ_KEY_F11 = 87, CZ_KEY_F12 = 88,
    CZ_KEY_RO = 89, CZ_KEY_KATAKANA = 90, CZ_KEY_HIRAGANA = 91, CZ_KEY_HENKAN = 92,
    CZ_KEY_KATAKANAHIRAGANA = 93, CZ_KEY_MUHENKAN = 94,
    /* full-size keyboards (USB, docs/modules/input.md "External keyboards") */
    CZ_KEY_KPJPCOMMA = 95, CZ_KEY_KPENTER = 96, CZ_KEY_RIGHTCTRL = 97, CZ_KEY_KPSLASH = 98,
    CZ_KEY_RIGHTALT = 100, CZ_KEY_PAUSE = 119, CZ_KEY_KPCOMMA = 121, CZ_KEY_YEN = 124,
    CZ_KEY_LEFTMETA = 125, CZ_KEY_RIGHTMETA = 126, CZ_KEY_COMPOSE = 127, CZ_KEY_STOPCD = 166,
    CZ_KEY_KPEQUAL = 117,
    CZ_KEY_HOME = 102, CZ_KEY_UP = 103, CZ_KEY_PAGEUP = 104, CZ_KEY_LEFT = 105, CZ_KEY_RIGHT = 106,
    CZ_KEY_END = 107, CZ_KEY_DOWN = 108, CZ_KEY_PAGEDOWN = 109, CZ_KEY_INSERT = 110,
    CZ_KEY_DELETE = 111, CZ_KEY_MUTE = 113, CZ_KEY_VOLUMEDOWN = 114, CZ_KEY_VOLUMEUP = 115,
    CZ_KEY_POWER = 116, CZ_KEY_HELP = 138, CZ_KEY_SYSRQ = 99, CZ_KEY_MENU = 139,
    CZ_KEY_NEXTSONG = 163, CZ_KEY_PLAYPAUSE = 164, CZ_KEY_PREVIOUSSONG = 165,
    CZ_KEY_BRIGHTNESSDOWN = 224, CZ_KEY_BRIGHTNESSUP = 225,
    CZ_KEY_SYM = 0x17f,   /* "KEY_CD" in dts: Sym layer key */
    CZ_KEY_FN  = 0x185,   /* "KEY_DVD" in dts: Fn layer key */
    CZ_KEY_MAX = 0x1ff,
};

enum {
    CZ_MOD_SHIFT = 1 << 0,
    CZ_MOD_CTRL  = 1 << 1,
    CZ_MOD_ALT   = 1 << 2,
    CZ_MOD_FN    = 1 << 3,
    CZ_MOD_SYM   = 1 << 4,
    CZ_MOD_CAPS  = 1 << 5,
};

enum { CZ_KEY_RELEASED = 0, CZ_KEY_PRESSED = 1, CZ_KEY_REPEAT = 2 };

/* Where a key event came from (cz_key_event_t.src). */
enum {
    CZ_KEY_SRC_BUILTIN = 0,   /* the Cardputer's keyboard, the emulator, scripts */
    CZ_KEY_SRC_EXT     = 1,   /* an external full-size keyboard (USB HID): it has real
                                 arrows and a Home key, so the UI leaves F/Z/X/C letters
                                 and gives Home to the app (gui/ui/ui.c)            */
};

typedef struct {
    u16 code;      /* CZ_KEY_* */
    u8  action;    /* CZ_KEY_PRESSED / RELEASED / REPEAT */
    u8  mods;      /* CZ_MOD_* active when the key was pressed */
    u32 ch;        /* Unicode char produced (0 if none). Ctrl+A gives ch='a' with CZ_MOD_CTRL. */
    u8  src;       /* CZ_KEY_SRC_* (0 when not set) */
} cz_key_event_t;

/* What the built-in keyboard reports (drivers/input, docs/modules/input.md):
 *  - Letters, digits, space: US key codes; ch = the character after Shift /
 *    Caps Lock (Caps Lock = CZ_MOD_CAPS, letters only).
 *  - Sym layer symbols: code = the US key that types the symbol ('!' ->
 *    CZ_KEY_1, '_' -> CZ_KEY_MINUS, '?' -> CZ_KEY_SLASH...), ch = the symbol,
 *    mods has CZ_MOD_SYM (not CZ_MOD_SHIFT).  Use ch for text, code for keys.
 *  - Enter / Tab / Backspace / Esc: ch = '\r', '\t', '\b', 0x1b (same as the
 *    emulator's host keyboard).  Arrows, F-keys, Delete, Home/End, media,
 *    volume, brightness: ch = 0.  Fn-layer keys carry CZ_MOD_FN.
 *  - Ctrl+letter: ch = the letter (not a control code) with CZ_MOD_CTRL.
 *  - The modifier keys themselves (LEFTSHIFT, SYM, FN, LEFTCTRL, LEFTALT) send
 *    press/release events with ch = 0: ignore them with cz_key_is_modifier().
 *  - Held keys send CZ_KEY_REPEAT (settings input.repeat_delay_ms/_rate_ms).
 * External keyboards (USB) follow the same rules with src = CZ_KEY_SRC_EXT:
 * symbols come from the layout (input.ext_layout) and Shift, so code is the
 * key that was pressed; the Windows / Command keys (CZ_KEY_LEFTMETA /
 * RIGHTMETA) are Fn (CZ_MOD_FN), and the UI takes one tapped alone as HOME. */
static inline bool cz_key_is_modifier(u16 code)
{
    return code == CZ_KEY_LEFTSHIFT || code == CZ_KEY_RIGHTSHIFT || code == CZ_KEY_LEFTCTRL ||
           code == CZ_KEY_LEFTALT || code == CZ_KEY_CAPSLOCK || code == CZ_KEY_SYM || code == CZ_KEY_FN ||
           code == CZ_KEY_RIGHTCTRL || code == CZ_KEY_RIGHTALT || code == CZ_KEY_LEFTMETA ||
           code == CZ_KEY_RIGHTMETA || code == CZ_KEY_NUMLOCK || code == CZ_KEY_SCROLLLOCK;
}
