/* SDL keycodes -> CardputerOS key codes (Linux input codes, include/cz/keys.h)
 * and the emulator skin -> TCA8418 matrix positions (docs/HARDWARE.md).
 * Pure functions: unit tested in tests/host/emu. */
#include "keymap.h"

#include <SDL2/SDL_keycode.h>
#include "cz/keys.h"

static const char row_q[] = "qwertyuiop", row_a[] = "asdfghjkl", row_z[] = "zxcvbnm";

int czb_sdl_to_cz(int32_t k)
{
    if (k >= 'a' && k <= 'z') {
        for (int i = 0; row_q[i]; i++)
            if (row_q[i] == k)
                return CZ_KEY_Q + i;
        for (int i = 0; row_a[i]; i++)
            if (row_a[i] == k)
                return CZ_KEY_A + i;
        for (int i = 0; row_z[i]; i++)
            if (row_z[i] == k)
                return CZ_KEY_Z + i;
    }
    if (k >= '1' && k <= '9')
        return CZ_KEY_1 + (k - '1');
    switch (k) {
    case '0': return CZ_KEY_0;
    case '-': return CZ_KEY_MINUS;
    case '=': return CZ_KEY_EQUAL;
    case '[': return CZ_KEY_LEFTBRACE;
    case ']': return CZ_KEY_RIGHTBRACE;
    case ';': return CZ_KEY_SEMICOLON;
    case '\'': return CZ_KEY_APOSTROPHE;
    case '`': return CZ_KEY_GRAVE;
    case '\\': return CZ_KEY_BACKSLASH;
    case ',': return CZ_KEY_COMMA;
    case '.': return CZ_KEY_DOT;
    case '/': return CZ_KEY_SLASH;
    case ' ': return CZ_KEY_SPACE;
    case SDLK_RETURN: case SDLK_KP_ENTER: return CZ_KEY_ENTER;
    case SDLK_BACKSPACE: return CZ_KEY_BACKSPACE;
    case SDLK_TAB: return CZ_KEY_TAB;
    case SDLK_ESCAPE: return CZ_KEY_ESC;
    case SDLK_DELETE: return CZ_KEY_DELETE;
    case SDLK_INSERT: return CZ_KEY_INSERT;
    case SDLK_HOME: return CZ_KEY_HOME;
    case SDLK_END: return CZ_KEY_END;
    case SDLK_PAGEUP: return CZ_KEY_PAGEUP;
    case SDLK_PAGEDOWN: return CZ_KEY_PAGEDOWN;
    case SDLK_UP: return CZ_KEY_UP;
    case SDLK_DOWN: return CZ_KEY_DOWN;
    case SDLK_LEFT: return CZ_KEY_LEFT;
    case SDLK_RIGHT: return CZ_KEY_RIGHT;
    case SDLK_F1: return CZ_KEY_F1;
    case SDLK_F2: return CZ_KEY_F2;
    case SDLK_F3: return CZ_KEY_F3;
    case SDLK_F4: return CZ_KEY_F4;
    case SDLK_F5: return CZ_KEY_F5;
    case SDLK_F6: return CZ_KEY_F6;
    case SDLK_F7: return CZ_KEY_F7;
    case SDLK_F8: return CZ_KEY_F8;
    case SDLK_F9: return CZ_KEY_F9;
    case SDLK_F10: return CZ_KEY_F10;
    case SDLK_F11: return CZ_KEY_F11;
    case SDLK_F12: return CZ_KEY_F12;
    case SDLK_LSHIFT: return CZ_KEY_LEFTSHIFT;
    case SDLK_RSHIFT: return CZ_KEY_RIGHTSHIFT;
    case SDLK_LCTRL: case SDLK_RCTRL: return CZ_KEY_LEFTCTRL;
    case SDLK_LALT: case SDLK_RALT: return CZ_KEY_LEFTALT;
    case SDLK_CAPSLOCK: return CZ_KEY_CAPSLOCK;
    case SDLK_KP_0: return CZ_KEY_0;
    case SDLK_KP_1: case SDLK_KP_2: case SDLK_KP_3: case SDLK_KP_4: case SDLK_KP_5:
    case SDLK_KP_6: case SDLK_KP_7: case SDLK_KP_8: case SDLK_KP_9:
        return CZ_KEY_1 + (int)(k - SDLK_KP_1);
    case SDLK_KP_PERIOD: return CZ_KEY_DOT;
    case SDLK_KP_MINUS: return CZ_KEY_MINUS;
    case SDLK_KP_PLUS: return CZ_KEY_KPPLUS;
    case SDLK_KP_MULTIPLY: return CZ_KEY_KPASTERISK;
    case SDLK_KP_DIVIDE: return CZ_KEY_SLASH;
    case SDLK_AUDIOPLAY: return CZ_KEY_PLAYPAUSE;
    case SDLK_AUDIONEXT: return CZ_KEY_NEXTSONG;
    case SDLK_AUDIOPREV: return CZ_KEY_PREVIOUSSONG;
    case SDLK_AUDIOMUTE: case SDLK_MUTE: return CZ_KEY_MUTE;
    case SDLK_VOLUMEUP: return CZ_KEY_VOLUMEUP;
    case SDLK_VOLUMEDOWN: return CZ_KEY_VOLUMEDOWN;
    /* SDLK_POWER is not mapped: the power button reaches the guest only as a
     * czpv_power.power_btn_count increment (never also as CZ_KEY_POWER). */
    case SDLK_MENU: case SDLK_APPLICATION: return CZ_KEY_MENU;
    default: return 0;
    }
}

