/* inflate.c against zlib: everything zlib produces, every truncation, random damage
 * (same verdict and same output as zlib), limits. */
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "inflate.h"
#include "test.h"

typedef struct { const u8 *in; size_t inlen, pos, piece; u8 *out; size_t outlen, outcap; size_t limit; } io_t;

static ssize_t rd(void *a, u8 *b, size_t n)
{
    io_t *io = a;
    n = CZ_MIN(CZ_MIN(n, io->piece), io->inlen - io->pos);
    memcpy(b, io->in + io->pos, n);
    io->pos += n;
    return (ssize_t)n;
}

static int wr(void *a, const u8 *p, size_t n)
{
    io_t *io = a;
    if (io->outlen + n > io->limit)
        return -CZ_ENOSPC;
    CHECK(n <= 32768);
    if (io->outlen + n > io->outcap)
        io->out = realloc(io->out, io->outcap = (io->outlen + n) * 2);
    memcpy(io->out + io->outlen, p, n);
    io->outlen += n;
    return 0;
}

static io_t run(int fmt, const u8 *in, size_t n, size_t piece, size_t limit, int *r)
{
    io_t io = { .in = in, .inlen = n, .piece = piece, .limit = limit };
    inflate_io_t c = { rd, wr, &io };
    const char *why;
    *r = inflate_run(fmt, &c, &why);
    CHECK(*r != -CZ_EPROTO || why);
    return io;
}

static size_t pack(int wbits, int level, int strategy, const u8 *p, size_t n, u8 *out, size_t cap)
{
    z_stream z = { 0 };
    deflateInit2(&z, level, Z_DEFLATED, wbits, 8, strategy);
    z.next_in = (u8 *)(uintptr_t)p;
    z.avail_in = (uInt)n;
    z.next_out = out;
    z.avail_out = (uInt)cap;
    CHECK(deflate(&z, Z_FINISH) == Z_STREAM_END);
    deflateEnd(&z);
    return z.total_out;
}

/* zlib's opinion: the length, or -1 */
static long ref(int wbits, const u8 *p, size_t n, u8 *out, size_t cap)
{
    z_stream z = { 0 };
    inflateInit2(&z, wbits);
    z.next_in = (u8 *)(uintptr_t)p;
    z.avail_in = (uInt)n;
    z.next_out = out;
    z.avail_out = (uInt)cap;
    int r = inflate(&z, Z_FINISH);
    long l = r == Z_STREAM_END && z.avail_in == 0 ? (long)z.total_out : r == Z_STREAM_END ? -2 : -1;
    inflateEnd(&z);
    return l;
}

static u64 seed = 1234567891011ull;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (u32)(seed >> 11) % n; }

