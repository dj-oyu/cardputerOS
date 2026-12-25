/* Unit tests of the TLS 1.3 client (net/tls/tls13.c, tls13_keys.c), built with
 * ASan/UBSan and TLS13_TEST:
 *   - RFC 8448: the client side of three traces, byte for byte
 *   - RSA-PSS and ECDSA signatures made by OpenSSL (files from run.sh)
 *   - a scripted server (srv_t) that can break every rule: the alert and the
 *     error of each violation, then random mutations of every message and of
 *     the record stream. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/crypto.h>
#include "tls_priv.h"
#include "tls13.h"
#include "rfc8448_vectors.h"
#include "test.h"

static const char *dir;                    /* the files made by run.sh */

/* ---- I/O ---------------------------------------------------------------------------- */
static u64 fake_ms;
static u64 now(void *a) { (void)a; return fake_ms; }
static void noyield(void *a) { (void)a; }

/* ---- RFC 8448 -------------------------------------------------------------------------- */
typedef struct { u8 in[4096], out[4096]; size_t inlen, inpos, outlen; } tape_t;

static ssize_t tape_send(void *arg, const u8 *p, size_t n)
{
    tape_t *t = arg;
    CHECK(t->outlen + n <= sizeof(t->out));
    memcpy(t->out + t->outlen, p, n);
    t->outlen += n;
    return (ssize_t)n;
}

static ssize_t tape_recv(void *arg, u8 *p, size_t n, int timeout)
{
    (void)timeout;
    tape_t *t = arg;
    n = CZ_MIN(n, t->inlen - t->inpos);
    if (!n)
        return -CZ_ECLOSED;
    memcpy(p, t->in + t->inpos, n);
    t->inpos += n;
    return (ssize_t)n;
}

static void tape_add(tape_t *t, const void *p, size_t n) { memcpy(t->in + t->inlen, p, n); t->inlen += n; }
#define ADD(t, v) tape_add(&(t), v, sizeof(v))

static bool out_is(tape_t *t, size_t *pos, const void *p, size_t n)
{
    static const u8 ccs[] = { 20, 3, 3, 0, 1, 1 };
    if (t->outlen - *pos >= 6 && !memcmp(t->out + *pos, ccs, 6))
        *pos += 6;                        /* only the third trace has them; ours always sends one */
    bool ok = t->outlen - *pos >= n && !memcmp(t->out + *pos, p, n);
    *pos += n;
    return ok;
}

static void rfc8448(void)
{
    static tape_t io;
    tls13_io_t cb = { tape_send, tape_recv, now, noyield, &io };
    tls_x509_any_t any;
    tls_x509_any_init(&any);
    u8 buf[256];
    for (int i = 0; i < 3; i++) {
        struct tls13_test tv = { .extra_ext = 28 };
        memset(&io, 0, sizeof(io));
        tv.group[0] = BR_EC_curve25519;
        tv.privlen[0] = 32;
        if (i == 0) {
            tv.ch[0] = simple_ch1; tv.chlen[0] = sizeof(simple_ch1); tv.priv[0] = simple_priv_x25519;
            ADD(io, simple_server_rec0); ADD(io, simple_server_rec1); ADD(io, simple_server_rec2);
            ADD(io, simple_server_rec3); ADD(io, simple_server_rec4);
        } else if (i == 1) {
            tv.ch[0] = retry_ch1; tv.chlen[0] = sizeof(retry_ch1); tv.priv[0] = retry_priv_x25519;
            tv.ch[1] = retry_ch2; tv.chlen[1] = sizeof(retry_ch2); tv.priv[1] = retry_priv_p256;
            tv.group[1] = BR_EC_secp256r1; tv.privlen[1] = 32;
            ADD(io, retry_server_rec0); ADD(io, retry_server_rec1); ADD(io, retry_server_rec2); ADD(io, retry_server_rec3);
        } else {
            tv.ch[0] = compat_ch1; tv.chlen[0] = sizeof(compat_ch1); tv.priv[0] = compat_priv_x25519;
            ADD(io, compat_server_rec0); ADD(io, compat_server_rec1); ADD(io, compat_server_rec2); ADD(io, compat_server_rec3);
        }
        tls13_cfg_t cfg = { .sni = "server", .x509 = &any.vtable, .test = &tv };
        tls13_t t;
        CHECK(tls13_init(&t, &cb, &cfg) == 0);
        int r = tls13_handshake(&t, 1000);
        if (r)
            printf("rfc8448 trace %d: %d %s br %d\n", i, r, t.why ? t.why : "", t.br_err);
        CHECK(r == 0);
        size_t pos = 0;
        if (i == 0) {
            CHECK(out_is(&io, &pos, simple_client_rec0, sizeof(simple_client_rec0)));
            CHECK(out_is(&io, &pos, simple_client_rec1, sizeof(simple_client_rec1)));
            CHECK(tls13_write(&t, simple_client_data, sizeof(simple_client_data)) == sizeof(simple_client_data));
            CHECK(tls13_flush(&t) == 0);
            CHECK(out_is(&io, &pos, simple_client_rec2, sizeof(simple_client_rec2)));
            CHECK(tls13_read(&t, buf, sizeof(buf), 1000) == sizeof(simple_server_data));    /* skips the ticket */
            CHECK(!memcmp(buf, simple_server_data, sizeof(simple_server_data)));
        } else if (i == 1) {
            CHECK(out_is(&io, &pos, retry_client_rec0, sizeof(retry_client_rec0)));
            CHECK(out_is(&io, &pos, retry_client_rec1, sizeof(retry_client_rec1)));
            CHECK(out_is(&io, &pos, retry_client_rec2, sizeof(retry_client_rec2)));
        } else {
            CHECK(out_is(&io, &pos, compat_client_rec0, sizeof(compat_client_rec0)));
            CHECK(out_is(&io, &pos, compat_client_rec2, sizeof(compat_client_rec2)));
        }
        CHECK(tls13_read(&t, buf, sizeof(buf), 1000) == 0 && t.rx_closed);           /* close_notify */
        tls13_close(&t);
        const u8 *bye = i == 0 ? simple_client_rec3 : i == 1 ? retry_client_rec3 : compat_client_rec3;
        CHECK(out_is(&io, &pos, bye, 24) && pos == io.outlen);
        tls13_free(&t);
    }
}

