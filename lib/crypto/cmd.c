/* Target-only glue: `crypto` shell command (test | bench | rand [n]) and the
 * boot-time self test (build with -D CZ_SELFTEST_CRYPTO). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/crypto.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

typedef void (*emit_fn)(void *ctx, const char *line);

/* Monotonic microseconds; never 0 to keep divisions safe. */
static u64 now_us(void) { return cz_time_us(); }

static void fmt_rate(char *b, size_t n, const char *what, u64 bytes, u64 us)
{
    if (!us)
        us = 1;
    u64 kbps = bytes * 1000000ull / us / 1024;          /* KiB/s */
    snprintf(b, n, "%-22s %5llu.%01llu MB/s", what, (unsigned long long)(kbps / 1024),
             (unsigned long long)((kbps % 1024) * 10 / 1024));
}

static void fmt_op(char *b, size_t n, const char *what, u64 us, int ops)
{
    u64 per = us * 1000 / (u64)(ops ? ops : 1);        /* ns per op */
    snprintf(b, n, "%-22s %7llu.%01llu us/op  (%d ops)", what, (unsigned long long)(per / 1000),
             (unsigned long long)((per % 1000) / 100), ops);
}

/* Run fn repeatedly for ~budget_us (at least min_iter times), yielding between runs. */
#define TIMED(budget_us, min_iter, iters, elapsed, body) do {                 \
        u64 __t0 = now_us();                                                 \
        iters = 0;                                                           \
        do { body; iters++; if ((iters & 3) == 0) cz_yield(); }               \
        while (iters < (min_iter) || now_us() - __t0 < (budget_us));         \
        elapsed = now_us() - __t0;                                           \
    } while (0)

static int crypto_bench(emit_fn emit, void *ctx)
{
    char line[96];
    const size_t blen = 16384;
    u8 *buf = cz_malloc(blen + 16);
    if (!buf)
        return -CZ_ENOMEM;
    u8 key[64], nonce[8] = { 0 }, out[64], pub[32], sig[64];
    int it;
    u64 us;

    cz_random_bytes(key, sizeof(key));
    memset(buf, 0x5a, blen + 16);

    TIMED(300000, 4, it, us, { cz_x25519(out, key, key + 32); });
    fmt_op(line, sizeof(line), "x25519 (shared)", us, it); emit(ctx, line);

    cz_ed25519_public(pub, key);
    TIMED(300000, 4, it, us, { cz_ed25519_public(pub, key); });
    fmt_op(line, sizeof(line), "ed25519 keygen", us, it); emit(ctx, line);
    TIMED(300000, 4, it, us, { cz_ed25519_sign(sig, key, pub, buf, 64); });
    fmt_op(line, sizeof(line), "ed25519 sign (64 B)", us, it); emit(ctx, line);
    TIMED(300000, 4, it, us, { cz_ed25519_verify(sig, pub, buf, 64); });
    fmt_op(line, sizeof(line), "ed25519 verify (64 B)", us, it); emit(ctx, line);

    TIMED(300000, 8, it, us, { cz_chacha20_djb(buf, buf, blen, key, nonce, 1); });
    fmt_rate(line, sizeof(line), "chacha20", (u64)it * blen, us); emit(ctx, line);
    TIMED(300000, 8, it, us, { cz_poly1305(out, buf, blen, key); });
    fmt_rate(line, sizeof(line), "poly1305", (u64)it * blen, us); emit(ctx, line);
    cz_chachapoly_ctx cp;
    cz_chachapoly_init(&cp, key);
    TIMED(300000, 8, it, us, { cz_chachapoly_encrypt(&cp, (u32)it, buf, buf, blen); });
    fmt_rate(line, sizeof(line), "chachapoly@openssh 16K", (u64)it * blen, us); emit(ctx, line);
    TIMED(300000, 8, it, us, {
        for (size_t off = 0; off + 64 + 16 <= blen; off += 80)
            cz_chachapoly_encrypt(&cp, (u32)off, buf + off, buf + off, 64);
    });
    fmt_rate(line, sizeof(line), "chachapoly 64 B pkts", (u64)it * (blen / 80) * 64, us); emit(ctx, line);
    cz_secure_zero(&cp, sizeof(cp));
    TIMED(300000, 8, it, us, { cz_sha256(buf, blen, out); });
    fmt_rate(line, sizeof(line), "sha256", (u64)it * blen, us); emit(ctx, line);
    TIMED(300000, 8, it, us, { cz_sha512(buf, blen, out); });
    fmt_rate(line, sizeof(line), "sha512", (u64)it * blen, us); emit(ctx, line);
    TIMED(300000, 8, it, us, { cz_hmac_sha256(key, 32, buf, blen, out); });
    fmt_rate(line, sizeof(line), "hmac-sha256", (u64)it * blen, us); emit(ctx, line);
    cz_aes_ctx aes;
    u8 ctr[16] = { 0 };
    cz_aes_init(&aes, key, 16);
    TIMED(300000, 4, it, us, { cz_aes_ctr(&aes, ctr, buf, buf, blen); });
    fmt_rate(line, sizeof(line), "aes128-ctr (const-time)", (u64)it * blen, us); emit(ctx, line);
    TIMED(300000, 4, it, us, { cz_aes_cbc_decrypt(&aes, ctr, buf, buf, blen); });
    fmt_rate(line, sizeof(line), "aes128-cbc decrypt", (u64)it * blen, us); emit(ctx, line);
    TIMED(300000, 4, it, us, { cz_aes_gcm_encrypt(key, 16, key + 16, 12, NULL, 0, buf, blen, out); });
    fmt_rate(line, sizeof(line), "aes128-gcm", (u64)it * blen, us); emit(ctx, line);
    cz_secure_zero(&aes, sizeof(aes));
    TIMED(300000, 8, it, us, { cz_sha1(buf, blen, out); });
    fmt_rate(line, sizeof(line), "sha1", (u64)it * blen, us); emit(ctx, line);
    {
        u8 ep[CZ_EC_MAX_PUB], ek[CZ_EC_MAX_PRIV], es[CZ_EC_MAX_SIG];
        size_t epl = 0, ekl = 0;
        int sl = 0;
        if (cz_ec_keygen(CZ_EC_P256, ek, &ekl, ep, &epl) == 0) {
            TIMED(300000, 2, it, us, { sl = cz_ecdsa_sign(CZ_EC_P256, ek, ekl, CZ_HASH_SHA256, key, es, true); });
            fmt_op(line, sizeof(line), "ecdsa p256 sign", us, it); emit(ctx, line);
            TIMED(300000, 2, it, us, { cz_ecdsa_verify(CZ_EC_P256, ep, epl, key, 32, es, (size_t)sl, true); });
            fmt_op(line, sizeof(line), "ecdsa p256 verify", us, it); emit(ctx, line);
        }
        cz_secure_zero(ek, sizeof(ek));
    }
    TIMED(300000, 8, it, us, { cz_random_bytes(buf, blen); });
    fmt_rate(line, sizeof(line), "cz_random_bytes", (u64)it * blen, us); emit(ctx, line);
    TIMED(100000, 64, it, us, { (void)cz_random_u32(); });
    fmt_op(line, sizeof(line), "cz_random_u32", us, it); emit(ctx, line);

    cz_secure_zero(key, sizeof(key));
    cz_free(buf);
    return 0;
}

