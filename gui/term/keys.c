/* Key event -> terminal byte sequence (xterm conventions). Portable. */
#include <cz/term_vt.h>
#include <string.h>

/* Unshifted ASCII for key codes, used when an event carries no ch (e.g. the
 * input layer reports Ctrl+<key> without a character). */
static char code_ascii(u16 code)
{
    static const char row1[] = "qwertyuiop";      /* 16..25 */
    static const char row2[] = "asdfghjkl";       /* 30..38 */
    static const char row3[] = "zxcvbnm";         /* 44..50 */
    if (code >= CZ_KEY_1 && code <= CZ_KEY_9)
        return (char)('1' + code - CZ_KEY_1);
    if (code == CZ_KEY_0)
        return '0';
    if (code >= CZ_KEY_Q && code <= CZ_KEY_P)
        return row1[code - CZ_KEY_Q];
    if (code >= CZ_KEY_A && code <= CZ_KEY_L)
        return row2[code - CZ_KEY_A];
    if (code >= CZ_KEY_Z && code <= CZ_KEY_M)
        return row3[code - CZ_KEY_Z];
    switch (code) {
    case CZ_KEY_MINUS: return '-';
    case CZ_KEY_EQUAL: return '=';
    case CZ_KEY_LEFTBRACE: return '[';
    case CZ_KEY_RIGHTBRACE: return ']';
    case CZ_KEY_SEMICOLON: return ';';
    case CZ_KEY_APOSTROPHE: return '\'';
    case CZ_KEY_GRAVE: return '`';
    case CZ_KEY_BACKSLASH: return '\\';
    case CZ_KEY_COMMA: return ',';
    case CZ_KEY_DOT: return '.';
    case CZ_KEY_SLASH: return '/';
    case CZ_KEY_SPACE: return ' ';
    case CZ_KEY_KPASTERISK: return '*';
    case CZ_KEY_KPMINUS: return '-';
    case CZ_KEY_KPPLUS: return '+';
    case CZ_KEY_KPDOT: return '.';
    case CZ_KEY_KP0: return '0';
    case CZ_KEY_KP1: return '1';
    case CZ_KEY_KP2: return '2';
    case CZ_KEY_KP3: return '3';
    case CZ_KEY_KP4: return '4';
    case CZ_KEY_KP5: return '5';
    case CZ_KEY_KP6: return '6';
    case CZ_KEY_KP7: return '7';
    case CZ_KEY_KP8: return '8';
    case CZ_KEY_KP9: return '9';
    default: return 0;
    }
}

/* Ctrl + character -> C0 control code, -1 if none */
static int ctrl_code(u32 c)
{
    if (c >= 'a' && c <= 'z')
        return (int)(c - 'a' + 1);
    if (c >= 'A' && c <= 'Z')
        return (int)(c - 'A' + 1);
    switch (c) {
    case '@': case ' ': case '2': case '`': return 0x00;
    case '[': case '3': case '{': return 0x1b;
    case '\\': case '4': case '|': return 0x1c;
    case ']': case '5': case '}': return 0x1d;
    case '^': case '6': case '~': return 0x1e;
    case '_': case '7': case '-': case '/': return 0x1f;
    case '8': case '?': return 0x7f;
    default: return -1;
    }
}

static int utf8_put(char *o, u32 c)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | (c >> 6)); o[1] = (char)(0x80 | (c & 0x3f)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | (c >> 12)); o[1] = (char)(0x80 | ((c >> 6) & 0x3f));
        o[2] = (char)(0x80 | (c & 0x3f)); return 3;
    }
    if (c > 0x10FFFF)
        return 0;
    o[0] = (char)(0xF0 | (c >> 18)); o[1] = (char)(0x80 | ((c >> 12) & 0x3f));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3f)); o[3] = (char)(0x80 | (c & 0x3f)); return 4;
}

static int put_str(char *out, const char *s)
{
    int n = (int)strlen(s);
    memcpy(out, s, n);
    return n;
}

/* xterm modifier parameter: 1 + shift + 2*alt + 4*ctrl (Fn/Sym are layer keys) */
static int mod_param(u8 mods)
{
    return 1 + ((mods & CZ_MOD_SHIFT) ? 1 : 0) + ((mods & CZ_MOD_ALT) ? 2 : 0) +
           ((mods & CZ_MOD_CTRL) ? 4 : 0);
}

/* CSI/SS3 final-letter keys: arrows, Home, End, F1-F4 */
static int letter_key(char *out, char final, u8 mods, bool ss3)
{
    int m = mod_param(mods);
    char *o = out;
    *o++ = 0x1b;
    if (m > 1) {
        *o++ = '[';
        *o++ = '1';
        *o++ = ';';
        *o++ = (char)('0' + m);
    } else {
        *o++ = ss3 ? 'O' : '[';
    }
    *o++ = final;
    return (int)(o - out);
}

