/* See pager.h. */
#include "pager.h"
#include <stdlib.h>
#include <string.h>

int pg_init(pager_t *p, u64 size, int cols)
{
    p->cols = cols;
    p->adv = 1;
    p->win = malloc(PG_WIN);
    p->sbuf = malloc(PG_CHUNK);
    p->ix = malloc(PG_IX * sizeof(*p->ix));
    if (!p->win || !p->sbuf || !p->ix) {
        pg_free(p);
        return -CZ_ENOMEM;
    }
    pg_reset(p, size);
    return 0;
}

void pg_free(pager_t *p)
{
    free(p->win);
    free(p->sbuf);
    free(p->ix);
    p->win = p->sbuf = NULL;
    p->ix = NULL;
}

void pg_reset(pager_t *p, u64 size)
{
    p->size = size;
    p->err = 0;
    p->win_off = 0;
    p->win_len = 0;
    p->step = PG_CHUNK;
    p->scan_off = p->scan_nl = 0;
    p->ix[0] = 0;
    p->nix = 1;
    p->memo = false;
}

/* ---- reading ---------------------------------------------------------------- */
static size_t fetch(pager_t *p, u64 off, u8 *buf, size_t want)
{
    size_t got = 0;
    while (got < want && !p->err) {
        ssize_t n = p->read(p, off + got, buf + got, want - got);
        if (n <= 0) {
            if (n < 0)
                p->err = (int)n;
            break;
        }
        got += (size_t)n;
    }
    return got;
}

static void win_load(pager_t *p, u64 off)
{
    if (off >= p->size || p->err)
        return;
    size_t want = (size_t)CZ_MIN((u64)PG_WIN, p->size - off);
    size_t got = fetch(p, off, p->win, want);
    if (!got && p->err)
        return;                             /* what was read before is still there */
    p->win_off = off;
    p->win_len = got;
    if (got < want && !p->err)
        p->size = off + got;                /* the file shrank: it ends here */
}

const u8 *pg_at(pager_t *p, u64 off, size_t n, size_t *avail)
{
    u64 end = CZ_MIN(off + n, p->size);
    if (off < p->win_off || end > p->win_off + p->win_len) {
        /* going back: keep what follows in the window, a page up reads a lot of
         * places just before each other */
        u64 start = off;
        if (off < p->win_off)
            start = off > PG_WIN / 2 ? off - PG_WIN / 2 : 0;
        if (n <= PG_WIN - (size_t)(off - start))
            win_load(p, start);
        else
            win_load(p, off);
    }
    if (off < p->win_off || off >= p->win_off + p->win_len) {
        *avail = 0;
        return p->win;
    }
    *avail = (size_t)(p->win_off + p->win_len - off);
    return p->win + (off - p->win_off);
}

/* ---- display lines ------------------------------------------------------------ */
/* The line at t[i]: its end (without CR LF) and the start of the next one; breaks
 * after a blank if there is one.  As ak_wrap_one, but by width.  false: it runs
 * into the end of the buffer while the file goes on (!eof). */
static bool wrap(pager_t *p, const char *t, size_t len, size_t i, bool eof, size_t *end, size_t *next)
{
    size_t start = i, brk = 0;                /* brk: after the last blank */
    int x = 0, col = 0;
    for (;;) {
        if (i >= len) {
            *end = *next = i;
            return eof;
        }
        u8 c = (u8)t[i];
        if (c == '\n') {
            *end = i > start && t[i - 1] == '\r' ? i - 1 : i;
            *next = i + 1;
            return true;
        }
        size_t n = 1;
        int w = p->adv, k = 1;
        if (c == '\t') {
            k = 4 - col % 4;
            w = k * p->adv;
        } else if (c == '\r') {
            w = k = 0;
        } else if (c >= 0x80) {
            while (c >= 0xC0 && n < 4 && i + n < len && ((u8)t[i + n] & 0xC0) == 0x80)
                n++;
            if (c >= 0xC0 && i + n >= len && !eof && n < 4)
                return false;                 /* the character may go on */
            if (p->width)
                w = p->width(p, t + i, n);
        }
        if ((x + w > p->cols && x > 0) || i - start >= PG_LINE) {
            *end = *next = brk ? brk : i;
            return true;
        }
        x += w;
        col += k;
        i += n;
        if (c == ' ' || c == '\t')
            brk = i;
    }
}

