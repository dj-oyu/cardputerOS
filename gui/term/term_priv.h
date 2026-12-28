/* Internals of the on-screen terminal, shared by term.c and copy.c. */
#pragma once
#include <cz/term_vt.h>
#include <cz/kernel.h>
#include <cz/gfx.h>
#ifdef CZ_IME_SKK
#include <cz/ime_skk.h>
#endif

#define INBUF_SIZE         2048
#define REPLY_MAX          256

enum {
    SH_UNDERLINE = 1 << 0,
    SH_STRIKE    = 1 << 1,
    SH_WIDE      = 1 << 2,
    SH_WIDE_CONT = 1 << 3,
    SH_CUR_UL    = 1 << 4,
    SH_CUR_BAR   = 1 << 5,
    SH_BOLD      = 1 << 6,
    SH_VALID     = 1 << 7,
};

typedef struct {
    u32 cp;
    u16 fg, bg;
    u16 flags;
} shadow_t;

typedef struct {
    cz_tty_t   tty;
    cz_term_t *term;
    u8         buf[INBUF_SIZE];
    u32        head, tail;
    cz_waitq_t wq;
    bool       closed;
    u8        *paste;             /* a paste (and what was typed after it) the reader has not taken yet */
    size_t     plen, ppos;
} term_tty_t;

struct cz_term {
#ifdef CZ_IME_SKK
    cz_ime_t *ime;
#endif
    cz_vt_t *vt;
    const cz_font_t *font;
    int x, y, w, h;
    int ox, oy;
    int cols, rows, fw, fh;
    int lvx, lvy;                 /* first cell the LCD shows of a grid larger than it */
    shadow_t *shadow;
    bool full;
    bool active;
    int  view;
    u32  view_anchor;
    bool blink, blink_on;
    bool onlcr;
    bool rendering;
    bool render_again;            /* a render was requested while rendering */
    bool fake_bold;               /* setting term.bold: double-strike bold text */
    /* render thread */
    cz_thread_t *thr;
    cz_sem_t sem;
    volatile bool quit;
    /* tty + replies */
    term_tty_t tty;
    cz_vt_reply_fn reply_fn;
    void *reply_ctx;
    char reply[REPLY_MAX];
    int  reply_len;
    /* pasted text and arrow keys from the wheel: NULL = the tty */
    cz_vt_reply_fn input_fn;
    void *input_ctx;
    /* copy mode and the selection (copy.c) */
    bool copy_mode;               /* the keyboard moves copy_cur */
    bool sel;                     /* text between sel_a and copy_cur is selected */
    bool drag;                    /* the left button is held */
    bool sel_caret;               /* begun with Shift + arrow: sel_a and copy_cur are places between characters */
    bool sel_alt;                 /* made on the alternate screen */
    int  sel_unit;                /* CZ_VT_SEL_* */
    cz_vt_pos_t copy_cur, sel_a;
    u64  click_ms;                /* triple click */
    int  click_n;
};

/* Apply the output since the last call to a view that stays on its text. */
void term_sync_view(cz_term_t *t);
/* What copy.c draws over the text. */
typedef struct {
    bool cursor, sel, hint;
    cz_vt_pos_t cur, from, to;
    int  hint_row;
    char hint_text[128];
} term_overlay_t;
void term_overlay(cz_term_t *t, term_overlay_t *o);
/* A key for the copy mode / clipboard: true = consumed. */
bool term_copy_key(cz_term_t *t, const cz_key_event_t *ev);
void term_sel_clear(cz_term_t *t);
void term_clip_init(cz_term_t *t);        /* OSC 52, if the settings allow it */

