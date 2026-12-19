/* Decoded terminal keys returned by cz_tty_getkey() (owner: services/shell).
 * Plain bytes (0x00-0xff) are returned as-is, with two normalisations:
 *   Enter (CR, LF or CR LF)   -> '\r'
 *   Backspace (0x7f or 0x08)  -> 0x7f (CZ_TTY_KEY_BACKSPACE)
 * ANSI/VT escape sequences (ESC [ A, ESC O H, ESC [ 3 ~, ESC [ 1;5C ...)
 * are decoded into the codes below.  A lone ESC becomes CZ_TTY_KEY_ESC.
 * This header has no dependencies so portable code / host tests can use it. */
#pragma once

enum {
    CZ_TTY_KEY_ENTER      = '\r',
    CZ_TTY_KEY_TAB        = '\t',
    CZ_TTY_KEY_BACKSPACE  = 0x7f,
    CZ_TTY_KEY_UP         = 0x100,
    CZ_TTY_KEY_DOWN,
    CZ_TTY_KEY_RIGHT,
    CZ_TTY_KEY_LEFT,
    CZ_TTY_KEY_HOME,
    CZ_TTY_KEY_END,
    CZ_TTY_KEY_INSERT,
    CZ_TTY_KEY_DELETE,
    CZ_TTY_KEY_PGUP,
    CZ_TTY_KEY_PGDN,
    CZ_TTY_KEY_WORD_LEFT,     /* Ctrl+Left, Alt+b  */
    CZ_TTY_KEY_WORD_RIGHT,    /* Ctrl+Right, Alt+f */
    CZ_TTY_KEY_WORD_RUBOUT,   /* Alt+Backspace     */
    CZ_TTY_KEY_ESC,
    CZ_TTY_KEY_F1,            /* F1..F12 are consecutive */
    CZ_TTY_KEY_F12 = CZ_TTY_KEY_F1 + 11,
};

/* Ctrl+<letter> byte: CZ_TTY_CTRL('c') == 0x03 */
#define CZ_TTY_CTRL(ch) ((ch) & 0x1f)