u64 pg_next(pager_t *p, u64 off, u64 *end)
{
    u64 dummy;
    if (!end)
        end = &dummy;
    *end = p->size;
    if (off >= p->size)
        return p->size;
    for (int pass = 0; pass < 2; pass++) {
        if (pass || off < p->win_off || off >= p->win_off + p->win_len)
            win_load(p, off);
        size_t e, nx, at = (size_t)(off - p->win_off);
        bool eof = p->win_off + p->win_len >= p->size || p->err;
        if (at >= p->win_len)
            break;
        if (wrap(p, (const char *)p->win, p->win_len, at, eof, &e, &nx)) {
            *end = p->win_off + e;
            u64 next = p->win_off + nx;
            if (next <= off)
                next = off + 1;
            /* a read error: what was not read is not the end of the file, but
             * there is nothing more to show */
            return p->err && nx >= p->win_len ? p->size : next;
        }
    }
    *end = CZ_MIN(off, p->size);
    return p->size;
}

u64 pg_forward(pager_t *p, u64 off, int n)
{
    while (n-- > 0 && off < p->size)
        off = pg_next(p, off, NULL);
    return off;
}

/* A place at or before off (< size) to wrap from: after the newline before it,
 * or a character about PG_BACK bytes back. */
static u64 anchor(pager_t *p, u64 off)
{
    u64 lo = off > PG_BACK ? off - PG_BACK : 0;
    size_t avail;
    const u8 *s = pg_at(p, lo, (size_t)(off - lo) + 1, &avail);
    size_t n = CZ_MIN((size_t)(off - lo), avail);
    for (size_t i = n; i > 0; i--)
        if (s[i - 1] == '\n')
            return lo + i;
    if (!lo)
        return 0;
    size_t i = 0;                            /* not inside a UTF-8 character */
    while (i < 4 && i < n && (s[i] & 0xC0) == 0x80)
        i++;
    return lo + (i < 4 ? i : 0);
}

u64 pg_sync(pager_t *p, u64 off)
{
    if (!p->size)
        return 0;
    if (off >= p->size)
        off = p->size - 1;
    u64 a = anchor(p, off);
    for (;;) {
        u64 next = pg_next(p, a, NULL);
        if (next > off || next >= p->size)
            return a;
        a = next;
    }
}

u64 pg_back(pager_t *p, u64 off, int n)
{
    enum { KEEP = 64 };
    while (n > 0 && off > 0) {
        /* the lines from the anchor up to off; the last KEEP of them */
        u64 ring[KEEP], a = anchor(p, CZ_MIN(off, p->size) - 1);
        int cnt = 0;
        while (a < off) {
            ring[cnt++ % KEEP] = a;
            u64 next = pg_next(p, a, NULL);
            if (next <= a || next >= p->size)
                break;
            a = next;
        }
        if (!cnt)
            return 0;
        int take = CZ_MIN(CZ_MIN(cnt, KEEP), n);
        off = ring[(cnt - take) % KEEP];
        n -= take;
    }
    return off;
}

/* ---- line numbers -------------------------------------------------------------- */
static u64 count_nl(const u8 *s, size_t n)
{
    u64 c = 0;
    const u8 *e = s + n;
    while (s < e && (s = memchr(s, '\n', (size_t)(e - s)))) {
        c++;
        s++;
    }
    return c;
}

bool pg_scanned(const pager_t *p) { return p->scan_off >= p->size; }