int czb_is_modifier(int code)
{
    return code == CZ_KEY_LEFTSHIFT || code == CZ_KEY_RIGHTSHIFT || code == CZ_KEY_LEFTCTRL ||
           code == CZ_KEY_LEFTALT || code == CZ_KEY_CAPSLOCK;
}

/* US layout character of a key (used for ctrl/alt combos, skin "key" mode
 * and as fallback when SDL sends no TEXTINPUT). */
uint32_t czb_us_char(int code, int shift)
{
    static const struct { uint8_t code; char lo, hi; } t[] = {
        {CZ_KEY_1, '1', '!'}, {CZ_KEY_2, '2', '@'}, {CZ_KEY_3, '3', '#'}, {CZ_KEY_4, '4', '$'},
        {CZ_KEY_5, '5', '%'}, {CZ_KEY_6, '6', '^'}, {CZ_KEY_7, '7', '&'}, {CZ_KEY_8, '8', '*'},
        {CZ_KEY_9, '9', '('}, {CZ_KEY_0, '0', ')'}, {CZ_KEY_MINUS, '-', '_'}, {CZ_KEY_EQUAL, '=', '+'},
        {CZ_KEY_LEFTBRACE, '[', '{'}, {CZ_KEY_RIGHTBRACE, ']', '}'}, {CZ_KEY_SEMICOLON, ';', ':'},
        {CZ_KEY_APOSTROPHE, '\'', '"'}, {CZ_KEY_GRAVE, '`', '~'}, {CZ_KEY_BACKSLASH, '\\', '|'},
        {CZ_KEY_COMMA, ',', '<'}, {CZ_KEY_DOT, '.', '>'}, {CZ_KEY_SLASH, '/', '?'},
        {CZ_KEY_SPACE, ' ', ' '}, {CZ_KEY_KPASTERISK, '*', '*'}, {CZ_KEY_KPPLUS, '+', '+'},
    };
    for (int i = 0; row_q[i]; i++)
        if (code == CZ_KEY_Q + i)
            return (uint32_t)(shift ? row_q[i] - 32 : row_q[i]);
    for (int i = 0; row_a[i]; i++)
        if (code == CZ_KEY_A + i)
            return (uint32_t)(shift ? row_a[i] - 32 : row_a[i]);
    for (int i = 0; row_z[i]; i++)
        if (code == CZ_KEY_Z + i)
            return (uint32_t)(shift ? row_z[i] - 32 : row_z[i]);
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (t[i].code == code)
            return (uint32_t)(shift ? t[i].hi : t[i].lo);
    switch (code) {
    case CZ_KEY_ENTER: return 13;
    case CZ_KEY_BACKSPACE: return 8;
    case CZ_KEY_TAB: return 9;
    case CZ_KEY_ESC: return 27;
    default: return 0;
    }
}

int czb_is_letter(int code)
{
    return (code >= CZ_KEY_Q && code <= CZ_KEY_P) || (code >= CZ_KEY_A && code <= CZ_KEY_L) ||
           (code >= CZ_KEY_Z && code <= CZ_KEY_M);
}

