/* Streaming inflate (see inflate.h), written from RFC 1950, 1951 and 1952.
 *
 * Codes are decoded with a 9-bit lookup table, longer ones bit by bit from the
 * canonical counts.  The window is the output buffer: 32 KiB, handed to wr
 * whenever it is full.  A distance may only reach bytes that were produced. */
#include <stdlib.h>
#include <string.h>
#include "inflate.h"

#define WSIZE     32768u
#define FAST_BITS 9
#define MAX_BITS  15

typedef struct {
    u16 fast[1 << FAST_BITS];         /* symbol << 4 | length; 0 = longer or invalid */
    u16 count[MAX_BITS + 1];
    u16 sym[288];
} huff_t;

typedef struct {
    const inflate_io_t *io;
    const char *why;
    int err;                          /* sticky */
    u8  in[1024];
    size_t inpos, inlen;
    bool eof;
    u64 bits;
    unsigned nbits;
    u8  win[WSIZE];
    u32 wpos;                         /* next byte; what lies before it has not been written out */
    u64 total;                        /* bytes of this member */
    bool gzip;
    u32 crc, adler_a, adler_b;
    u32 crctab[256];
    huff_t lit, dist;
} inf_t;

static int bad(inf_t *z, const char *why)
{
    if (!z->err) {
        z->err = -CZ_EPROTO;
        z->why = why;
    }
    return z->err;
}

/* ---- input ------------------------------------------------------------------------- */
static void refill(inf_t *z, unsigned want)          /* want <= 48; fewer at the end of the input */
{
    while (z->nbits < want) {
        if (z->inpos == z->inlen) {
            if (z->eof || z->err)
                return;
            ssize_t r = z->io->rd(z->io->arg, z->in, sizeof(z->in));
            if (r <= 0) {
                z->eof = true;
                if (r < 0)
                    z->err = (int)r;
                return;
            }
            z->inpos = 0;
            z->inlen = (size_t)r;
        }
        z->bits |= (u64)z->in[z->inpos++] << z->nbits;
        z->nbits += 8;
    }
}

static u32 get(inf_t *z, unsigned n)                 /* n <= 32 */
{
    if (z->nbits < n) {
        refill(z, n);
        if (z->nbits < n) {
            bad(z, "compressed data ends early");
            return 0;
        }
    }
    u32 v = (u32)(z->bits & ((1ull << n) - 1));
    z->bits >>= n;
    z->nbits -= n;
    return v;
}

static void align(inf_t *z) { get(z, z->nbits & 7); }

static bool at_end(inf_t *z)
{
    refill(z, 8);
    return z->nbits == 0 && !z->err;
}

/* ---- output ------------------------------------------------------------------------- */
static void flush(inf_t *z)
{
    u32 n = z->wpos;
    z->wpos = 0;
    if (!n || z->err)
        return;
    if (z->gzip) {
        u32 c = ~z->crc;
        for (u32 i = 0; i < n; i++)
            c = c >> 8 ^ z->crctab[(c ^ z->win[i]) & 0xff];
        z->crc = ~c;
    } else {
        for (u32 i = 0; i < n;) {
            u32 k = CZ_MIN(n - i, 5552u);            /* no overflow before the reduction */
            while (k--) {
                z->adler_a += z->win[i++];
                z->adler_b += z->adler_a;
            }
            z->adler_a %= 65521;
            z->adler_b %= 65521;
        }
    }
    int r = z->io->wr(z->io->arg, z->win, n);
    if (r < 0)
        z->err = r;
}

static inline void put(inf_t *z, u8 b)
{
    z->win[z->wpos++] = b;
    z->total++;
    if (z->wpos == WSIZE)
        flush(z);
}

/* ---- codes ---------------------------------------------------------------------------- */
/* lens -> h.  Over-subscribed sets are errors; incomplete ones too, except a single
 * code of one bit (RFC 1951 3.2.7 allows it for the distances). */
static bool build(huff_t *h, const u8 *lens, int n)
{
    memset(h, 0, sizeof(*h));
    for (int i = 0; i < n; i++)
        h->count[lens[i]]++;
    int used = n - h->count[0];
    h->count[0] = 0;
    int left = 1;
    u16 offs[MAX_BITS + 2] = { 0 }, code[MAX_BITS + 2] = { 0 };
    for (int l = 1; l <= MAX_BITS; l++) {
        left = left * 2 - h->count[l];
        if (left < 0)
            return false;
        offs[l + 1] = (u16)(offs[l] + h->count[l]);
        code[l + 1] = (u16)((code[l] + h->count[l]) << 1);
    }
    if (left > 0 && !(used == 0 || (used == 1 && h->count[1] == 1)))
        return false;
    for (int i = 0; i < n; i++) {
        int l = lens[i];
        if (!l)
            continue;
        h->sym[offs[l]++] = (u16)i;
        unsigned c = code[l]++, rev = 0;
        if (l > FAST_BITS)
            continue;
        for (int b = 0; b < l; b++)
            rev |= (c >> b & 1) << (l - 1 - b);
        for (unsigned k = rev; k < 1u << FAST_BITS; k += 1u << l)
            h->fast[k] = (u16)(i << 4 | l);
    }
    return true;
}