bool pg_scan(pager_t *p, u64 bytes)
{
    while (bytes && p->scan_off < p->size) {
        size_t want = (size_t)CZ_MIN((u64)PG_CHUNK, p->size - p->scan_off);
        size_t got = fetch(p, p->scan_off, p->sbuf, want);
        if (got < want) {
            if (p->err)
                return false;
            p->size = p->scan_off + got;
        }
        p->scan_nl += count_nl(p->sbuf, got);
        if (got)
            p->end_nl = p->sbuf[got - 1] == '\n';
        p->scan_off += got;
        /* scan_off is a multiple of PG_CHUNK here, except at the end */
        if (p->scan_off == (u64)p->nix * p->step) {
            if (p->nix == PG_IX) {
                for (int i = 0; i < PG_IX / 2; i++)
                    p->ix[i] = p->ix[2 * i];
                p->nix = PG_IX / 2;
                p->step *= 2;
            }
            if (p->scan_off == (u64)p->nix * p->step)
                p->ix[p->nix++] = p->scan_nl;
        }
        bytes -= CZ_MIN(bytes, (u64)want);
    }
    return p->scan_off < p->size;
}

/* A trailing newline does not start another line. */
u64 pg_lines(const pager_t *p) { return p->size ? p->scan_nl + !p->end_nl : 0; }

/* Newlines in [a, b), read through the scan buffer. */
static u64 count_range(pager_t *p, u64 a, u64 b)
{
    u64 c = 0;
    while (a < b) {
        size_t want = (size_t)CZ_MIN((u64)PG_CHUNK, b - a);
        size_t got;
        if (a >= p->win_off && a < p->win_off + p->win_len) {
            got = CZ_MIN(want, (size_t)(p->win_off + p->win_len - a));
            c += count_nl(p->win + (a - p->win_off), got);
        } else {
            got = fetch(p, a, p->sbuf, want);
            c += count_nl(p->sbuf, got);
        }
        if (!got)
            break;
        a += got;
    }
    return c;
}

u64 pg_line(pager_t *p, u64 off)
{
    if (off > p->size)
        off = p->size;
    u64 lo = p->win_off, hi = p->win_off + p->win_len, nl;
    if (p->memo && off >= lo && off <= hi && p->memo_off >= lo && p->memo_off <= hi) {
        /* near the last one: the difference is in memory */
        nl = off >= p->memo_off ? p->memo_nl + count_range(p, p->memo_off, off)
                                : p->memo_nl - count_range(p, off, p->memo_off);
    } else {
        if (off > p->scan_off)
            return 0;
        int k = (int)CZ_MIN(off / p->step, (u64)p->nix - 1);
        nl = p->ix[k] + count_range(p, (u64)k * p->step, off);
    }
    if (p->err)
        return 0;
    p->memo = true;
    p->memo_off = off;
    p->memo_nl = nl;
    return nl + 1;
}

int pg_line_start(pager_t *p, u64 n, u64 *off)
{
    if (n <= 1) {
        *off = 0;
        return p->size ? 1 : -1;
    }
    u64 want = n - 1;                        /* the line starts after newline number `want` */
    if (p->scan_nl < want)
        return pg_scanned(p) ? -1 : 0;
    int lo = 0, hi = p->nix - 1;             /* last entry with fewer newlines before it */
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (p->ix[mid] < want)
            lo = mid;
        else
            hi = mid - 1;
    }
    u64 at = (u64)lo * p->step, nl = p->ix[lo];
    while (at < p->size) {
        size_t got = fetch(p, at, p->sbuf, (size_t)CZ_MIN((u64)PG_CHUNK, p->size - at));
        if (!got)
            return -1;
        const u8 *s = p->sbuf, *e = s + got;
        while (s < e && (s = memchr(s, '\n', (size_t)(e - s)))) {
            s++;
            if (++nl == want) {
                *off = at + (u64)(s - p->sbuf);
                return *off < p->size ? 1 : -1;
            }
        }
        at += got;
    }
    return -1;
}