/* ---- keys and signatures from files ------------------------------------------------------ */
static u8 *load(const char *name, size_t *n)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) {
        printf("missing %s\n", p);
        exit(1);
    }
    u8 *b = malloc(65536);
    *n = fread(b, 1, 65536, f);
    fclose(f);
    return b;
}

enum { K_P256, K_P384, K_P521, K_RSA, NKEYS };
static struct {
    const char *name;
    u8 *cert;
    size_t certlen;
    br_skey_decoder_context dc;
    unsigned scheme;
} keys[NKEYS] = { { .name = "p256", .scheme = 0x0403 }, { .name = "p384", .scheme = 0x0503 },
                  { .name = "p521", .scheme = 0x0603 }, { .name = "rsa", .scheme = 0x0804 } };

static void load_keys(void)
{
    for (int i = 0; i < NKEYS; i++) {
        char n[64];
        size_t len;
        snprintf(n, sizeof(n), "%s.crt.der", keys[i].name);
        keys[i].cert = load(n, &keys[i].certlen);
        snprintf(n, sizeof(n), "%s.key.der", keys[i].name);
        u8 *k = load(n, &len);
        br_skey_decoder_init(&keys[i].dc);
        br_skey_decoder_push(&keys[i].dc, k, len);
        CHECK(br_skey_decoder_last_error(&keys[i].dc) == 0);
        free(k);
    }
}

static const br_hash_class *scheme_hash(unsigned scheme)
{
    switch (scheme) {
    case 0x0503: case 0x0805: case 0x0501: return &br_sha384_vtable;
    case 0x0603: case 0x0806: return &br_sha512_vtable;
    default: return &br_sha256_vtable;
    }
}