static int decode(inf_t *z, const huff_t *h)
{
    if (z->nbits < MAX_BITS)
        refill(z, MAX_BITS);
    unsigned e = h->fast[z->bits & ((1u << FAST_BITS) - 1)];
    unsigned len = e & 15;
    int sym = (int)(e >> 4);
    if (!len) {
        int code = 0, first = 0, index = 0;
        for (len = 1; len <= MAX_BITS; len++) {
            code |= (int)(z->bits >> (len - 1) & 1);
            int count = h->count[len];
            if (code - count < first) {
                sym = h->sym[index + (code - first)];
                break;
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        if (len > MAX_BITS)
            return z->nbits < MAX_BITS ? bad(z, "compressed data ends early") : bad(z, "bad code in compressed data");
    }
    if (len > z->nbits)
        return bad(z, "compressed data ends early");
    z->bits >>= len;
    z->nbits -= len;
    return sym;
}

/* ---- blocks --------------------------------------------------------------------------- */
static void codes(inf_t *z)
{
    static const u16 lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83,
                                   99, 115, 131, 163, 195, 227, 258 };
    static const u8 lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const u16 dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025,
                                   1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    while (!z->err) {
        int s = decode(z, &z->lit);
        if (s < 0 || s == 256)
            return;
        if (s < 256) {
            put(z, (u8)s);
            continue;
        }
        s -= 257;
        if (s >= 29) {
            bad(z, "bad length in compressed data");
            return;
        }
        u32 len = lbase[s] + get(z, lext[s]);
        int d = decode(z, &z->dist);
        if (d < 0)
            return;
        if (d >= 30) {
            bad(z, "bad distance in compressed data");
            return;
        }
        u32 dist = dbase[d] + get(z, d < 4 ? 0 : (unsigned)(d - 2) >> 1);
        if (dist > z->total) {
            bad(z, "bad distance in compressed data");
            return;
        }
        while (len-- && !z->err)
            put(z, z->win[(z->wpos - dist) & (WSIZE - 1)]);
    }
}

static void stored(inf_t *z)
{
    align(z);
    u32 len = get(z, 16), nlen = get(z, 16);
    if (!z->err && len != (nlen ^ 0xffff))
        bad(z, "bad stored block");
    while (len-- && !z->err) {
        u8 b = (u8)get(z, 8);
        if (!z->err)
            put(z, b);
    }
}

static void fixed_tables(inf_t *z)
{
    u8 l[288];
    for (int i = 0; i < 288; i++)
        l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    build(&z->lit, l, 288);
    memset(l, 5, 32);                 /* 30 and 31 take part in the code; codes() refuses them */
    build(&z->dist, l, 32);
}

static void dynamic_tables(inf_t *z)
{
    static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    u8 l[286 + 30] = { 0 };
    int nlit = (int)get(z, 5) + 257, ndist = (int)get(z, 5) + 1, ncode = (int)get(z, 4) + 4;
    if (nlit > 286 || ndist > 30) {
        bad(z, "bad block header in compressed data");
        return;
    }
    for (int i = 0; i < ncode; i++)
        l[order[i]] = (u8)get(z, 3);
    if (z->err)
        return;
    if (!build(&z->lit, l, 19)) {
        bad(z, "bad code lengths in compressed data");
        return;
    }
    memset(l, 0, sizeof(l));
    for (int i = 0; i < nlit + ndist;) {
        int s = decode(z, &z->lit);
        if (s < 0)
            return;
        if (s < 16) {
            l[i++] = (u8)s;
            continue;
        }
        u8 v = 0;
        int n;
        if (s == 16) {
            if (!i) {
                bad(z, "bad code lengths in compressed data");
                return;
            }
            v = l[i - 1];
            n = 3 + (int)get(z, 2);
        } else {
            n = s == 17 ? 3 + (int)get(z, 3) : 11 + (int)get(z, 7);
        }
        if (z->err || i + n > nlit + ndist) {
            bad(z, "bad code lengths in compressed data");
            return;
        }
        while (n--)
            l[i++] = v;
    }
    u8 dl[30] = { 0 };
    memcpy(dl, l + nlit, (size_t)ndist);
    if (!l[256] || !build(&z->lit, l, nlit) || !build(&z->dist, dl, ndist))
        bad(z, "bad code lengths in compressed data");
}

static void deflate_stream(inf_t *z)
{
    bool last = false;
    while (!last && !z->err) {
        last = get(z, 1);
        switch (get(z, 2)) {
        case 0:
            stored(z);
            break;
        case 1:
            fixed_tables(z);
            codes(z);
            break;
        case 2:
            dynamic_tables(z);
            codes(z);
            break;
        default:
            bad(z, "bad block type in compressed data");
        }
    }
    align(z);
    flush(z);
}

/* ---- gzip and zlib ---------------------------------------------------------------------- */
static u8 hdr_byte(inf_t *z, u32 *crc)
{
    u8 b = (u8)get(z, 8);
    *crc = *crc >> 8 ^ z->crctab[(*crc ^ b) & 0xff];
    return b;
}

static void gzip_member(inf_t *z)
{
    u32 c = ~0u;
    u8 h[10];
    for (int i = 0; i < 10; i++)
        h[i] = hdr_byte(z, &c);
    if (z->err)
        return;
    if (h[0] != 0x1f || h[1] != 0x8b || h[2] != 8 || h[3] & 0xe0) {
        bad(z, "not gzip data");
        return;
    }
    if (h[3] & 4) {                       /* FEXTRA */
        u32 n = hdr_byte(z, &c);
        n |= (u32)hdr_byte(z, &c) << 8;
        while (n-- && !z->err)
            hdr_byte(z, &c);
    }
    for (int f = 8; f <= 16; f <<= 1)     /* FNAME, FCOMMENT */
        if (h[3] & f)
            while (!z->err && hdr_byte(z, &c))
                ;
    if (h[3] & 2) {                       /* FHCRC */
        u32 want = ~c & 0xffff;
        if (get(z, 16) != want)
            bad(z, "bad gzip header checksum");
    }
    z->crc = 0;
    z->total = 0;
    if (!z->err)
        deflate_stream(z);
    u32 crc = get(z, 32), size = get(z, 32);
    if (!z->err && (crc != z->crc || size != (u32)z->total))
        bad(z, "bad checksum of the compressed data");
}

static void zlib_or_raw(inf_t *z)
{
    refill(z, 16);
    unsigned cmf = z->bits & 0xff, flg = z->bits >> 8 & 0xff;
    bool zlib = z->nbits >= 16 && (cmf & 0x0f) == 8 && cmf >> 4 <= 7 && (cmf << 8 | flg) % 31 == 0;
    if (zlib) {
        get(z, 16);
        if (flg & 0x20)
            bad(z, "compressed with an unknown dictionary");
    }
    z->adler_a = 1;
    if (!z->err)
        deflate_stream(z);
    if (zlib) {
        u32 want = 0;
        for (int i = 0; i < 4; i++)
            want = want << 8 | get(z, 8);
        if (!z->err && want != (z->adler_b << 16 | z->adler_a))
            bad(z, "bad checksum of the compressed data");
    }
}

int inflate_run(int format, const inflate_io_t *io, const char **why)
{
    *why = NULL;
    inf_t *z = calloc(1, sizeof(*z));
    if (!z)
        return -CZ_ENOMEM;
    z->io = io;
    if (format == INFLATE_GZIP) {
        z->gzip = true;
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++)
                c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
            z->crctab[i] = c;
        }
        do
            gzip_member(z);              /* a file may have several (RFC 1952 2.2) */
        while (!z->err && !at_end(z));
    } else {
        zlib_or_raw(z);
        if (!z->err && !at_end(z))
            bad(z, "data after the compressed data");
    }
    int r = z->err;
    *why = z->why;
    free(z);
    return r;
}

int inflate_zlib_prefix(const inflate_io_t *io, size_t *unused, const char **why)
{
    *why = NULL;
    inf_t *z = calloc(1, sizeof(*z));
    if (!z)
        return -CZ_ENOMEM;
    z->io = io;
    refill(z, 16);
    unsigned cmf = z->bits & 0xff, flg = z->bits >> 8 & 0xff;
    if (z->nbits < 16 || (cmf & 15) != 8 || (cmf << 8 | flg) % 31)
        bad(z, "not zlib data");
    else
        zlib_or_raw(z);
    *unused = z->inlen - z->inpos + z->nbits / 8;    /* the trailer ends on a byte boundary */
    int r = z->err;
    *why = z->why;
    free(z);
    return r;
}