/* CSI n ~ keys */
static int tilde_key(char *out, int num, u8 mods)
{
    int m = mod_param(mods);
    char *o = out;
    *o++ = 0x1b;
    *o++ = '[';
    if (num >= 10)
        *o++ = (char)('0' + num / 10);
    *o++ = (char)('0' + num % 10);
    if (m > 1) {
        *o++ = ';';
        *o++ = (char)('0' + m);
    }
    *o++ = '~';
    return (int)(o - out);
}

int cz_term_key_to_bytes_ex(const cz_key_event_t *ev, char out[8], u32 flags)
{
    if (!ev || ev->action == CZ_KEY_RELEASED)
        return 0;
    u8 mods = ev->mods;
    bool app = flags & CZ_TERM_KEY_APP_CURSOR;
    bool alt = mods & CZ_MOD_ALT, ctrl = mods & CZ_MOD_CTRL, shift = mods & CZ_MOD_SHIFT;

    switch (ev->code) {
    case CZ_KEY_UP:    return letter_key(out, 'A', mods, app);
    case CZ_KEY_DOWN:  return letter_key(out, 'B', mods, app);
    case CZ_KEY_RIGHT: return letter_key(out, 'C', mods, app);
    case CZ_KEY_LEFT:  return letter_key(out, 'D', mods, app);
    case CZ_KEY_HOME:  return letter_key(out, 'H', mods, app);
    case CZ_KEY_END:   return letter_key(out, 'F', mods, app);
    case CZ_KEY_F1:    return letter_key(out, 'P', mods, true);
    case CZ_KEY_F2:    return letter_key(out, 'Q', mods, true);
    case CZ_KEY_F3:    return letter_key(out, 'R', mods, true);
    case CZ_KEY_F4:    return letter_key(out, 'S', mods, true);
    case CZ_KEY_INSERT:   return tilde_key(out, 2, mods);
    case CZ_KEY_DELETE:   return tilde_key(out, 3, mods);
    case CZ_KEY_PAGEUP:   return tilde_key(out, 5, mods);
    case CZ_KEY_PAGEDOWN: return tilde_key(out, 6, mods);
    case CZ_KEY_F5:  return tilde_key(out, 15, mods);
    case CZ_KEY_F6:  return tilde_key(out, 17, mods);
    case CZ_KEY_F7:  return tilde_key(out, 18, mods);
    case CZ_KEY_F8:  return tilde_key(out, 19, mods);
    case CZ_KEY_F9:  return tilde_key(out, 20, mods);
    case CZ_KEY_F10: return tilde_key(out, 21, mods);
    case CZ_KEY_F11: return tilde_key(out, 23, mods);
    case CZ_KEY_F12: return tilde_key(out, 24, mods);
    case CZ_KEY_ENTER: {
        int n = 0;
        if (alt)
            out[n++] = 0x1b;
        out[n++] = '\r';
        return n;
    }
    case CZ_KEY_BACKSPACE: {
        int n = 0;
        if (alt)
            out[n++] = 0x1b;
        out[n++] = ctrl ? 0x08 : 0x7f;
        return n;
    }
    case CZ_KEY_TAB:
        if (shift)
            return put_str(out, "\x1b[Z");
        if (alt) {
            out[0] = 0x1b;
            out[1] = '\t';
            return 2;
        }
        out[0] = '\t';
        return 1;
    case CZ_KEY_ESC: {
        int n = 0;
        if (alt)
            out[n++] = 0x1b;
        out[n++] = 0x1b;
        return n;
    }
    default:
        break;
    }

    u32 c = ev->ch;
    if (!c || c == 0x7f || c < 0x20) {
        if (c && c < 0x20) {                    /* layer produced a control char */
            int n = 0;
            if (alt)
                out[n++] = 0x1b;
            out[n++] = (char)c;
            return n;
        }
        c = (u32)code_ascii(ev->code);
        if (!c)
            return 0;                           /* modifier / media / layer keys */
        if (shift && c >= 'a' && c <= 'z')
            c -= 32;
    }
    int n = 0;
    if (alt)
        out[n++] = 0x1b;
    if (ctrl) {
        int cc = ctrl_code(c);
        if (cc < 0) {
            /* Ctrl with a non-mappable char: try the unshifted key */
            char k = code_ascii(ev->code);
            cc = k ? ctrl_code((u32)k) : -1;
        }
        if (cc >= 0) {
            out[n++] = (char)cc;
            return n;
        }
    }
    n += utf8_put(out + n, c);
    return n;
}

int cz_term_key_to_bytes(const cz_key_event_t *ev, char out[8])
{
    return cz_term_key_to_bytes_ex(ev, out, 0);
}