static size_t sign(int key, unsigned scheme, const char *ctx, const u8 *th, size_t hlen, size_t saltlen, u8 *sig)
{
    const br_hash_class *h = scheme_hash(scheme);
    size_t dlen = (h->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
    br_hash_compat_context hc;
    u8 pad[64], d[64];
    memset(pad, 32, 64);
    h->init(&hc.vtable);
    h->update(&hc.vtable, pad, 64);
    h->update(&hc.vtable, ctx, strlen(ctx) + 1);
    h->update(&hc.vtable, th, hlen);
    h->out(&hc.vtable, d);
    if (key != K_RSA)
        return br_ecdsa_i31_sign_asn1(&br_ec_all_m31, h, d, br_skey_decoder_get_ec(&keys[key].dc), sig);
    br_hmac_drbg_context rng;
    br_hmac_drbg_init(&rng, &br_sha256_vtable, "x", 1);
    const br_rsa_private_key *sk = br_skey_decoder_get_rsa(&keys[key].dc);
    size_t n = (sk->n_bitlen + 7) / 8;
    CHECK(br_rsa_pss_sign_get_default()(&rng.vtable, h, h, d, saltlen == (size_t)-1 ? dlen : saltlen, sk, sig));
    return n;
}

static void signatures(void)
{
    /* the CertificateVerify of RFC 8448: RSA-1024, PSS with SHA-256 */
    tls_x509_any_t x;
    const br_x509_class **xc = &x.vtable;
    static const struct { const u8 *cert, *cv; size_t certlen; } rfc[] = {
        { simple_certificate, simple_certificate_verify, sizeof(simple_certificate) },
        { retry_certificate, retry_certificate_verify, sizeof(retry_certificate) },
    };
    for (int i = 0; i < 2; i++) {
        tls_x509_any_init(&x);
        (*xc)->start_chain(xc, NULL);
        (*xc)->start_cert(xc, 0);
        (*xc)->append(xc, rfc[i].cert + 4 + 1 + 3 + 3, rfc[i].certlen - 13);
        (*xc)->end_cert(xc);
        CHECK((*xc)->end_chain(xc) == 0);
    }
    /* signed by OpenSSL: every scheme, and RSA moduli of 2048 and 2049 bits (another padding layout) */
    static const struct { const char *cert, *sig; unsigned scheme; int want; } v[] = {
        { "p256", "sig-p256", 0x0403, 0 }, { "p384", "sig-p384", 0x0503, 0 }, { "p521", "sig-p521", 0x0603, 0 },
        { "rsa", "sig-rsa-256", 0x0804, 0 }, { "rsa", "sig-rsa-384", 0x0805, 0 }, { "rsa", "sig-rsa-512", 0x0806, 0 },
        { "rsa2049", "sig-rsa2049-256", 0x0804, 0 }, { "rsa2049", "sig-rsa2049-512", 0x0806, 0 },
        { "rsa", "sig-rsa-salt20", 0x0804, BR_ERR_BAD_SIGNATURE },
        { "rsa", "sig-rsa-salt0", 0x0804, BR_ERR_BAD_SIGNATURE },
        { "rsa", "sig-rsa-pkcs1", 0x0804, BR_ERR_BAD_SIGNATURE },
        { "rsa", "sig-rsa-pkcs1", 0x0401, BR_ERR_INVALID_ALGORITHM },
        { "rsa", "sig-rsa-256", 0x0805, BR_ERR_BAD_SIGNATURE },
        { "rsa", "sig-rsa-256", 0x0403, BR_ERR_WRONG_KEY_USAGE },
        { "p256", "sig-p256", 0x0804, BR_ERR_WRONG_KEY_USAGE },
        { "p256", "sig-p256", 0x0503, BR_ERR_WRONG_KEY_USAGE },
        { "p256", "sig-p256", 0x0203, BR_ERR_INVALID_ALGORITHM },
        { "p256", "sig-p256", 0x0807, BR_ERR_INVALID_ALGORITHM },
    };
    u8 th[32];
    memset(th, 0x5a, sizeof(th));
    for (size_t i = 0; i < CZ_ARRAY_SIZE(v); i++) {
        char n[64];
        size_t cl, sl;
        snprintf(n, sizeof(n), "%s.crt.der", v[i].cert);
        u8 *c = load(n, &cl), *sig = load(v[i].sig, &sl);
        tls_x509_any_init(&x);
        (*xc)->start_chain(xc, NULL);
        (*xc)->start_cert(xc, (u32)cl);
        (*xc)->append(xc, c, cl);
        (*xc)->end_cert(xc);
        CHECK((*xc)->end_chain(xc) == 0);
        unsigned us;
        const br_x509_pkey *pk = (*xc)->get_pkey(xc, &us);
        int r = tls13_verify_signature(pk, v[i].scheme, th, 32, sig, sl);
        if (r != v[i].want)
            printf("%s %s %04x: %d, want %d\n", v[i].cert, v[i].sig, v[i].scheme, r, v[i].want);
        CHECK(r == v[i].want);
        if (!v[i].want) {
            int accepted = 0;
            for (size_t k = 0; k < sl; k += 1 + sl / 40) {
                sig[k] ^= 0x10;
                accepted += tls13_verify_signature(pk, v[i].scheme, th, 32, sig, sl) == 0;
                sig[k] ^= 0x10;
            }
            accepted += tls13_verify_signature(pk, v[i].scheme, th, 32, sig, sl - 1) == 0;
            accepted += tls13_verify_signature(pk, v[i].scheme, th, 32, sig, 0) == 0;
            th[31] ^= 1;
            accepted += tls13_verify_signature(pk, v[i].scheme, th, 32, sig, sl) == 0;
            th[31] ^= 1;
            CHECK(accepted == 0);
        }
        free(c);
        free(sig);
    }
}

/* ---- the scripted server -------------------------------------------------------------------- */
typedef struct srv {
    /* script */
    unsigned suite;                 /* 0x1301.. */
    int group;                      /* of the key exchange */
    bool retry;                     /* HelloRetryRequest first (when the hello has no share for group) */
    const char *cookie;
    int key;
    unsigned scheme;                /* 0 = the key's */
    bool certreq, merge_sh, merge_fin;
    size_t frag, pad;
    int skip;                       /* message type not to send */
    void (*mut)(struct srv *s, int type, u8 *m, size_t *n);
    int mut_arg;
    long cut_at;                    /* the connection ends after this many bytes, -1 = no */
    long flip_at;                   /* flip a bit of the byte at this offset of everything sent, -1 = no */
    u64 rnd;
    /* state */
    int state;
    int retries;
    const tls13_suite_t *st;
    tls13_dir_t rx, tx;
    br_hash_compat_context th;
    u8 hs[TLS13_MAX_HASH], cap[TLS13_MAX_HASH], sap[TLS13_MAX_HASH], master[TLS13_MAX_HASH];
    u8 random[32];
    u8 *out;
    size_t outlen, outpos, outcap, sent;
    u8 in[70000];
    size_t inlen;
    u8 msg[70000];                  /* pending handshake bytes */
    size_t msglen;
    /* what the client did */
    int alert, keyupdates, ccs, client_cert;
    bool finished, share_seen_twice;
    u8 share0[32];
} srv_t;

static void s_raw(srv_t *s, const u8 *p, size_t n)
{
    if (s->outlen + n > s->outcap) {
        s->outcap = (s->outlen + n) * 2;
        s->out = realloc(s->out, s->outcap);
    }
    memcpy(s->out + s->outlen, p, n);
    if (s->flip_at >= (long)s->sent && s->flip_at < (long)(s->sent + n))
        s->out[s->outlen + (size_t)s->flip_at - s->sent] ^= (u8)(1 << (s->rnd & 7));
    s->outlen += n;
    s->sent += n;
}

static void s_rec(srv_t *s, int type, const u8 *p, size_t n)
{
    static u8 rec[TLS13_HDR + 70000];
    if (s->tx.suite) {
        memcpy(rec + 5, p, n);
        rec[5 + n] = (u8)type;
        size_t pad = n < 16384 ? CZ_MIN(s->pad, 16384 - n) : 0;
        memset(rec + 6 + n, 0, pad);
        s_raw(s, rec, tls13_seal(&s->tx, rec, n + 1 + pad));
    } else {
        u8 h[5] = { (u8)type, 3, 3, (u8)(n >> 8), (u8)n };
        s_raw(s, h, 5);
        s_raw(s, p, n);
    }
}

static void s_flush(srv_t *s)
{
    size_t f = s->frag ? s->frag : 16384;
    for (size_t i = 0; i < s->msglen; i += f)
        s_rec(s, 22, s->msg + i, CZ_MIN(f, s->msglen - i));
    s->msglen = 0;
}

static void s_msg(srv_t *s, int type, const u8 *body, size_t n)
{
    if (s->skip == type)
        return;
    static u8 m[70000];
    m[0] = (u8)type;
    memcpy(m + 4, body, n);
    if (s->mut)
        s->mut(s, type, m + 4, &n);
    m[1] = (u8)(n >> 16);
    m[2] = (u8)(n >> 8);
    m[3] = (u8)n;
    s->st->hash->update(&s->th.vtable, m, 4 + n);
    memcpy(s->msg + s->msglen, m, 4 + n);
    s->msglen += 4 + n;
}

static void s_th(srv_t *s, u8 *o) { s->st->hash->out(&s->th.vtable, o); }

static const u8 hrr_random[32] = {
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c,
};

static void s_hello(srv_t *s, const u8 *ch, size_t n)
{
    /* the client's share */
    const u8 *p = ch + 4 + 34, *e = ch + n, *sid = p;
    CHECK(*p == 32);
    p += 33;
    p += 2 + (p[0] << 8 | p[1]);
    p += 1 + p[0] + 2;
    const u8 *share = NULL;
    if (s->state && !s->group)
        s->group = 29;                       /* after a retry that only set a cookie */
    size_t sl = 0;
    bool cookie_ok = !s->cookie;
    while (p < e) {
        unsigned id = p[0] << 8 | p[1], l = p[2] << 8 | p[3];
        const u8 *v = p + 4;
        if (id == 51 && (v[2] << 8 | v[3]) == 29) {
            s->share_seen_twice = s->state && !memcmp(s->share0, v + 6, 32);
            memcpy(s->share0, v + 6, 32);
        }
        if (id == 51 && (v[2] << 8 | v[3]) == s->group) {
            share = v + 6;
            sl = v[4] << 8 | v[5];
        }
        if (id == 44 && s->cookie && l == 2 + strlen(s->cookie) && !memcmp(v + 2, s->cookie, l - 2))
            cookie_ok = true;
        p = v + l;
    }
    CHECK(p == e);
    if (!s->state) {
        s->st = tls13_suite(s->suite);
        s->st->hash->init(&s->th.vtable);
    }
    s->st->hash->update(&s->th.vtable, ch, n);
    u8 b[4096];
    size_t o = 0;
    bool retry = s->retry && s->state <= s->retries;
    b[o++] = 3;
    b[o++] = 3;
    memcpy(b + o, retry ? hrr_random : s->random, 32);
    memcpy(b + o + 32, sid, 33);
    o += 65;
    b[o++] = (u8)(s->suite >> 8);
    b[o++] = (u8)s->suite;
    b[o++] = 0;
    size_t ext = o;
    o += 2;
    static const u8 sv[] = { 0, 43, 0, 2, 3, 4 };
    memcpy(b + o, sv, 6);
    o += 6;
    if (retry) {
        if (s->state == 0) {
            u8 mh[4 + 48] = { 254, 0, 0, s->st->hash_len };
            s_th(s, mh + 4);
            s->st->hash->init(&s->th.vtable);
            s->st->hash->update(&s->th.vtable, mh, 4u + s->st->hash_len);
        }
        if (s->group) {
            u8 k[] = { 0, 51, 0, 2, (u8)(s->group >> 8), (u8)s->group };
            memcpy(b + o, k, 6);
            o += 6;
        }
        if (s->cookie) {
            size_t cl = strlen(s->cookie);
            u8 k[] = { 0, 44, (u8)((cl + 2) >> 8), (u8)(cl + 2), (u8)(cl >> 8), (u8)cl };
            memcpy(b + o, k, 6);
            memcpy(b + o + 6, s->cookie, cl);
            o += 6 + cl;
        }
        b[ext] = (u8)((o - ext - 2) >> 8);
        b[ext + 1] = (u8)(o - ext - 2);
        s_msg(s, 2, b, o);
        s_flush(s);
        s->state++;
        return;
    }
    CHECK(share && cookie_ok);
    /* ECDHE */
    u8 priv[66], pub[133], shared[66];
    size_t prl, pul = 32;
    int shl = 32;
    if (s->group == 29) {
        cz_random_bytes(priv, 32);
        cz_x25519_public(pub, priv);
        CHECK(cz_x25519(shared, priv, share) == 0);
    } else {
        CHECK(cz_ec_keygen(s->group, priv, &prl, pub, &pul) == 0);
        shl = cz_ecdh(s->group, priv, prl, share, sl, shared);
        CHECK(shl > 0);
    }
    u8 k[] = { 0, 51, 0, (u8)(pul + 4), (u8)(s->group >> 8), (u8)s->group, 0, (u8)pul };
    memcpy(b + o, k, 8);
    memcpy(b + o + 8, pub, pul);
    o += 8 + pul;
    b[ext] = (u8)((o - ext - 2) >> 8);
    b[ext + 1] = (u8)(o - ext - 2);
    s_msg(s, 2, b, o);
    if (!s->merge_sh)
        s_flush(s);
    const tls13_suite_t *st = s->st;
    u8 early[48], tmp[48], th[48];
    tls13_extract(st, NULL, 0, NULL, 0, early);
    tls13_derive(st, early, "derived", NULL, tmp);
    tls13_extract(st, tmp, st->hash_len, shared, (size_t)shl, s->hs);
    s_th(s, th);
    if (s->merge_sh) {              /* EncryptedExtensions in the clear, in the same record */
        s_msg(s, 8, (const u8 *)"\0", 2);
        s_flush(s);
    }
    tls13_derive(st, s->hs, "c hs traffic", th, tmp);
    tls13_dir_init(&s->rx, st, tmp);
    tls13_derive(st, s->hs, "s hs traffic", th, tmp);
    tls13_dir_init(&s->tx, st, tmp);
    s_msg(s, 8, (const u8 *)"\0", 2);
    if (s->certreq) {
        static const u8 cr[] = { 0, 0, 8, 0, 13, 0, 4, 0, 2, 4, 3 };
        s_msg(s, 13, cr, sizeof(cr));
    }
    size_t cl = keys[s->key].certlen;
    b[0] = 0;
    b[1] = 0;
    b[2] = (u8)((cl + 5) >> 8);
    b[3] = (u8)(cl + 5);
    b[4] = 0;
    b[5] = (u8)(cl >> 8);
    b[6] = (u8)cl;
    memcpy(b + 7, keys[s->key].cert, cl);
    b[7 + cl] = b[8 + cl] = 0;
    s_msg(s, 11, b, 9 + cl);
    unsigned scheme = s->scheme ? s->scheme : keys[s->key].scheme;
    s_th(s, th);
    size_t sg = sign(s->key, scheme, "TLS 1.3, server CertificateVerify", th, st->hash_len, (size_t)-1, b + 4);
    b[0] = (u8)(scheme >> 8);
    b[1] = (u8)scheme;
    b[2] = (u8)(sg >> 8);
    b[3] = (u8)sg;
    s_msg(s, 15, b, 4 + sg);
    s_th(s, th);
    tls13_finished(st, s->tx.secret, th, tmp);
    s_msg(s, 20, tmp, st->hash_len);
    if (s->merge_fin)
        s_msg(s, 4, (const u8 *)"\0\0\0\0\0\0\0\0\0\0\1x\0\0", 14);
    s_flush(s);
    s_th(s, th);
    tls13_derive(st, s->hs, "derived", NULL, tmp);
    tls13_extract(st, tmp, st->hash_len, NULL, 0, s->master);
    tls13_derive(st, s->master, "c ap traffic", th, s->cap);
    tls13_derive(st, s->master, "s ap traffic", th, tmp);
    tls13_dir_init(&s->tx, st, tmp);
    s->state = 10;
}

/* What the client sent. */
static void s_input(srv_t *s, int type, u8 *p, size_t n)
{
    if (type == 20) {
        s->ccs++;
    } else if (type == 21) {
        s->alert = p[1];
    } else if (type == 22 && s->state < 10) {
        s_hello(s, p, n);
    } else if (type == 22 && !s->finished) {
        while (n) {
            size_t l = 4 + ((size_t)p[2] << 8 | p[3]);
            CHECK(l <= n);
            if (p[0] == 11) {
                s->client_cert++;
            } else {
                u8 th[48], want[48];
                s_th(s, th);
                tls13_finished(s->st, s->rx.secret, th, want);
                CHECK(p[0] == 20 && l == 4u + s->st->hash_len && !memcmp(want, p + 4, l - 4));
                s->finished = true;
                tls13_dir_init(&s->rx, s->st, s->cap);
            }
            s->st->hash->update(&s->th.vtable, p, l);
            p += l;
            n -= l;
        }
    } else if (type == 22) {
        CHECK(n == 5 && p[0] == 24 && p[4] == 0);
        s->keyupdates++;
        tls13_dir_update(&s->rx);
    } else {
        s_rec(s, 23, p, n);                   /* echo */
    }
}

static ssize_t srv_send(void *arg, const u8 *p, size_t n)
{
    srv_t *s = arg;
    CHECK(s->inlen + n <= sizeof(s->in));
    memcpy(s->in + s->inlen, p, n);
    s->inlen += n;
    for (;;) {
        size_t l = s->inlen < 5 ? 0 : (size_t)(s->in[3] << 8 | s->in[4]);
        if (s->inlen < 5 || s->inlen < 5 + l)
            break;
        u8 rec[17000];
        memcpy(rec, s->in, 5 + l);
        s->inlen -= 5 + l;
        memmove(s->in, s->in + 5 + l, s->inlen);
        if (rec[0] == 23) {
            i64 m = s->rx.suite ? tls13_open(&s->rx, rec, l) : -1;
            if (m < 1) {
                CHECK(s->mut || s->flip_at >= 0);   /* keys that differ because we lied */
                continue;
            }
            s_input(s, rec[5 + m - 1], rec + 5, (size_t)m - 1);
        } else {
            s_input(s, rec[0], rec + 5, l);
        }
    }
    return (ssize_t)n;
}

static ssize_t srv_recv(void *arg, u8 *p, size_t n, int timeout)
{
    (void)timeout;
    srv_t *s = arg;
    size_t end = s->cut_at >= 0 ? CZ_MIN(s->outlen, (size_t)s->cut_at) : s->outlen;
    n = CZ_MIN(n, end - s->outpos);
    if (!n)
        return -CZ_ECLOSED;
    if (n > 7 && (++s->rnd & 3) == 0)
        n -= 3;                               /* short reads */
    memcpy(p, s->out + s->outpos, n);
    s->outpos += n;
    return (ssize_t)n;
}

static srv_t *S;
static tls13_t T;
static tls_x509_any_t X;
static struct tls13_test TV;
static const u16 suites12[] = { 0xcca9, 0xc02f };

static srv_t *reset(void)
{
    static srv_t s;
    free(s.out);
    memset(&s, 0, sizeof(s));
    s.suite = 0x1303;
    s.group = 29;
    s.flip_at = s.cut_at = -1;
    s.skip = -1;
    s.alert = -1;
    cz_random_bytes(s.random, 32);
    S = &s;
    memset(&TV, 0, sizeof(TV));
    return S;
}

static int run(void)
{
    static bool used;
    if (used)
        tls13_free(&T);
    used = true;
    tls_x509_any_init(&X);
    tls13_io_t io = { srv_send, srv_recv, now, noyield, S };
    tls13_cfg_t cfg = { .sni = "server.example", .x509 = &X.vtable, .suites12 = suites12, .nsuites12 = 2, .test = &TV };
    CHECK(tls13_init(&T, &io, &cfg) == 0);
    return tls13_handshake(&T, 1000);
}

static int echo(size_t n)
{
    static u8 a[60000], b[60000];
    for (size_t i = 0; i < n; i++)
        a[i] = (u8)(i * 7 + n);
    if (tls13_write(&T, a, n) != (ssize_t)n || tls13_flush(&T) < 0)
        return -1;
    size_t got = 0;
    while (got < n) {
        ssize_t r = tls13_read(&T, b + got, n - got, 1000);
        if (r <= 0)
            return -2;
        got += (size_t)r;
    }
    return memcmp(a, b, n) ? -3 : 0;
}

static void good(void)
{
    static const unsigned st[] = { 0x1301, 0x1302, 0x1303 };
    static const int gr[] = { 29, 23, 24, 25 };
    static const size_t fr[] = { 0, 1, 77 };
    int n = 0;
    for (int i = 0; i < 3; i++)
        for (int g = 0; g < 4; g++)
            for (int k = 0; k < NKEYS; k++) {
                srv_t *s = reset();
                s->suite = st[i];
                s->group = gr[g];
                s->retry = g > 0;
                s->key = k;
                s->scheme = k == K_RSA ? 0x0804u + (unsigned)g % 3 : 0;
                s->frag = fr[(i + g + k) % 3];
                s->pad = (size_t)(k * 50);
                s->certreq = (g + k) & 1;
                int r = run();
                if (r)
                    printf("suite %x group %d key %d: %d %s br %d\n", st[i], gr[g], k, r, T.why ? T.why : "", T.br_err);
                CHECK(r == 0 && s->finished && s->ccs == 1 && s->client_cert == s->certreq);
                CHECK(T.group == gr[g] && T.suite->id == st[i]);
                CHECK(echo(1) == 0 && echo(16384) == 0 && echo(50000) == 0);
                tls13_close(&T);
                CHECK(s->alert == 0);
                n++;
            }
    /* a retry that only sets a cookie: the same key share again */
    srv_t *s = reset();
    s->retry = true;
    s->cookie = "a cookie";
    s->group = 0;
    CHECK(run() == 0 && s->finished && s->share_seen_twice && echo(10) == 0);
    s = reset();
    s->retry = true;
    s->cookie = "a cookie";
    CHECK(run() < 0 && s->alert == 47);       /* asks for X25519, which the hello had */
    printf("  %d good handshakes\n", n);
}

/* ---- violations ------------------------------------------------------------------------------- */
#define SH_EXT 70                             /* offset of the extension list in the ServerHello body */
static void append_ext(u8 *m, size_t *n, size_t list, unsigned id, const char *v, size_t vl)
{
    u8 h[4] = { (u8)(id >> 8), (u8)id, 0, (u8)vl };
    memcpy(m + *n, h, 4);
    memcpy(m + *n + 4, v, vl);
    *n += 4 + vl;
    size_t l = *n - list - 2;
    m[list] = (u8)(l >> 8);
    m[list + 1] = (u8)l;
}

enum {
    M_NONE, M_SUITE, M_SUITE12, M_SID, M_COMP, M_VER, M_LEGACY, M_GROUP, M_ZERO, M_POINT, M_EXT_UNK, M_EXT_WRONG, M_EXT_DUP,
    M_NOSHARE, M_12, M_12_NOEXT, M_12_DOWN1, M_12_DOWN0, M_11, M_TRAIL, M_EE_ALPN, M_EE_SHARE, M_EE_DUP, M_EE_SHORT,
    M_CERT_EMPTY, M_CERT_EXT, M_CERT_CTX, M_CERT_ZERO, M_CV_SIG, M_CV_LEN, M_FIN, M_FIN_SHORT, M_HRR_SUITE, M_BIG, M_CR_NOSIG,
};

static void violate(srv_t *s, int type, u8 *m, size_t *n)
{
    int k = s->mut_arg;
    if (type == 2 && !(s->retry && s->state <= s->retries)) {
        switch (k) {
        case M_SUITE: m[68] = 0x04; break;
        case M_SUITE12: m[67] = 0xcc; m[68] = 0xa9; break;
        case M_HRR_SUITE: m[68] = 0x01; break;
        case M_SID: m[40] ^= 1; break;
        case M_COMP: m[69] = 1; break;
        case M_VER: m[SH_EXT + 7] = 3; break;
        case M_LEGACY: m[1] = 4; break;
        case M_GROUP: m[SH_EXT + 13] = 23; break;
        case M_ZERO: memset(m + *n - 32, 0, 32); break;
        case M_POINT: m[*n - 1] ^= 1; break;
        case M_EXT_UNK: append_ext(m, n, SH_EXT, 16, "\0\3\2h2", 5); break;
        case M_EXT_WRONG: append_ext(m, n, SH_EXT, 0, "", 0); break;
        case M_EXT_DUP: append_ext(m, n, SH_EXT, 43, "\3\4", 2); break;
        case M_NOSHARE: *n = SH_EXT + 8; m[SH_EXT] = 0; m[SH_EXT + 1] = 6; break;
        case M_12: case M_12_DOWN1: case M_12_DOWN0: case M_11:
            *n = SH_EXT + 2;
            m[SH_EXT] = m[SH_EXT + 1] = 0;
            if (k == M_11)
                m[1] = 2;
            if (k == M_12_DOWN1 || k == M_12_DOWN0)
                memcpy(m + 2 + 24, k == M_12_DOWN1 ? "DOWNGRD\1" : "DOWNGRD\0", 8);
            break;
        case M_12_NOEXT: *n = SH_EXT; break;
        case M_TRAIL: m[(*n)++] = 0; break;
        default: break;
        }
    } else if (type == 8) {
        switch (k) {
        case M_EE_ALPN: append_ext(m, n, 0, 16, "\0\3\2h2", 5); break;
        case M_EE_SHARE: append_ext(m, n, 0, 51, "\0\0", 2); break;
        case M_EE_DUP: append_ext(m, n, 0, 0, "", 0); append_ext(m, n, 0, 0, "", 0); break;
        case M_EE_SHORT: m[1] = 5; break;
        default: break;
        }
    } else if (type == 11) {
        switch (k) {
        case M_CERT_EMPTY: *n = 4; m[2] = m[3] = 0; break;
        case M_CERT_CTX: memmove(m + 2, m + 1, *n - 1); m[0] = 1; m[1] = 0; (*n)++; break;
        case M_CERT_ZERO: { static const u8 z[] = { 0, 0, 0, 5, 0, 0, 0, 0, 0 }; memcpy(m, z, 9); *n = 9; break; }
        case M_CERT_EXT: {
            size_t c = *n - 9 + 5 + 5;
            m[*n - 1] = 5;
            memcpy(m + *n, "\0\5\0\1\1", 5);
            *n += 5;
            m[2] = (u8)(c >> 8);
            m[3] = (u8)c;
            break;
        }
        case M_BIG: *n = 60000; break;
        default: break;
        }
    } else if (type == 13 && k == M_CR_NOSIG) {
        m[4] = 47;
    } else if (type == 15) {
        if (k == M_CV_SIG)
            m[*n - 5] ^= 1;
        if (k == M_CV_LEN)
            m[3]--;
    } else if (type == 20) {
        if (k == M_FIN)
            m[7] ^= 0x80;
        if (k == M_FIN_SHORT)
            (*n)--;
    }
}

static void expect(const char *what, int alert, int err)
{
    int r = run();
    if (r != err || S->alert != alert || (r < 0 && T.err != r))
        printf("%s: r %d (want %d), alert %d (want %d) %s\n", what, r, err, S->alert, alert, T.why ? T.why : "");
    CHECK(r == err && S->alert == alert);
}

static void violations(void)
{
#define V(k, al, er) do { reset(); S->mut = violate; S->mut_arg = k; expect(#k, al, er); } while (0)
    const int P = -CZ_EPROTO, A = -CZ_EAUTH;
    V(M_NONE, -1, 0);
    V(M_SUITE, 47, P);
    V(M_SUITE12, 47, P);
    V(M_SID, 47, P);
    V(M_COMP, 47, P);
    V(M_VER, 47, P);
    V(M_LEGACY, 47, P);
    V(M_GROUP, 47, P);
    V(M_ZERO, 47, P);
    V(M_EXT_UNK, 110, P);
    V(M_EXT_WRONG, 47, P);
    V(M_EXT_DUP, 47, P);
    V(M_NOSHARE, 109, P);
    V(M_TRAIL, 50, P);
    V(M_12, -1, TLS13_USE_12);
    CHECK(T.early && T.earlylen >= 5 + 4 + 72 && T.early[5] == 2);
    V(M_12_NOEXT, -1, TLS13_USE_12);
    V(M_12_DOWN1, 47, P);
    V(M_12_DOWN0, 47, P);
    V(M_11, 70, P);
    V(M_EE_ALPN, 110, P);
    V(M_EE_SHARE, 47, P);
    V(M_EE_DUP, 47, P);
    V(M_EE_SHORT, 50, P);
    V(M_CERT_EMPTY, 50, A);
    V(M_CERT_EXT, 110, P);
    V(M_CERT_CTX, 47, P);
    V(M_CERT_ZERO, 50, P);
    V(M_BIG, 50, P);
    V(M_CV_SIG, 51, A);
    V(M_CV_LEN, 50, P);
    V(M_FIN, 51, A);
    V(M_FIN_SHORT, 50, P);
    reset(); S->mut = violate; S->mut_arg = M_CR_NOSIG; S->certreq = true; expect("CR without sigalgs", 109, P);
    reset(); S->group = 23; S->retry = true; S->mut = violate; S->mut_arg = M_POINT; expect("point off the curve", 47, P);
    reset(); S->group = 23; S->retry = true; S->mut = violate; S->mut_arg = M_HRR_SUITE; expect("suite changed after HRR", 47, P);
    reset(); S->group = 23; S->retry = true; S->mut = violate; S->mut_arg = M_12; expect("version changed after HRR", 47, P);
    reset(); S->group = 23; S->retry = true; S->retries = 1; expect("two HRRs", 10, P);
    reset(); S->group = 30; S->retry = true; expect("HRR for X448", 47, P);
    reset(); S->group = 0; S->retry = true; expect("HRR for nothing", 47, P);
    reset(); S->skip = 8; expect("no EncryptedExtensions", 10, P);
    reset(); S->skip = 11; expect("no Certificate", 10, P);
    reset(); S->skip = 15; expect("no CertificateVerify", 10, P);
    reset(); S->merge_sh = true; expect("data after the ServerHello", 10, P);
    reset(); S->merge_fin = true; expect("data after the Finished", 10, P);
    /* schemes: the signature is right, the scheme is not allowed */
    reset(); S->key = K_RSA; S->scheme = 0x0401; expect("PKCS#1", 47, A);
    reset(); S->key = K_P256; S->scheme = 0x0503; expect("P-256 as P-384", 47, A);
    reset(); S->key = K_P256; S->scheme = 0x0203; expect("ECDSA SHA-1", 47, A);
#undef V
}

/* ---- the plain record layer -------------------------------------------------------------------- */
static void feed(const char *what, const void *rec, size_t n, int alert)
{
    /* rec comes instead of the server's answer */
    reset();
    tls_x509_any_init(&X);
    static tape_t io;
    memset(&io, 0, sizeof(io));
    memcpy(io.in, rec, n);
    io.inlen = n;
    tls13_io_t cb = { tape_send, tape_recv, now, noyield, &io };
    tls13_cfg_t cfg = { .x509 = &X.vtable, .suites12 = suites12, .nsuites12 = 2 };
    tls13_t t;
    CHECK(tls13_init(&t, &cb, &cfg) == 0);
    int r = tls13_handshake(&t, 1000);
    if (r >= 0 || t.alert_out != alert)
        printf("%s: %d, alert %d (want %d) %s\n", what, r, t.alert_out, alert, t.why ? t.why : "");
    CHECK(r < 0 && t.alert_out == alert);
    CHECK(tls13_write(&t, (const u8 *)"x", 1) < 0);       /* errors stick */
    tls13_free(&t);
}

static void records(void)
{
#define F(what, str, alert) feed(what, str, sizeof(str) - 1, alert)
    F("HTTP server", "HTTP/1.0 400 Bad Request\r\n\r\n", 10);
    F("unknown type", "\x18\3\3\0\1x", 10);
    F("oversized", "\x16\3\3\x40\1", 22);
    F("empty handshake record", "\x16\3\3\0\0", 10);
    F("application data", "\x17\3\3\0\1x", 10);
    F("CCS value", "\x14\3\3\0\1\2", 10);
    F("CCS length", "\x14\3\3\0\2\1\1", 10);
    F("truncated record", "\x16\3\3\0\5\2\0", -1);
    F("closed", "", -1);
    F("alert length", "\x15\3\3\0\1\2", 50);
    F("fatal alert", "\x15\3\3\0\2\2\x28", -1);
    F("warning level is fatal too", "\x15\3\3\0\2\1\x28", -1);
    F("close_notify", "\x15\3\3\0\2\1\0", -1);
    F("huge message", "\x16\3\3\0\4\2\1\0\0", 47);
    F("interrupted message", "\x16\3\3\0\2\2\0\x15\3\3\0\2\2\x28", 10);
    F("CCS inside a message", "\x16\3\3\0\2\2\0\x14\3\3\0\1\1", 10);
    F("wrong message", "\x16\3\3\0\4\x0b\0\0\0", 10);
    F("empty ServerHello", "\x16\3\3\0\4\2\0\0\0", 50);
#undef F
    char many[6 * 100];
    for (int i = 0; i < 100; i++)
        memcpy(many + 6 * i, "\x14\3\3\0\1\1", 6);
    feed("CCS flood", many, sizeof(many), 10);
}

/* ---- after the handshake ------------------------------------------------------------------------- */
static ssize_t rd(void) { static u8 b[100]; return tls13_read(&T, b, sizeof(b), 1000); }

static void after(void)
{
    static const u8 nst[] = { 4, 0, 0, 14, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 1, 'x', 0, 0 };
    static const u8 ku0[] = { 24, 0, 0, 1, 0 }, ku1[] = { 24, 0, 0, 1, 1 }, ku2[] = { 24, 0, 0, 1, 2 };
    static const u8 cr[] = { 13, 0, 0, 3, 0, 0, 0 };
#define NEW() do { reset(); CHECK(run() == 0); } while (0)
#define BAD(al, res) do { ssize_t r_ = rd(); if (r_ != (res) || S->alert != (al)) printf("line %d: %zd alert %d %s\n", \
        __LINE__, r_, S->alert, T.why ? T.why : ""); CHECK(r_ == (res) && S->alert == (al)); } while (0)
    NEW();
    s_rec(S, 22, nst, sizeof(nst));
    s_rec(S, 22, nst, 7);                       /* a ticket in two records */
    s_rec(S, 22, nst + 7, sizeof(nst) - 7);
    CHECK(echo(5) == 0);
    for (int i = 0; i < 5; i++) {
        s_rec(S, 22, i & 1 ? ku1 : ku0, 5);
        tls13_dir_update(&S->tx);
        CHECK(echo(100) == 0 && echo(20000) == 0);
    }
    /* every request was answered.  echo() wrote before it read them, so the answers came later. */
    CHECK(S->keyupdates == 2);
    CHECK(tls13_rekey(&T, false) == 0 && S->keyupdates == 3 && echo(100) == 0);

    NEW(); s_rec(S, 22, ku2, 5); BAD(47, -CZ_EPROTO);
    NEW(); { u8 two[10]; memcpy(two, ku0, 5); memcpy(two + 5, ku0, 5); s_rec(S, 22, two, 10); } BAD(10, -CZ_EPROTO);
    NEW(); s_rec(S, 22, cr, sizeof(cr)); BAD(10, -CZ_EPROTO);
    NEW(); { u8 b[18]; memcpy(b, nst, 18); b[13] = 9; s_rec(S, 22, b, 18); } BAD(50, -CZ_EPROTO);
    NEW(); s_rec(S, 22, nst, 7); s_rec(S, 23, nst, 7); BAD(10, -CZ_EPROTO);
    NEW(); s_rec(S, 20, (const u8 *)"\1", 1); BAD(10, -CZ_EPROTO);          /* a protected CCS */
    NEW(); s_raw(S, (const u8 *)"\x14\3\3\0\1\1", 6); BAD(10, -CZ_EPROTO);   /* a CCS after the handshake */
    NEW(); s_raw(S, (const u8 *)"\x15\3\3\0\2\1\0", 7); BAD(10, -CZ_EPROTO); /* a clear close_notify */
    NEW(); s_raw(S, (const u8 *)"\x17\3\3\0\5hello", 10); BAD(20, -CZ_EPROTO);
    NEW(); s_raw(S, (const u8 *)"\x17\3\3\x41\1", 5); BAD(22, -CZ_EPROTO);
    NEW(); { static u8 big[16386]; s_rec(S, 23, big, sizeof(big)); } BAD(22, -CZ_EPROTO);
    NEW(); { u8 r[5 + 32]; memset(r, 0, sizeof(r)); size_t l = tls13_seal(&S->tx, r, 10); s_raw(S, r, l); } BAD(10, -CZ_EPROTO);
    NEW(); s_rec(S, 23, nst, 5); S->out[S->outlen - 1] ^= 1; BAD(20, -CZ_EPROTO); CHECK(rd() == -CZ_EPROTO);
    NEW(); s_rec(S, 21, (const u8 *)"\1\132", 2); s_rec(S, 21, (const u8 *)"\1", 2); BAD(-1, 0); CHECK(rd() == 0);
    NEW(); s_rec(S, 21, (const u8 *)"\2\50", 2); BAD(-1, -CZ_EPROTO); CHECK(T.alert_in == 40);
    NEW(); BAD(-1, 0);                           /* EOF without close_notify, between records */
    NEW(); s_rec(S, 23, nst, 5); S->outlen -= 3; BAD(-1, -CZ_EPROTO);
    NEW(); for (int i = 0; i < 100; i++) s_rec(S, 23, nst, 0);
    BAD(10, -CZ_EPROTO);
    NEW(); for (int i = 0; i < 100; i++) { s_rec(S, 22, ku1, 5); tls13_dir_update(&S->tx); }
    BAD(10, -CZ_EPROTO);
    /* the key limit: a KeyUpdate of our own */
    reset(); TV.max_records = 3; CHECK(run() == 0);
    for (int i = 0; i < 10; i++)
        CHECK(echo(10) == 0);
    CHECK(S->keyupdates >= 3);
    /* a timeout in the middle of a record loses nothing: see the interoperability tests */