int main(void)
{
    enum { MAX = 1 << 20 };
    u8 *src = malloc(MAX), *z = malloc(MAX * 2), *o2 = malloc(MAX * 2);
    static const size_t sizes[] = { 0, 1, 2, 300, 32767, 32768, 32769, 65536, 100000, MAX };
    static const int wb[] = { 31, 15, -15 };
    int r, n = 0;
    for (int kind = 0; kind < 4; kind++) {
        for (size_t i = 0; i < MAX; i++)
            src[i] = kind == 0 ? 0 : kind == 1 ? (u8)rnd(256) : kind == 2 ? (u8)"etaoin shrdlu\n"[rnd(14)]
                     : i > 40000 && rnd(50) ? src[i - 32768 + rnd(3)] : (u8)rnd(60);
        for (size_t s = 0; s < CZ_ARRAY_SIZE(sizes); s++)
            for (int st = 0; st < 5; st++)
                for (int w = 0; w < 3; w++) {
                    static const int level[] = { 0, 1, 9, 6, 6 }, strat[] = { 0, 0, 0, Z_FIXED, Z_HUFFMAN_ONLY };
                    size_t zl = pack(wb[w], level[st], strat[st], src, sizes[s], z, MAX * 2);
                    io_t io = run(w ? INFLATE_DEFLATE : INFLATE_GZIP, z, zl, 1 + rnd(3000), 1 << 30, &r);
                    if (r || io.outlen != sizes[s])
                        printf("kind %d size %zu st %d w %d: %d, %zu\n", kind, sizes[s], st, w, r, io.outlen);
                    CHECK(r == 0 && io.outlen == sizes[s] && (!sizes[s] || !memcmp(io.out, src, io.outlen)));
                    free(io.out);
                    n++;
                }
    }
    /* gzip header fields and several members */
    size_t zl = pack(31, 6, 0, src, 5000, z, MAX);
    u8 *g = malloc(2 * zl + 200);
    static const u8 h[] = "\x1f\x8b\x08\x1e\0\0\0\0\0\3" "\5\0abcde" "name\0" "a comment";
    memcpy(g, h, sizeof(h));                            /* FEXTRA FNAME FCOMMENT FHCRC */
    u32 c = (u32)crc32(0, g, sizeof(h));
    size_t gl = sizeof(h);
    g[gl++] = (u8)c;
    g[gl++] = (u8)(c >> 8);
    memcpy(g + gl, z + 10, zl - 10);
    gl += zl - 10;
    size_t one = gl;
    memcpy(g + gl, z, zl);
    gl += zl;
    io_t io = run(INFLATE_GZIP, g, gl, 7, 1 << 30, &r);
    CHECK(r == 0 && io.outlen == 10000 && !memcmp(io.out + 5000, src, 5000));
    free(io.out);
    g[sizeof(h)] ^= 1;
    free(run(INFLATE_GZIP, g, gl, 100, 1 << 30, &r).out);
    CHECK(r == -CZ_EPROTO);                             /* header checksum */
    g[sizeof(h)] ^= 1;
    for (size_t i = 0; i < gl; i++) {                    /* every truncation */
        free(run(INFLATE_GZIP, g, i, 100, 1 << 30, &r).out);
        CHECK((r == 0) == (i == one));
    }
    for (int i = 1; i <= 8; i++) {                       /* CRC32 and ISIZE */
        g[one - (size_t)i] ^= 0x40;
        free(run(INFLATE_GZIP, g, one, 100, 1 << 30, &r).out);
        CHECK(r == -CZ_EPROTO);
        g[one - (size_t)i] ^= 0x40;
    }
    g[one] = 'x';
    free(run(INFLATE_GZIP, g, one + 1, 100, 1 << 30, &r).out);
    CHECK(r == -CZ_EPROTO);                             /* garbage behind it */
    /* a bomb: 1 MiB of zeros per KiB; the receiver's limit ends it after 100 KB */
    memset(src, 0, MAX);
    zl = pack(31, 9, 0, src, MAX, z, MAX);
    io = run(INFLATE_GZIP, z, zl, 4096, 100000, &r);
    CHECK(r == -CZ_ENOSPC && io.outlen <= 100000 && io.pos <= zl);
    free(io.out);
    /* random damage: zlib's verdict is ours */
    int same = 0, good = 0;
    for (int i = 0; i < 60000; i++) {
        size_t len = 1 + rnd(400);
        for (size_t k = 0; k < len; k++)
            src[k] = (u8)("aaabcdefg"[rnd(9)] + (rnd(9) == 0));
        int w = (int)rnd(3);
        zl = pack(wb[w], (int)rnd(10), rnd(4) ? 0 : Z_FIXED, src, len, z, MAX);
        for (u32 k = 1 + rnd(3); k--;)
            z[w == 0 && rnd(4) ? 10 + rnd((u32)zl - 10) : rnd((u32)zl)] ^= (u8)(1 << rnd(8));
        if (w != 0) {                                   /* ours guesses between zlib and raw: ask zlib the same */
            bool hdr = zl >= 2 && (z[0] & 15) == 8 && z[0] >> 4 <= 7 && (z[0] << 8 | z[1]) % 31 == 0;
            w = hdr ? 1 : 2;
        }
        long want = ref(wb[w], z, zl, o2, MAX);
        io = run(w ? INFLATE_DEFLATE : INFLATE_GZIP, z, zl, 1 + rnd(200), MAX, &r);
        bool ok = r == 0;
        if (ok != (want >= 0) || (ok && ((long)io.outlen != want || memcmp(io.out, o2, io.outlen))))
            printf("damage %d (format %d): %d, %zu bytes; zlib %ld\n", i, w, r, io.outlen, want);
        else
            same++;
        good += ok;
        free(io.out);
    }
    CHECK(same == 60000);
    printf("  %d streams, 60000 damaged ones (%d still valid)\n", n, good);
    /* pure noise */
    for (int i = 0; i < 20000; i++) {
        size_t len = 1 + rnd(200);
        for (size_t k = 0; k < len; k++)
            z[k] = (u8)rnd(256);
        free(run(INFLATE_DEFLATE, z, len, 50, 1 << 22, &r).out);
        CHECK(r <= 0);
    }
    free(g);
    free(src);
    free(z);
    free(o2);
    return test_done("inflate");
}
