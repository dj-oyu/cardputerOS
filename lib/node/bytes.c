#ifdef CZ_OXIDE_SHELL
#include "io.h"
#include <string.h>

/* Buffer accepts both alphabets, ignores non-alphabet bytes and stops at
 * the first '='. Keep this policy local to Buffer, away from strict codecs. */
static const signed char symbols[256] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, 62, -1, 63,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, 63,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
    [128 ... 255] = -1,
};

/* Both runtimes share Buffer's forgiving decoder. The caller must provide
 * at least floor(count * 3 / 4) bytes from the matching scan. */
static size_t scan64(const u8 *src, size_t len, size_t *consumed)
{
    size_t count = 0, end = 0;
    /* Validate complete quartets together on the common compact path. */
    while (end + 4 <= len) {
        const u8 *p = src + end;
        if ((symbols[p[0]] | symbols[p[1]] | symbols[p[2]] | symbols[p[3]]) < 0) break;
        end += 4;
        if (!(end & 65535)) cz_yield();
    }
    count = end;
    while (end < len && src[end] != '=') {
        unsigned c = src[end++];
        count += symbols[c] >= 0;
        if (!(end & 65535)) cz_yield();
    }
    *consumed = end;
    return count;
}

static void decode64(const u8 *src, size_t end, size_t count, u8 *dst)
{
    size_t i = 0;
    if (end == count) {
        for (; i + 4 <= end; i += 4) {
            unsigned v = (symbols[src[i]] << 18) | (symbols[src[i+1]] << 12) |
                         (symbols[src[i+2]] << 6) | symbols[src[i+3]];
            *dst++ = v >> 16;
            *dst++ = v >> 8;
            *dst++ = v;
            if (i && !(i & 65535)) cz_yield();
        }
    }
    unsigned acc = 0, bits = 0;
    for (; i < end; i++) {
        unsigned c = src[i];
        if (i && !(i & 65535)) cz_yield();
        if (symbols[c] < 0) continue;
        acc = (acc << 6) | symbols[c];
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            *dst++ = acc >> bits;
        }
    }
}

size_t oxide_base64(const u8 *src, size_t len, u8 *dst)
{
    size_t end;
    size_t count = scan64(src, len, &end);
    if (count >= 2) decode64(src, end, count, dst);
    return count * 3 / 4;
}
#endif
