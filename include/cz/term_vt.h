/* VT100/xterm terminal emulator core + on-screen terminal extensions
 * (owner: gui/term).
 *
 * Two layers:
 *   cz_vt_*   portable emulator core: UTF-8 decoder, ESC/CSI/OSC parser, cell
 *             grid, scroll regions, alt screen, scrollback.  No kernel/gfx
 *             dependencies (host unit tests in tests/host/term/).
 *   cz_term_* the on-screen widget declared in <cz/tty.h> (renders a cz_vt_t
 *             with cz_font_6x8); the extra functions below complement it.
 */
#pragma once
#include <cz/types.h>
#include <cz/keys.h>
#include <cz/tty.h>

/* ======================= emulator core ===================================== */
typedef struct cz_vt cz_vt_t;

/* Cell attributes */
enum {
    CZ_VT_A_BOLD      = 1 << 0,
    CZ_VT_A_DIM       = 1 << 1,
    CZ_VT_A_UNDERLINE = 1 << 2,
    CZ_VT_A_REVERSE   = 1 << 3,
    CZ_VT_A_INVISIBLE = 1 << 4,
    CZ_VT_A_STRIKE    = 1 << 5,
    CZ_VT_A_ITALIC    = 1 << 6,   /* stored, not rendered */
    CZ_VT_A_BLINK     = 1 << 7,   /* stored, not rendered */
    CZ_VT_A_WIDE      = 1 << 8,   /* left half of a double width character */
    CZ_VT_A_WIDE_CONT = 1 << 9,   /* right half (cp = 0) */
    CZ_VT_A_WRAP      = 1 << 10,  /* last column: the text goes on in the next row (autowrap) */
};

typedef struct {
    u32 cp   : 21;    /* Unicode code point, 0 = blank */
    u32 attr : 11;    /* CZ_VT_A_* */
    u16 fg, bg;       /* RGB565, already resolved (bold -> bright for colours 0-7) */
} cz_vt_cell_t;

/* Terminal modes (cz_vt_modes) */
enum {
    CZ_VT_M_APP_CURSOR   = 1 << 0,   /* DECCKM: arrows send ESC O x */
    CZ_VT_M_APP_KEYPAD   = 1 << 1,   /* DECKPAM */
    CZ_VT_M_AUTOWRAP     = 1 << 2,   /* DECAWM */
    CZ_VT_M_CURSOR_VIS   = 1 << 3,   /* DECTCEM */
    CZ_VT_M_ORIGIN       = 1 << 4,   /* DECOM */
    CZ_VT_M_ALTSCREEN    = 1 << 5,   /* 47/1047/1049 active */
    CZ_VT_M_BRACKET_PASTE= 1 << 6,   /* 2004 */
    CZ_VT_M_REVERSE      = 1 << 7,   /* DECSCNM */
    CZ_VT_M_INSERT       = 1 << 8,   /* IRM */
    CZ_VT_M_NEWLINE      = 1 << 9,   /* LNM: LF also does CR */
    CZ_VT_M_SYNC         = 1 << 10,  /* 2026 synchronized output in progress */
    CZ_VT_M_CURSOR_BLINK = 1 << 11,  /* att610 (?12) */
};

/* Cursor shapes (DECSCUSR) */
enum { CZ_VT_CURSOR_BLOCK = 0, CZ_VT_CURSOR_UNDERLINE = 1, CZ_VT_CURSOR_BAR = 2 };

/* Bytes the terminal sends back to the host (DA, DSR/CPR, DECRQM...). */
typedef void (*cz_vt_reply_fn)(void *ctx, const char *data, size_t n);

/* scrollback_lines: lines kept above the main screen (0 = none). */
cz_vt_t *cz_vt_create(int cols, int rows, int scrollback_lines);
void cz_vt_destroy(cz_vt_t *vt);
/* Change the grid size.  The main screen and the scrollback keep their text:
 * wrapped lines are joined and broken again at the new width.  The alternate
 * screen is cut or padded (its program repaints it). */