/* Emulator skin key (SDL keycode the emulator injects) -> TCA8418 matrix. */
int czb_skin_matrix(int32_t k, int *row, int *col)
{
    static const char digits[] = "234567890";
    if (k == '1') {
        *row = 4;
        *col = 4;
        return 1;
    }
    for (int i = 0; digits[i]; i++)
        if (digits[i] == k) {
            *row = 0;
            *col = i;
            return 1;
        }
    for (int i = 0; row_q[i]; i++)
        if (row_q[i] == k) {
            *row = 1;
            *col = i;
            return 1;
        }
    for (int i = 0; row_a[i]; i++)
        if (row_a[i] == k) {
            *row = 2;
            *col = i;
            return 1;
        }
    for (int i = 0; row_z[i]; i++)
        if (row_z[i] == k) {
            *row = 3;
            *col = i + 2;
            return 1;
        }
    switch (k) {
    case SDLK_BACKSPACE: *row = 0; *col = 9; return 1;
    case SDLK_RETURN: *row = 2; *col = 9; return 1;
    case ' ': *row = 3; *col = 9; return 1;
    case SDLK_ESCAPE: *row = 4; *col = 0; return 1;   /* side button ESC */
    case SDLK_TAB: *row = 4; *col = 9; return 1;      /* side button NEXT */
    default: return 0;
    }
}

/* Fn layer (linux,keymap2 of the overlay) for skin "key" mode. */
int czb_fn_layer(int code)
{
    static const uint16_t t[][2] = {
        {CZ_KEY_1, CZ_KEY_F1}, {CZ_KEY_2, CZ_KEY_F2}, {CZ_KEY_3, CZ_KEY_F3}, {CZ_KEY_4, CZ_KEY_F4},
        {CZ_KEY_5, CZ_KEY_F5}, {CZ_KEY_6, CZ_KEY_F6}, {CZ_KEY_7, CZ_KEY_F7}, {CZ_KEY_8, CZ_KEY_F8},
        {CZ_KEY_9, CZ_KEY_F9}, {CZ_KEY_0, CZ_KEY_F10}, {CZ_KEY_BACKSPACE, CZ_KEY_DELETE},
        {CZ_KEY_Q, CZ_KEY_PLAYPAUSE}, {CZ_KEY_W, CZ_KEY_PREVIOUSSONG}, {CZ_KEY_E, CZ_KEY_NEXTSONG},
        {CZ_KEY_U, CZ_KEY_BRIGHTNESSDOWN}, {CZ_KEY_I, CZ_KEY_BRIGHTNESSUP}, {CZ_KEY_O, CZ_KEY_F11},
        {CZ_KEY_P, CZ_KEY_F12}, {CZ_KEY_A, CZ_KEY_MUTE}, {CZ_KEY_S, CZ_KEY_VOLUMEDOWN},
        {CZ_KEY_D, CZ_KEY_VOLUMEUP}, {CZ_KEY_F, CZ_KEY_UP}, {CZ_KEY_H, CZ_KEY_HELP},
        {CZ_KEY_J, CZ_KEY_SYSRQ}, {CZ_KEY_K, CZ_KEY_HOME}, {CZ_KEY_L, CZ_KEY_PAGEUP},
        {CZ_KEY_Z, CZ_KEY_LEFT}, {CZ_KEY_X, CZ_KEY_DOWN}, {CZ_KEY_C, CZ_KEY_RIGHT},
        {CZ_KEY_B, CZ_KEY_INSERT}, {CZ_KEY_N, CZ_KEY_END}, {CZ_KEY_M, CZ_KEY_PAGEDOWN},
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (t[i][0] == code)
            return t[i][1];
    return code;
}

/* Decode the first UTF-8 code point of s; returns bytes consumed (0 at end). */
int czb_utf8_decode(const char *s, uint32_t *cp)
{
    const unsigned char *u = (const unsigned char *)s;
    if (!u[0])
        return 0;
    if (u[0] < 0x80) {
        *cp = u[0];
        return 1;
    }
    int n = (u[0] & 0xe0) == 0xc0 ? 2 : (u[0] & 0xf0) == 0xe0 ? 3 : (u[0] & 0xf8) == 0xf0 ? 4 : 1;
    uint32_t c = n == 2 ? u[0] & 0x1fu : n == 3 ? u[0] & 0x0fu : u[0] & 0x07u;
    for (int i = 1; i < n; i++) {
        if ((u[i] & 0xc0) != 0x80) {
            *cp = 0xfffd;
            return i;
        }
        c = c << 6 | (u[i] & 0x3fu);
    }
    *cp = n == 1 ? 0xfffd : c;
    return n;
}
