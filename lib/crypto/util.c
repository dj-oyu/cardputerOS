/* Constant-time compare, secure wipe, constant-time base64 (RFC 4648). */
#include <cz/crypto.h>
#include "crypto_internal.h"

int cz_ct_memeq(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    unsigned acc = 0;
    for (size_t i = 0; i < n; i++)
        acc |= (unsigned)(x[i] ^ y[i]);
    return (int)(((acc - 1) >> 8) & 1);     /* 1 iff acc == 0 */
}

void cz_secure_zero(void *p, size_t n)
{
    if (!n)
        return;
    memset(p, 0, n);
    CZ__BARRIER(p);
}

/* 6-bit value -> character without table lookups or branches. */
static char b64_enc(unsigned v)
{
    unsigned d = 'A';
    d += ((25u - v) >> 8) & 6u;          /* a-z */
    d -= ((51u - v) >> 8) & 75u;         /* 0-9 */
    d -= ((61u - v) >> 8) & 15u;         /* +   */
    d += ((62u - v) >> 8) & 3u;          /* /   */
    return (char)(v + d);
}

/* character -> 6-bit value, or -1; branch free (arithmetic >> on int). */
static int b64_dec(int c)
{
    int r = -1;
    r += (((0x40 - c) & (c - 0x5b)) >> 8) & (c - 64);   /* A-Z */
    r += (((0x60 - c) & (c - 0x7b)) >> 8) & (c - 70);   /* a-z */
    r += (((0x2f - c) & (c - 0x3a)) >> 8) & (c + 5);    /* 0-9 */
    r += (((0x2a - c) & (c - 0x2c)) >> 8) & 63;         /* +   */
    r += (((0x2e - c) & (c - 0x30)) >> 8) & 64;         /* /   */
    return r;
}

size_t cz_base64_encode(char *out, size_t outlen, const void *in, size_t len)
{
    const uint8_t *p = in;
    size_t need = CZ_BASE64_ENCODED_LEN(len);
    if (!out || outlen < need + 1)
        return 0;
    size_t o = 0;
    while (len >= 3) {
        uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
        out[o++] = b64_enc((v >> 18) & 63);
        out[o++] = b64_enc((v >> 12) & 63);
        out[o++] = b64_enc((v >> 6) & 63);
        out[o++] = b64_enc(v & 63);
        p += 3;
        len -= 3;
    }
    if (len) {
        uint32_t v = (uint32_t)p[0] << 16;
        if (len == 2)
            v |= (uint32_t)p[1] << 8;
        out[o++] = b64_enc((v >> 18) & 63);
        out[o++] = b64_enc((v >> 12) & 63);
        out[o++] = len == 2 ? b64_enc((v >> 6) & 63) : '=';
        out[o++] = '=';
    }
    out[o] = 0;
    return o;
}

int cz_base64_decode(uint8_t *out, size_t outlen, const char *in, size_t len)
{
    uint32_t acc = 0;
    int bits = 0, pad = 0;
    size_t o = 0, nsym = 0;
    for (size_t i = 0; i < len; i++) {
        int c = (uint8_t)in[i];
        if (c == 0)
            break;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c == '=') {
            if (++pad > 2)
                return -1;
            continue;
        }
        if (pad)
            return -1;                   /* data after padding */
        int v = b64_dec(c);
        if (v < 0)
            return -1;
        nsym++;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= outlen)
                return -1;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    if (nsym % 4 == 1)
        return -1;                       /* 6 dangling bits */
    if (pad && (nsym + (size_t)pad) % 4 != 0)
        return -1;
    if (o > 0x7fffffff)
        return -1;
    return (int)o;
}