int  cz_vt_resize(cz_vt_t *vt, int cols, int rows);
void cz_vt_feed(cz_vt_t *vt, const void *data, size_t n);
void cz_vt_set_reply(cz_vt_t *vt, cz_vt_reply_fn fn, void *ctx);
void cz_vt_reset(cz_vt_t *vt);                         /* RIS */
void cz_vt_set_colors(cz_vt_t *vt, u16 fg, u16 bg);    /* default fg/bg (before content) */
void cz_vt_get_colors(cz_vt_t *vt, u16 *fg, u16 *bg);
void cz_vt_size(cz_vt_t *vt, int *cols, int *rows);
/* Row of the active screen (0..rows-1). */
const cz_vt_cell_t *cz_vt_row(cz_vt_t *vt, int row);
/* Row as seen when scrolled back by `offset` lines (0 = live screen). */
const cz_vt_cell_t *cz_vt_view_row(cz_vt_t *vt, int offset, int row);
int  cz_vt_scrollback_count(cz_vt_t *vt);              /* lines available above */
void cz_vt_clear_scrollback(cz_vt_t *vt);
void cz_vt_cursor(cz_vt_t *vt, int *col, int *row);
int  cz_vt_cursor_style(cz_vt_t *vt);                  /* CZ_VT_CURSOR_* */
u32  cz_vt_modes(cz_vt_t *vt);                         /* CZ_VT_M_* */
const char *cz_vt_title(cz_vt_t *vt);                  /* OSC 0/2 window title */
/* Counters: bumped when the screen content / bell changes. */
u32  cz_vt_generation(cz_vt_t *vt);
u32  cz_vt_bell_count(cz_vt_t *vt);
/* Lines pushed into scrollback since creation (to keep a scrolled view stable). */
u32  cz_vt_scrolled_lines(cz_vt_t *vt);
/* xterm 256 colour palette entry as RGB565. */
u16  cz_vt_palette(int index);
/* Copy row text (UTF-8, trailing blanks trimmed) - for tests and copy/paste. */
size_t cz_vt_row_text(cz_vt_t *vt, int row, char *out, size_t outlen);
/* Column width of a code point: 0 (combining), 1, or 2 (East Asian wide / emoji). */
int  cz_vt_wcwidth(u32 cp);

/* ---- selecting text (gui/term/select.c) ----
 * Lines are numbered since the terminal was created: cz_vt_line_first is the
 * oldest one still in the scrollback, cz_vt_line_last the bottom of the screen
 * (alternate screen: no scrollback). */
typedef struct { int line, col; } cz_vt_pos_t;
enum { CZ_VT_SEL_CHAR = 0, CZ_VT_SEL_WORD, CZ_VT_SEL_LINE };
int  cz_vt_line_first(cz_vt_t *vt);
int  cz_vt_line_last(cz_vt_t *vt);
const cz_vt_cell_t *cz_vt_line(cz_vt_t *vt, int line);     /* NULL when it is gone */
int  cz_vt_line_end(cz_vt_t *vt, int line);                /* column of its last character */
int  cz_vt_pos_cmp(cz_vt_pos_t a, cz_vt_pos_t b);
cz_vt_pos_t cz_vt_pos_clamp(cz_vt_t *vt, cz_vt_pos_t p);   /* onto the text, left half of a wide character */
cz_vt_pos_t cz_vt_word_next(cz_vt_t *vt, cz_vt_pos_t p, int dir);  /* start of the next / previous word */
/* What a selection between a and b covers (first and last cell): words and
 * lines are followed over wrapped rows. */
void cz_vt_sel_range(cz_vt_t *vt, cz_vt_pos_t a, cz_vt_pos_t b, int unit, cz_vt_pos_t *from, cz_vt_pos_t *to);
/* Its text (UTF-8, malloc'd, NUL terminated): wrapped rows are joined, blanks
 * at line ends and empty rows at the end dropped, '\n' between lines.  NULL: no memory. */
char *cz_vt_copy_text(cz_vt_t *vt, cz_vt_pos_t from, cz_vt_pos_t to, size_t *len);
/* OSC 52 writes (ESC ] 52 ; c ; BASE64 BEL): called with the decoded bytes.
 * Without a callback (the default) they are ignored.  Reads ("?") never get
 * an answer. */
typedef void (*cz_vt_clip_fn)(void *ctx, const char *data, size_t n);
void cz_vt_set_clip(cz_vt_t *vt, cz_vt_clip_fn fn, void *ctx);

/* ======================= key -> bytes ====================================== */
enum {
    CZ_TERM_KEY_APP_CURSOR = 1 << 0,   /* DECCKM set: ESC O A instead of ESC [ A */
};
/* Like cz_term_key_to_bytes() with explicit terminal modes. Returns byte count
 * (0 = key produces nothing).                                               */
int  cz_term_key_to_bytes_ex(const cz_key_event_t *ev, char out[8], u32 flags);

