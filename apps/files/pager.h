/* Text of any size, one screen at a time (portable: tests/host/files).
 *
 * A position is a byte offset where a display line starts.  Going forward
 * wraps from there.  Going back looks for the newline before it (at most
 * PG_BACK bytes away) and wraps from that one.  So any place in the file is
 * reached at once, and nothing has to be wrapped from the start.
 *
 * Only line numbers need the text before a place.  pg_scan counts newlines and
 * notes the count every `step` bytes; step doubles when the table is full, so
 * the table stays at PG_IX entries for any size.  (owner: apps/files)       */
#pragma once
#include <cz/types.h>

#define PG_WIN    (128 * 1024)      /* text in memory; > PG_LINE                */
#define PG_LINE   0xFFF0            /* bytes in a display line, at most         */
#define PG_BACK   (32 * 1024)       /* how far back a line start is looked for  */
#define PG_CHUNK  (64 * 1024)       /* one step of pg_scan                      */
#define PG_IX     4096

typedef struct pager {
    /* n bytes at off: how many were read (less only at the end), or -CZ_E* */
    ssize_t (*read)(struct pager *p, u64 off, void *buf, size_t n);
    void  *ctx;
    u64    size;                    /* shrinks when a read ends early           */
    int    err;                     /* first read error; nothing is read until it is cleared */
    /* Line width.  An ASCII character takes adv of it, another one what width()
     * says (NULL: adv too); in pixels, wide characters wrap where they end. */
    int    cols, adv;
    int  (*width)(struct pager *p, const char *ch, size_t n);
    u8    *win;
    u64    win_off;
    size_t win_len;
    /* newlines in [0, k * step) */
    u64   *ix;
    int    nix;
    u64    step, scan_off, scan_nl;
    bool   end_nl;                  /* the counted text ends with a newline     */
    u8    *sbuf;
    u64    memo_off, memo_nl;       /* the last answer of pg_line               */
    bool   memo;
} pager_t;

int  pg_init(pager_t *p, u64 size, int cols);       /* adv = 1; 0 or -CZ_ENOMEM */
void pg_free(pager_t *p);
void pg_reset(pager_t *p, u64 size);                /* the file changed: forget everything read */
/* Makes [off, off + n) readable, as far as the file goes. */
const u8 *pg_at(pager_t *p, u64 off, size_t n, size_t *avail);

/* The display line at off: its text ends at *end, the next line starts at the
 * returned offset (size: there is none). */
u64  pg_next(pager_t *p, u64 off, u64 *end);
u64  pg_forward(pager_t *p, u64 off, int n);        /* n lines on, or size      */
u64  pg_back(pager_t *p, u64 off, int n);           /* n lines back, or 0       */
u64  pg_sync(pager_t *p, u64 off);                  /* start of the line that holds off */

/* Counts up to `bytes` more of the text.  false: all of it is counted, or a
 * read failed. */
bool pg_scan(pager_t *p, u64 bytes);
bool pg_scanned(const pager_t *p);
u64  pg_lines(const pager_t *p);                    /* total, once scanned      */
/* Line number (from 1) of off, 0 if the text before it was not counted yet. */
u64  pg_line(pager_t *p, u64 off);
/* Start of line n (from 1).  1: *off is it, 0: not counted that far yet,
 * -1: there is no such line. */
int  pg_line_start(pager_t *p, u64 n, u64 *off);