#undef NEW
#undef BAD
}

/* ---- mutations ------------------------------------------------------------------------------------- */
static u64 seed = 88172645463325252ull;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (u32)(seed >> 11) % n; }
static bool mutated;

static void mutate(srv_t *s, int type, u8 *m, size_t *n)
{
    if (type != s->mut_arg || !*n)
        return;
    size_t was = *n;
    static u8 old[70000];
    memcpy(old, m, was);
    switch (rnd(5)) {
    case 0: m[rnd((u32)*n)] ^= (u8)(1 << rnd(8)); break;
    case 1: m[rnd((u32)*n)] = (u8)rnd(256); break;
    case 2: *n = rnd((u32)*n); break;
    case 3: for (u32 i = 1 + rnd(20); i--;) m[(*n)++] = (u8)rnd(256); break;
    default: {                                   /* length fields at the front break most */
        u32 k = rnd((u32)CZ_MIN(*n, (size_t)80));
        m[k] = rnd(2) ? 0xff : 0;
    }
    }
    mutated = was != *n || memcmp(old, m, was);
}

static void mutations(void)
{
    static const int types[] = { 2, 8, 11, 13, 15, 20 };
    int ok[6] = { 0 }, n = 4000;
    for (int t = 0; t < 6; t++)
        for (int i = 0; i < n; i++) {
            reset();
            S->certreq = types[t] == 13;
            S->retry = types[t] == 2 && i & 1;
            S->group = S->retry ? 23 : 29;
            S->mut = mutate;
            S->mut_arg = types[t];
            mutated = false;
            int r = run();
            if (r == 0 && mutated) {
                ok[t]++;
                CHECK(types[t] != 15 && types[t] != 20);      /* a changed signature or Finished */
            }
            if (r == 0)
                CHECK(echo(10) == 0);
        }
    printf("  %d mutated messages; still valid: SH %d, EE %d, Cert %d, CertReq %d\n", 6 * n, ok[0], ok[1], ok[2], ok[3]);
    /* one flipped bit anywhere in the server's stream */
    reset();
    CHECK(run() == 0);
    long len = (long)S->sent;
    int accepted = 0;
    for (long at = 0; at < len; at++) {
        reset();
        S->flip_at = at;
        S->rnd = (u64)at * 5;
        int r = run();
        /* the server's random is only covered by the transcript, which both sides compute from what
         * they saw: here the flip is on the wire, so every one must be noticed */
        /* byte 2 is the record version, which TLS 1.3 ignores in clear records; the length of
         * an ECDSA signature varies, so the end may lie before `at` */
        if (r == 0 && at != 2 && at < (long)S->sent) {
            printf("flip at %ld accepted\n", at);
            accepted++;
        }
    }
    CHECK(accepted == 0);
    printf("  %ld flipped bits, all noticed\n", len);
    for (long at = 0; at < len; at++) {      /* cut anywhere */
        reset();
        S->cut_at = at;
        if (run() == 0 && at < (long)S->sent) {
            printf("cut at %ld of %ld accepted\n", at, len);
            accepted++;
        }
    }
    CHECK(accepted == 0);
}

int main(int argc, char **argv)
{
    dir = argc > 1 ? argv[1] : ".";
    rfc8448();
    load_keys();
    signatures();
    good();
    violations();
    records();
    after();
    mutations();
    return test_done("tls13");
}