/* ======================= on-screen terminal extensions ===================== */
/* Where DA/CPR/... replies go.  Default: into the cz_term_tty() input queue. */
void cz_term_set_reply_cb(cz_term_t *t, cz_vt_reply_fn fn, void *ctx);
cz_vt_t *cz_term_vt(cz_term_t *t);
/* Handle a UI key event.  On the main screen scrollback navigation is
 * consumed locally (returns 0): Shift+Up/Down = 1 line, PgUp/PgDn = 1 page,
 * while scrolled back plain Up/Down scroll and Esc/q return to live; on the
 * alternate screen (vim, less, htop...) every key goes to the host.
 * Otherwise the key is converted using the terminal's current modes (a key
 * that produces bytes also returns to the live screen).
 * Returns the number of bytes in out to send to the host.                   */
int  cz_term_handle_key(cz_term_t *t, const cz_key_event_t *ev, char out[8]);
#ifdef CZ_IME_SKK
#include <cz/ime_skk.h>
#define CZ_TERM_TEXT_CAP CZ_IME_CAP
cz_term_t *cz_term_create_text(int x, int y, int w, int h);
int cz_term_text_key(cz_term_t *t, const cz_key_event_t *ev, char out[CZ_TERM_TEXT_CAP]);
#else
#define CZ_TERM_TEXT_CAP 8
#define cz_term_create_text cz_term_create
#define cz_term_text_key cz_term_handle_key
#endif
/* Scroll the view: +n = n lines back into history, -n = towards live,
 * CZ_TERM_SCROLL_LIVE = back to the live screen. */
#define CZ_TERM_SCROLL_LIVE (-0x7fffffff)
void cz_term_scroll_view(cz_term_t *t, int lines);
int  cz_term_view_offset(cz_term_t *t);
/* Inactive terminals never touch the screen (app in background / dialog shown).
 * Activating forces a full redraw. Default: active. */
void cz_term_set_active(cz_term_t *t, bool active);
void cz_term_invalidate(cz_term_t *t);            /* full redraw on next render */
/* Another pixel area (a resized desktop window, cz_ui_set_reflow): the grid
 * follows with the same font, the text is wrapped again.  Call it from the
 * app's thread, then render.  1: other columns or rows (tell the remote
 * host), 0: the same grid, -CZ_ENOMEM / -CZ_EINVAL: nothing changed. */
int  cz_term_resize(cz_term_t *t, int x, int y, int w, int h);
/* Rate limited render (immediately if idle, else from a timer within ~30 ms). */
void cz_term_request_render(cz_term_t *t);
/* Cursor blinking: enable + toggle phase (call from a ~500 ms UI tick). */
void cz_term_set_cursor_blink(cz_term_t *t, bool on);
void cz_term_blink_tick(cz_term_t *t);
/* Paste text into the input queue (bracketed if the host enabled 2004), any
 * length.  Control characters except Tab and line ends are dropped (ESC could
 * end the bracketed paste); a line end is sent as Enter (CR). */
void cz_term_paste(cz_term_t *t, const char *text, size_t n);
/* The bytes a paste sends.  out: n + 12 bytes.  Returns their number. */
size_t cz_term_paste_encode(const char *text, size_t n, bool bracketed, char *out);

/* ---- copy mode, clipboard, mouse (gui/term/copy.c) ----
 * cz_term_handle_key() runs them: Ctrl+Shift+C or Fn+Y starts the copy mode
 * (or copies what the mouse selected), Ctrl+Shift+V or Fn+V pastes the
 * clipboard; docs/modules/term.md lists the keys.  It may show a dialog
 * (pasting several lines), so call it from the app's thread. */
bool cz_term_copy_mode(cz_term_t *t);
void cz_term_paste_clipboard(cz_term_t *t);
/* Where pasted text (and arrow keys made from the wheel) go.  Default: into
 * the cz_term_tty() input queue. */
void cz_term_set_input_cb(cz_term_t *t, cz_vt_reply_fn fn, void *ctx);
/* A mouse event (the fields of cz_ui_pointer_t; x, y in screen pixels): drag
 * selects and copies, double / triple click takes a word / line, the middle
 * button pastes, the wheel scrolls. */
void cz_term_pointer(cz_term_t *t, int x, int y, u8 buttons, u8 pressed, u8 released, u8 clicks, int wheel);

/* tty input side (what cz_term_tty()->read returns) */
void cz_term_input(cz_term_t *t, const void *data, size_t n);
/* Close the tty: pending/next reads return -CZ_ECLOSED, writes are dropped. */
void cz_term_tty_close(cz_term_t *t);
/* Output post-processing for cz_term_tty()->write: convert "\n" to "\r\n"
 * (like a pty with ONLCR). Default on. */
void cz_term_set_onlcr(cz_term_t *t, bool on);