/* Extra checks that need the target CSPRNG. Returns failures. */
static int random_checks(char *err, size_t errlen)
{
    u8 a[64], b[64], big[1024];
    int fails = 0;
    cz_random_bytes(a, sizeof(a));
    cz_random_bytes(b, sizeof(b));
    if (memcmp(a, b, sizeof(a)) == 0 || cz_ct_memeq(a, (u8[64]){ 0 }, 64)) {
        fails++;
        snprintf(err, errlen, "random repeat/zero");
    }
    memset(big, 0, sizeof(big));
    cz_random_bytes(big, sizeof(big));                /* large (ratchet) path */
    int zeros = 0;
    for (size_t i = 0; i < sizeof(big); i++)
        zeros += big[i] == 0;
    if (zeros > 24) {                                 /* expected ~4 */
        fails++;
        snprintf(err, errlen, "random large path");
    }
    u32 x = cz_random_u32(), y = cz_random_u32(), z = cz_random_u32();
    if (x == y && y == z) {
        fails++;
        snprintf(err, errlen, "random_u32");
    }
    return fails;
}

static int run_selftest(char *err, size_t errlen, u64 *us)
{
    u64 t0 = now_us();
    int f = cz_crypto_selftest(err, errlen);
    *us = now_us() - t0;
    if (!f)
        f += random_checks(err, errlen);
    return f;
}

/* ---- shell command ------------------------------------------------------ */
static void tty_emit(void *ctx, const char *line) { cz_tty_printf((cz_tty_t *)ctx, "%s\n", line); }

static int cmd_crypto(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "test";
    if (!strcmp(sub, "test")) {
        char err[48];
        u64 us;
        int f = run_selftest(err, sizeof(err), &us);
        cz_tty_printf(tty, "crypto self test: %s%s%s (KAT %llu us)\n", f ? "FAILED: " : "PASSED",
                      f ? err : "", "", (unsigned long long)us);
        return f ? 1 : 0;
    }
    if (!strcmp(sub, "bench"))
        return crypto_bench(tty_emit, tty) ? 1 : 0;
    if (!strcmp(sub, "rand")) {
        int n = argc > 2 ? atoi(argv[2]) : 32;
        if (n < 1 || n > 256)
            n = 32;
        u8 r[256];
        cz_random_bytes(r, (size_t)n);
        for (int i = 0; i < n; i++)
            cz_tty_printf(tty, "%02x", r[i]);
        cz_tty_printf(tty, "\n");
        cz_secure_zero(r, sizeof(r));
        return 0;
    }
    cz_tty_printf(tty, "usage: crypto [test|bench|rand [n]]\n");
    return 1;
}
CZ_SHELL_CMD(crypto, "crypto [test|bench|rand [n]] - crypto self test, benchmarks, random bytes", cmd_crypto);

/* ---- boot self test ------------------------------------------------------ */
#ifdef CZ_SELFTEST_CRYPTO
static void log_emit(void *ctx, const char *line) { CZ_LOGI("crypto", "bench: %s", line); }

static void crypto_selftest_thread(void *arg)
{
    char err[48];
    u64 us;
    cz_sleep_ms(200);     /* let the rest of the boot log settle */
    int f = run_selftest(err, sizeof(err), &us);
    CZ_LOGI("crypto", "KAT took %llu us", (unsigned long long)us);
    crypto_bench(log_emit, NULL);
    if (f)
        CZ_LOGE("crypto", "CRYPTO SELFTEST FAILED (%d): %s", f, err);
    else
        CZ_LOGI("crypto", "CRYPTO SELFTEST PASSED");
}

static int crypto_selftest_init(void)
{
    cz_thread_create("cryptotest", crypto_selftest_thread, NULL, 64 * 1024, CZ_PRIO_LOW);
    return 0;
}
CZ_INIT(crypto_selftest_init, CZ_INIT_APP);
#endif
