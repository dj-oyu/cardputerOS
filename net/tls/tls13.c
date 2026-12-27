/* TLS 1.3 client: handshake, records, application data (RFC 8446).
 *
 * One ClientHello offers TLS 1.3 and (cfg.suites12) TLS 1.2.  A server that
 * picks 1.2 is handed over to BearSSL's TLS 1.2 engine on the same connection
 * (tls.c): that hello must therefore only contain extensions a TLS 1.2 server
 * may answer in a way BearSSL accepts (so no extended_master_secret, no
 * ALPN).  A TLS 1.3 server that was made to pick 1.2 says so in its random
 * ("DOWNGRD"), and that is refused.
 *
 * Offered: X25519 (its key share is in the first hello), P-256, P-384 and
 * P-521 (after a HelloRetryRequest).  Not offered, hence refused when the
 * server uses it: PSK and resumption (tickets are ignored), 0-RTT, client
 * certificates (a request gets an empty Certificate), OCSP / SCT, compressed
 * certificates, post-handshake authentication.
 *
 * Every length from the peer is read through rd_t, which cannot leave its
 * bounds.  The first error is sticky: it sends one alert and ends the
 * connection. */
#include <cz/crypto.h>
#include <stdlib.h>
#include <string.h>
#include "tls13.h"

#define MAX_MESSAGE      (16 * 1024)      /* a handshake message ... */
#define MAX_CERT_MESSAGE (128 * 1024)     /* ... and the Certificate message */
#define MAX_COOKIE       (8 * 1024)
#define MAX_IDLE_RECORDS 64               /* records in a row that carry no application data */

enum {
    EXT_SERVER_NAME = 0, EXT_SUPPORTED_GROUPS = 10, EXT_EC_POINT_FORMATS = 11, EXT_SIGNATURE_ALGORITHMS = 13,
    EXT_PADDING = 21, EXT_SUPPORTED_VERSIONS = 43, EXT_COOKIE = 44, EXT_SIGNATURE_ALGORITHMS_CERT = 50,
    EXT_KEY_SHARE = 51, EXT_RENEGOTIATION_INFO = 0xff01,
};

static const u16 groups[] = { BR_EC_curve25519, BR_EC_secp256r1, BR_EC_secp384r1, BR_EC_secp521r1 };

/* ---- bounded reading and writing ---------------------------------------------------- */
typedef struct { const u8 *p; size_t n; bool bad; } rd_t;

static const u8 *rd_take(rd_t *r, size_t n)
{
    if (r->bad || n > r->n) {
        r->bad = true;
        r->n = 0;
        return NULL;
    }
    const u8 *p = r->p;
    r->p += n;
    r->n -= n;
    return p;
}

static u32 rd_num(rd_t *r, int bytes)
{
    const u8 *p = rd_take(r, (size_t)bytes);
    u32 v = 0;
    for (int i = 0; p && i < bytes; i++)
        v = v << 8 | p[i];
    return v;
}

/* a vector with a length field of lenbytes */
static rd_t rd_vec(rd_t *r, int lenbytes)
{
    size_t n = rd_num(r, lenbytes);
    const u8 *p = rd_take(r, n);
    return (rd_t){ p, p ? n : 0, r->bad };
}

typedef struct { u8 *p; size_t n, cap; } wr_t;       /* n > cap: it did not fit */

static void wr_bytes(wr_t *w, const void *p, size_t n)
{
    if (w->n <= w->cap && n <= w->cap - w->n) {
        if (n)
            memcpy(w->p + w->n, p, n);
        w->n += n;
    } else {
        w->n = w->cap + 1;
    }
}

static void wr_num(wr_t *w, u32 v, int bytes)
{
    u8 b[4];
    for (int i = 0; i < bytes; i++)
        b[i] = (u8)(v >> (8 * (bytes - 1 - i)));
    wr_bytes(w, b, (size_t)bytes);
}

static size_t wr_open(wr_t *w, int bytes)            /* a length to fill in */
{
    size_t at = w->n;
    wr_num(w, 0, bytes);
    return at;
}

static void wr_close(wr_t *w, size_t at, int bytes)
{
    if (w->n > w->cap)
        return;
    size_t v = w->n - at - (size_t)bytes;
    for (int i = 0; i < bytes; i++)
        w->p[at + (size_t)i] = (u8)(v >> (8 * (bytes - 1 - i)));
}

/* ---- errors ------------------------------------------------------------------------- */
static int send_all(tls13_t *t, const u8 *p, size_t n)
{
    ssize_t r = t->io.send(t->io.arg, p, n);
    if (r < 0) {
        if (!t->err) {
            t->err = (int)r;
            t->why = "send failed";
        }
        return (int)r;
    }
    return 0;
}

/* A short alert or handshake record, protected once there are keys. */
static int send_record(tls13_t *t, int type, const u8 *p, size_t n)
{
    u8 rec[TLS13_HDR + 256 + 1 + TLS13_TAG];
    if (n > 256)
        return -CZ_EINVAL;
    memcpy(rec + TLS13_HDR, p, n);
    size_t len;
    if (t->tx.suite) {
        rec[TLS13_HDR + n] = (u8)type;
        len = tls13_seal(&t->tx, rec, n + 1);
    } else {
        rec[0] = (u8)type;
        rec[1] = 3;
        rec[2] = 3;
        rec[3] = (u8)(n >> 8);
        rec[4] = (u8)n;
        len = TLS13_HDR + n;
    }
    return send_all(t, rec, len);
}

/* The dummy change_cipher_spec of the compatibility mode (D.4): once, never protected. */
static int send_ccs(tls13_t *t)
{
    static const u8 ccs[] = { T13_REC_CCS, 3, 3, 0, 1, 1 };
    if (t->ccs_sent)
        return 0;
    t->ccs_sent = true;
    return send_all(t, ccs, sizeof(ccs));
}

static int fail_err(tls13_t *t, int alert, int br_err, int err, const char *why)
{
    if (t->err)
        return t->err;
    t->err = err;
    t->br_err = br_err;
    t->why = why;
    if (alert >= 0 && !t->tx_closed) {
        u8 a[2] = { 2, (u8)alert };
        t->alert_out = alert;
        t->tx_closed = true;
        send_record(t, T13_REC_ALERT, a, 2);
    }
    return t->err;
}

static int fail(tls13_t *t, int alert, const char *why) { return fail_err(t, alert, 0, -CZ_EPROTO, why); }
static int fail_decode(tls13_t *t) { return fail(t, T13_AL_DECODE_ERROR, "bad handshake message"); }

/* ---- records in --------------------------------------------------------------------- */
static int wait_ms(tls13_t *t, u64 deadline)
{
    if (deadline == ~0ull)
        return -1;
    u64 now = t->io.now_ms(t->io.arg);
    return now >= deadline ? 0 : (int)CZ_MIN(deadline - now, (u64)0x7fffffff);
}

/* Read until rbuf holds `want` bytes.  -CZ_ETIMEDOUT keeps what has come. */
static int fill(tls13_t *t, size_t want, u64 deadline)
{
    while (t->rhave < want) {
        int w = wait_ms(t, deadline);
        ssize_t r = t->io.recv(t->io.arg, t->rbuf + t->rhave, want - t->rhave, w);
        if (r > 0) {
            t->rhave += (size_t)r;
            continue;
        }
        if (r == 0) {
            if (w >= 0 && wait_ms(t, deadline) == 0)
                return -CZ_ETIMEDOUT;
            continue;
        }
        if (r == -CZ_ECLOSED && t->rhave)
            return fail_err(t, -1, 0, -CZ_EPROTO, "the connection ended inside a record");
        t->err = (int)r;
        if (r != -CZ_ECLOSED)
            t->why = "receive failed";
        return (int)r;
    }
    return 0;
}

static int recv_alert(tls13_t *t, const u8 *p, size_t n)
{
    if (n != 2)
        return fail(t, T13_AL_DECODE_ERROR, "bad alert");
    if (p[1] == T13_AL_CLOSE_NOTIFY) {
        t->rx_closed = true;
        if (!t->established)
            return fail_err(t, -1, 0, -CZ_EPROTO, "the server closed the connection during the handshake");
        return 0;
    }
    if (p[1] == T13_AL_USER_CANCELED)
        return 0;                        /* a close_notify follows */
    t->alert_in = p[1];                  /* every other alert is fatal, whatever its level says (6.2) */
    t->tx_closed = true;
    return fail_err(t, -1, 0, -CZ_EPROTO, NULL);
}

/* One record: its type and contents (in rbuf until the next call).  Alerts and
 * the change_cipher_spec records of the compatibility mode (D.4) are handled
 * here: type 0 = nothing to do for the caller. */
static int read_record(tls13_t *t, u64 deadline, int *type, u8 **data, size_t *len)
{
    *type = 0;
    int r = fill(t, TLS13_HDR, deadline);
    if (r < 0)
        return r;
    u8 *rec = t->rbuf;
    int ct = rec[0];
    size_t n = (size_t)rec[3] << 8 | rec[4];
    if (ct < T13_REC_CCS || ct > T13_REC_APPDATA || rec[1] != 3)
        return fail(t, T13_AL_UNEXPECTED_MESSAGE, t->suite ? "bad record" : "the server does not speak TLS");
    bool prot = t->rx.suite && ct == T13_REC_APPDATA;
    if (n > (prot ? TLS13_MAX_CIPHER : TLS13_MAX_PLAIN))
        return fail(t, T13_AL_RECORD_OVERFLOW, "record too large");
    r = fill(t, TLS13_HDR + n, deadline);
    if (r < 0)
        return r;
    t->rhave = 0;
    if (t->keep_early) {
        u8 *e = t->earlylen + TLS13_HDR + n <= MAX_MESSAGE + TLS13_MAX_PLAIN ?
                realloc(t->early, t->earlylen + TLS13_HDR + n) : NULL;
        if (!e)
            return fail_err(t, T13_AL_INTERNAL_ERROR, 0, -CZ_ENOMEM, "out of memory");
        memcpy(e + t->earlylen, rec, TLS13_HDR + n);
        t->early = e;
        t->earlylen += TLS13_HDR + n;
    }
    u8 *p = rec + TLS13_HDR;
    if (++t->idle_records > MAX_IDLE_RECORDS)
        return fail(t, T13_AL_UNEXPECTED_MESSAGE, "too many records without data");
    if (ct == T13_REC_CCS) {
        if (t->established || n != 1 || p[0] != 1 || t->hslen > t->hspos)
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "unexpected change_cipher_spec");
        return 0;
    }
    if (t->rx.suite) {
        if (!prot)
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "unprotected record");
        i64 m = tls13_open(&t->rx, rec, n);
        if (m < 0)
            return fail(t, T13_AL_BAD_RECORD_MAC, "bad record MAC");
        if (m > TLS13_MAX_PLAIN + 1)
            return fail(t, T13_AL_RECORD_OVERFLOW, "record too large");
        while (m > 0 && !p[m - 1])       /* padding (5.4) */
            m--;
        if (m == 0)
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "record without a content type");
        ct = p[m - 1];
        n = (size_t)m - 1;
        if (ct != T13_REC_ALERT && ct != T13_REC_HANDSHAKE && ct != T13_REC_APPDATA)
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "bad record type");
    }
    if (ct == T13_REC_APPDATA && !t->established)
        return fail(t, T13_AL_UNEXPECTED_MESSAGE, "application data during the handshake");
    if (ct != T13_REC_HANDSHAKE && t->hslen > t->hspos)
        return fail(t, T13_AL_UNEXPECTED_MESSAGE, "a handshake message was interrupted");
    if (ct == T13_REC_ALERT)
        return recv_alert(t, p, n);
    if (ct == T13_REC_HANDSHAKE && !n)
        return fail(t, T13_AL_UNEXPECTED_MESSAGE, "empty handshake record");
    *type = ct;
    *data = p;
    *len = n;
    return 0;
}

/* ---- handshake messages in ----------------------------------------------------------- */
typedef struct { int type; const u8 *raw; size_t rawlen; rd_t body; } msg_t;

static int hs_append(tls13_t *t, const u8 *p, size_t n)
{
    if (t->hspos) {
        memmove(t->hs, t->hs + t->hspos, t->hslen - t->hspos);
        t->hslen -= t->hspos;
        t->hspos = 0;
    }
    if (t->hslen + n > t->hscap) {
        size_t cap = CZ_MAX(t->hslen + n, t->hscap * 2);
        u8 *q = realloc(t->hs, cap);
        if (!q)
            return fail_err(t, T13_AL_INTERNAL_ERROR, 0, -CZ_ENOMEM, "out of memory");
        t->hs = q;
        t->hscap = cap;
    }
    memcpy(t->hs + t->hslen, p, n);
    t->hslen += n;
    return 0;
}

/* The next complete message in the reassembly buffer: 1, 0 = incomplete.  Its
 * bytes stay valid until the next hs_append. */
static int hs_get(tls13_t *t, msg_t *m)
{
    const u8 *p = t->hs + t->hspos;
    size_t have = t->hslen - t->hspos;
    if (have < 4)
        return 0;
    size_t len = (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];
    if (len > (p[0] == T13_CERTIFICATE && !t->established ? MAX_CERT_MESSAGE : MAX_MESSAGE))
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "a handshake message is too large");
    if (have < 4 + len)
        return 0;
    m->type = p[0];
    m->raw = p;
    m->rawlen = 4 + len;
    m->body = (rd_t){ p + 4, len, false };
    t->hspos += 4 + len;
    return 1;
}

static int next_msg(tls13_t *t, u64 deadline, msg_t *m)
{
    for (;;) {
        int r = hs_get(t, m);
        if (r)
            return r < 0 ? r : 0;
        int type;
        u8 *p;
        size_t n;
        r = read_record(t, deadline, &type, &p, &n);
        if (r < 0)
            return r;
        if (type == T13_REC_HANDSHAKE && (r = hs_append(t, p, n)) < 0)
            return r;
        if (type == T13_REC_HANDSHAKE)
            t->idle_records = 0;
    }
}

/* Keys change after this message: nothing may follow it in its record (5.1). */
static bool at_boundary(const tls13_t *t) { return t->hslen == t->hspos; }

/* ---- transcript ----------------------------------------------------------------------- */
static void th_add(tls13_t *t, const u8 *p, size_t n) { t->suite->hash->update(&t->th.vtable, p, n); }
static void th_get(tls13_t *t, u8 *out) { t->suite->hash->out(&t->th.vtable, out); }   /* keeps the state */

/* ---- ClientHello ---------------------------------------------------------------------- */
static int make_key(tls13_t *t, int group, u8 *pub, size_t *publen)
{
    /* after a retry that only sets a cookie the key share must stay the same (4.1.2) */
    bool keep = group == t->group && t->privlen;
    t->group = group;
#ifdef TLS13_TEST
    for (int i = 0; t->cfg.test && i < 2; i++)
        if (t->cfg.test->group[i] == group) {
            t->privlen = t->cfg.test->privlen[i];
            memcpy(t->priv, t->cfg.test->priv[i], t->privlen);
            *publen = 0;
            return 0;
        }
#endif
    if (group == BR_EC_curve25519) {
        if (!keep)
            cz_random_bytes(t->priv, 32);
        t->privlen = 32;
        cz_x25519_public(pub, t->priv);
        *publen = 32;
        return 0;
    }
    return cz_ec_keygen(group, t->priv, &t->privlen, pub, publen);
}

static int build_hello(tls13_t *t, int group, const u8 *cookie, size_t cookielen)
{
    /* PKCS#1 (certificates and TLS 1.2 only) stands before RSA-PSS: a TLS 1.2 server may sign with
     * PSS as well, which BearSSL cannot check, and most servers follow the client's order. */
    static const u16 sigalgs[] = {
        0x0403, 0x0503, 0x0603, 0x0401, 0x0501, 0x0601,      /* ECDSA, PKCS#1 */
        0x0804, 0x0805, 0x0806, 0x0203, 0x0201,              /* RSA-PSS; SHA-1 for TLS 1.2 */
    };
    u8 pub[CZ_EC_MAX_PUB];
    size_t publen;
    if (make_key(t, group, pub, &publen) < 0)
        return fail_err(t, -1, 0, -CZ_EIO, "cannot make a key");
    size_t cap = 1536 + cookielen;
    free(t->ch);
    t->chlen = 0;
    t->ch = malloc(cap);
    if (!t->ch)
        return fail_err(t, -1, 0, -CZ_ENOMEM, "out of memory");
    wr_t w = { t->ch, 0, cap };
    wr_num(&w, T13_CLIENT_HELLO, 1);
    size_t msg = wr_open(&w, 3);
    wr_num(&w, 0x0303, 2);
    wr_bytes(&w, t->random, 32);
    wr_num(&w, 32, 1);                                       /* compatibility mode (D.4) */
    wr_bytes(&w, t->session_id, 32);
    size_t v = wr_open(&w, 2);
    wr_num(&w, 0x1303, 2);                                   /* no AES hardware: ChaCha20 first */
    wr_num(&w, 0x1301, 2);
    wr_num(&w, 0x1302, 2);
    for (size_t i = 0; i < t->cfg.nsuites12; i++)
        wr_num(&w, t->cfg.suites12[i], 2);
    wr_close(&w, v, 2);
    wr_num(&w, 0x0100, 2);                                   /* compression: null */
    size_t exts = wr_open(&w, 2), e;
#define EXT(id) (wr_num(&w, (id), 2), wr_open(&w, 2))
    if (t->cfg.sni) {
        size_t n = strlen(t->cfg.sni);
        e = EXT(EXT_SERVER_NAME);
        wr_num(&w, (u32)n + 3, 2);
        wr_num(&w, 0, 1);
        wr_num(&w, (u32)n, 2);
        wr_bytes(&w, t->cfg.sni, n);
        wr_close(&w, e, 2);
    }
    if (t->cfg.suites12) {
        e = EXT(EXT_RENEGOTIATION_INFO);
        wr_num(&w, 0, 1);
        wr_close(&w, e, 2);
        e = EXT(EXT_EC_POINT_FORMATS);
        wr_num(&w, 0x0100, 2);
        wr_close(&w, e, 2);
    }
    e = EXT(EXT_SUPPORTED_GROUPS);
    wr_num(&w, 2 * CZ_ARRAY_SIZE(groups), 2);
    for (size_t i = 0; i < CZ_ARRAY_SIZE(groups); i++)
        wr_num(&w, groups[i], 2);
    wr_close(&w, e, 2);
    size_t nsig = t->cfg.suites12 ? CZ_ARRAY_SIZE(sigalgs) : 9;
    e = EXT(EXT_SIGNATURE_ALGORITHMS);
    wr_num(&w, 2 * (u32)nsig, 2);
    for (size_t i = 0; i < nsig; i++)
        wr_num(&w, sigalgs[i], 2);
    wr_close(&w, e, 2);
    /* BearSSL's X.509 engine cannot check certificates signed with RSA-PSS */
    e = EXT(EXT_SIGNATURE_ALGORITHMS_CERT);
    wr_num(&w, 2 * (u32)(nsig - 3), 2);
    for (size_t i = 0; i < nsig; i++)
        if (sigalgs[i] >> 8 != 8)
            wr_num(&w, sigalgs[i], 2);
    wr_close(&w, e, 2);
    e = EXT(EXT_SUPPORTED_VERSIONS);
    wr_num(&w, t->cfg.suites12 ? 4 : 2, 1);
    wr_num(&w, 0x0304, 2);
    if (t->cfg.suites12)
        wr_num(&w, 0x0303, 2);
    wr_close(&w, e, 2);
    if (cookielen) {
        e = EXT(EXT_COOKIE);
        wr_num(&w, (u32)cookielen, 2);
        wr_bytes(&w, cookie, cookielen);
        wr_close(&w, e, 2);
    }
    e = EXT(EXT_KEY_SHARE);
    wr_num(&w, (u32)publen + 4, 2);
    wr_num(&w, (u32)group, 2);
    wr_num(&w, (u32)publen, 2);
    wr_bytes(&w, pub, publen);
    wr_close(&w, e, 2);
    /* Some servers hang on hellos of 256..511 bytes (RFC 7685) */
    if (w.n < 512) {
        size_t pad = 512 - w.n;
        pad = pad > 4 ? pad - 4 : 0;
        e = EXT(EXT_PADDING);
        while (pad--)
            wr_num(&w, 0, 1);
        wr_close(&w, e, 2);
    }
#undef EXT
    wr_close(&w, exts, 2);
    wr_close(&w, msg, 3);
    if (w.n > w.cap)
        return fail_err(t, -1, 0, -CZ_EINVAL, "bad server name");
    t->chlen = w.n;
#ifdef TLS13_TEST
    if (t->cfg.test && t->cfg.test->ch[0]) {
        int i = cookielen || group != t->cfg.test->group[0];
        t->chlen = t->cfg.test->chlen[i];
        t->ch = realloc(t->ch, t->chlen);
        memcpy(t->ch, t->cfg.test->ch[i], t->chlen);
        memcpy(t->random, t->ch + 6, 32);
    }
#endif
    return 0;
}

static int send_hello(tls13_t *t, bool first)
{
    if (t->chlen > TLS13_MAX_PLAIN)
        return fail_err(t, -1, 0, -CZ_EPROTO, "the ClientHello is too large");
    u8 hdr[TLS13_HDR] = { T13_REC_HANDSHAKE, 3, first ? 1 : 3, (u8)(t->chlen >> 8), (u8)t->chlen };
    /* one write: some servers want the hello in one segment */
    u8 *rec = malloc(TLS13_HDR + t->chlen);
    if (!rec)
        return fail_err(t, -1, 0, -CZ_ENOMEM, "out of memory");
    memcpy(rec, hdr, TLS13_HDR);
    memcpy(rec + TLS13_HDR, t->ch, t->chlen);
    int r = send_all(t, rec, TLS13_HDR + t->chlen);
    free(rec);
    return r;
}

/* ---- ServerHello / HelloRetryRequest --------------------------------------------------- */
/* Did we send this extension? */
static bool offered(const tls13_t *t, unsigned ext)
{
#ifdef TLS13_TEST
    if (t->cfg.test && (int)ext == t->cfg.test->extra_ext && ext)
        return true;
#endif
    switch (ext) {
    case EXT_SERVER_NAME: return t->cfg.sni != NULL;
    case EXT_RENEGOTIATION_INFO:
    case EXT_EC_POINT_FORMATS: return t->cfg.suites12 != NULL;
    case EXT_SUPPORTED_GROUPS:
    case EXT_SIGNATURE_ALGORITHMS:
    case EXT_SIGNATURE_ALGORITHMS_CERT:
    case EXT_SUPPORTED_VERSIONS:
    case EXT_KEY_SHARE:
    case EXT_PADDING: return true;
    default: return false;
    }
}

/* An extension in a message where it may not be */
static int bad_ext(tls13_t *t, unsigned ext)
{
    return offered(t, ext) ? fail(t, T13_AL_ILLEGAL_PARAMETER, "an extension in the wrong message")
                           : fail(t, T13_AL_UNSUPPORTED_EXTENSION, "an extension we did not offer");
}

/* No type twice in a list of extensions (each: type, vector). */
static bool ext_dup(rd_t list)
{
    while (list.n && !list.bad) {
        unsigned id = rd_num(&list, 2);
        rd_vec(&list, 2);
        rd_t rest = list;
        while (rest.n && !rest.bad) {
            if (rd_num(&rest, 2) == id && !rest.bad)
                return true;
            rd_vec(&rest, 2);
        }
    }
    return false;
}

typedef struct {
    const tls13_suite_t *suite;
    bool retry;
    int  group;                       /* 0 = none */
    rd_t share, cookie;
} hello_t;

/* 0, TLS13_USE_12, or an error. */
static int parse_hello(tls13_t *t, const msg_t *m, hello_t *h)
{
    /* SHA-256("HelloRetryRequest") */
    static const u8 hrr[32] = {
        0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
        0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c,
    };
    rd_t r = m->body;
    memset(h, 0, sizeof(*h));
    unsigned ver = rd_num(&r, 2);
    const u8 *random = rd_take(&r, 32);
    rd_t sid = rd_vec(&r, 1);
    unsigned suite = rd_num(&r, 2);
    unsigned comp = rd_num(&r, 1);
    rd_t exts = { 0 };
    if (r.n)                             /* TLS 1.2 servers may leave the list out */
        exts = rd_vec(&r, 2);
    if (r.bad || r.n || sid.n > 32)
        return fail_decode(t);
    unsigned version = 0;
    for (rd_t x = exts; x.n && !x.bad;) {
        unsigned id = rd_num(&x, 2);
        rd_t v = rd_vec(&x, 2);
        if (x.bad)
            return fail_decode(t);
        if (id == EXT_SUPPORTED_VERSIONS && !version) {
            version = rd_num(&v, 2);
            if (v.bad || v.n)
                return fail_decode(t);
            if (version != 0x0304)
                return fail(t, T13_AL_ILLEGAL_PARAMETER, "the server chose a TLS version we did not offer");
        }
    }
    if (!version) {
        /* TLS 1.2 or older.  RFC 8446 4.1.3: a server that knows better marks its random,
         * so somebody changed our hello. */
        if (t->suite)
            return fail(t, T13_AL_ILLEGAL_PARAMETER, "the server changed the TLS version");
        if (!memcmp(random + 24, "DOWNGRD", 7) && random[31] <= 1)
            return fail(t, T13_AL_ILLEGAL_PARAMETER, "TLS downgrade detected");
        if (ver != 0x0303 || !t->cfg.suites12)
            return fail_err(t, T13_AL_PROTOCOL_VERSION, 0, -CZ_EPROTO,
                            ver == 0x0303 ? "the server only speaks TLS 1.2" : "the server only speaks an old TLS version");
        return TLS13_USE_12;
    }
    if (ver != 0x0303 || comp != 0)
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad ServerHello");
#ifdef TLS13_TEST
    if (t->cfg.test && t->cfg.test->ch[0]) {
        size_t n = t->ch[38];
        if (sid.n != n || (n && memcmp(sid.p, t->ch + 39, n)))
            return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad session id echo");
    } else
#endif
    if (sid.n != 32 || memcmp(sid.p, t->session_id, 32))
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad session id echo");
    h->suite = tls13_suite(suite);
    if (!h->suite || (t->suite && t->suite != h->suite))
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "the server chose a cipher suite we did not offer");
    h->retry = !memcmp(random, hrr, 32);
    if (ext_dup(exts))
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "duplicate extension");
    while (exts.n) {
        unsigned id = rd_num(&exts, 2);
        rd_t v = rd_vec(&exts, 2);
        if (id == EXT_SUPPORTED_VERSIONS)
            continue;
        if (id == EXT_KEY_SHARE) {
            h->group = (int)rd_num(&v, 2);
            if (!h->retry)
                h->share = rd_vec(&v, 2);
            if (v.bad || v.n)
                return fail_decode(t);
        } else if (id == EXT_COOKIE && h->retry) {
            h->cookie = rd_vec(&v, 2);
            if (v.bad || v.n || !h->cookie.n)
                return fail_decode(t);
        } else {
            return bad_ext(t, id);
        }
    }
    return 0;
}

static int retry_hello(tls13_t *t, const msg_t *m, const hello_t *h)
{
    bool known = false;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(groups); i++)
        known |= groups[i] == h->group;
    /* it must ask for something new: a group we listed without a share, or a cookie */
    if ((h->group && (!known || h->group == t->group)) || (!h->group && !h->cookie.n))
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad HelloRetryRequest");
    if (h->cookie.n > MAX_COOKIE)
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "a handshake message is too large");
    /* the first hello is replaced by its hash in the transcript (4.4.1) */
    u8 mh[4 + TLS13_MAX_HASH] = { T13_MESSAGE_HASH, 0, 0, t->suite->hash_len };
    th_add(t, t->ch, t->chlen);
    th_get(t, mh + 4);
    t->suite->hash->init(&t->th.vtable);
    th_add(t, mh, 4u + t->suite->hash_len);
    th_add(t, m->raw, m->rawlen);
    int r = build_hello(t, h->group ? h->group : t->group, h->cookie.p, h->cookie.n);
    if (r < 0)
        return r;
    if ((r = send_ccs(t)) < 0)
        return r;
    return send_hello(t, false);
}

static int server_hello(tls13_t *t, u64 deadline)
{
    msg_t m;
    hello_t h;
    bool retried = false;
    for (;;) {
        int r = next_msg(t, deadline, &m);
        if (r < 0)
            return r;
        if (m.type != T13_SERVER_HELLO)
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "unexpected handshake message");
        r = parse_hello(t, &m, &h);
        if (r)
            return r;
        if (!at_boundary(t))
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "data after the ServerHello");
        t->keep_early = false;
        free(t->early);
        t->early = NULL;
        t->earlylen = 0;
        if (!t->suite) {
            t->suite = h.suite;
            t->suite->hash->init(&t->th.vtable);
        }
        if (!h.retry)
            break;
        if (retried)
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "a second HelloRetryRequest");
        retried = true;
        if ((r = retry_hello(t, &m, &h)) < 0)
            return r;
    }
    if (!h.group)
        return fail(t, T13_AL_MISSING_EXTENSION, "no key share from the server");
    if (h.group != t->group)
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "the server chose a key exchange group we did not offer");
    th_add(t, t->ch, t->chlen);
    th_add(t, m.raw, m.rawlen);
    /* ECDHE */
    u8 shared[66];
    int sl = -1;
    if (t->group == BR_EC_curve25519) {
        if (h.share.n == 32 && cz_x25519(shared, t->priv, h.share.p) == 0)
            sl = 32;
    } else if (h.share.n && h.share.p[0] == 4) {
        sl = cz_ecdh(t->group, t->priv, t->privlen, h.share.p, h.share.n, shared);
    }
    cz_secure_zero(t->priv, sizeof(t->priv));
    if (sl <= 0)
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad key share");
    /* key schedule (7.1), without a PSK */
    const tls13_suite_t *s = t->suite;
    u8 early[TLS13_MAX_HASH], tmp[TLS13_MAX_HASH], th[TLS13_MAX_HASH];
    tls13_extract(s, NULL, 0, NULL, 0, early);
    tls13_derive(s, early, "derived", NULL, tmp);
    tls13_extract(s, tmp, s->hash_len, shared, (size_t)sl, t->hs_secret);
    cz_secure_zero(shared, sizeof(shared));
    th_get(t, th);
    tls13_derive(s, t->hs_secret, "c hs traffic", th, tmp);
    tls13_dir_init(&t->tx, s, tmp);
    tls13_derive(s, t->hs_secret, "s hs traffic", th, tmp);
    tls13_dir_init(&t->rx, s, tmp);
    cz_secure_zero(tmp, sizeof(tmp));
    return 0;
}

/* ---- the server's encrypted flight ----------------------------------------------------- */
static int encrypted_extensions(tls13_t *t, rd_t b)
{
    rd_t exts = rd_vec(&b, 2);
    if (b.bad || b.n)
        return fail_decode(t);
    for (rd_t x = exts; x.n;) {
        rd_num(&x, 2);
        rd_vec(&x, 2);
        if (x.bad)
            return fail_decode(t);
    }
    if (ext_dup(exts))
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "duplicate extension");
    while (exts.n) {
        unsigned id = rd_num(&exts, 2);
        rd_t v = rd_vec(&exts, 2);
        if (id == EXT_SERVER_NAME && offered(t, id)) {
            if (v.n)
                return fail_decode(t);
        } else if (id == EXT_SUPPORTED_GROUPS) {
            rd_t l = rd_vec(&v, 2);      /* for later connections: ignored */
            if (v.bad || v.n || !l.n || l.n % 2)
                return fail_decode(t);
#ifdef TLS13_TEST
        } else if (t->cfg.test && id && (int)id == t->cfg.test->extra_ext) {
            continue;
#endif
        } else {
            return bad_ext(t, id);
        }
    }
    return 0;
}

static int x509_fail(tls13_t *t, int err)
{
    int al = T13_AL_BAD_CERTIFICATE;
    switch (err) {
    case BR_ERR_X509_NOT_TRUSTED: al = T13_AL_UNKNOWN_CA; break;
    case BR_ERR_X509_EXPIRED: al = T13_AL_CERTIFICATE_EXPIRED; break;
    case BR_ERR_X509_UNSUPPORTED:
    case BR_ERR_X509_CRITICAL_EXTENSION:
    case BR_ERR_X509_WRONG_KEY_TYPE:
    case BR_ERR_X509_FORBIDDEN_KEY_USAGE: al = T13_AL_UNSUPPORTED_CERTIFICATE; break;
    case BR_ERR_X509_TIME_UNKNOWN: al = T13_AL_CERTIFICATE_UNKNOWN; break;
    default: break;
    }
    return fail_err(t, al, err, -CZ_EAUTH, NULL);
}

static int certificate(tls13_t *t, rd_t b)
{
    rd_t ctx = rd_vec(&b, 1);
    rd_t list = rd_vec(&b, 3);
    if (b.bad || b.n)
        return fail_decode(t);
    if (ctx.n)
        return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad Certificate message");
    if (!list.n)
        return fail_err(t, T13_AL_DECODE_ERROR, BR_ERR_X509_EMPTY_CHAIN, -CZ_EAUTH, NULL);
    /* the form of the whole list first, then the certificates */
    for (rd_t x = list; x.n;) {
        rd_t cert = rd_vec(&x, 3), exts = rd_vec(&x, 2);
        if (x.bad || !cert.n)
            return fail_decode(t);
        if (exts.n) {
            unsigned id = rd_num(&exts, 2);
            return exts.bad ? fail_decode(t) : bad_ext(t, id);
        }
    }
    const br_x509_class **xc = t->cfg.x509;
    (*xc)->start_chain(xc, t->cfg.sni);
    while (list.n) {
        rd_t cert = rd_vec(&list, 3);
        rd_vec(&list, 2);
        (*xc)->start_cert(xc, (u32)cert.n);
        (*xc)->append(xc, cert.p, cert.n);
        (*xc)->end_cert(xc);
        t->io.yield(t->io.arg);
    }
    int err = (int)(*xc)->end_chain(xc);
    return err ? x509_fail(t, err) : 0;
}

static int certificate_verify(tls13_t *t, rd_t b)
{
    unsigned scheme = rd_num(&b, 2);
    rd_t sig = rd_vec(&b, 2);
    if (b.bad || b.n)
        return fail_decode(t);
    unsigned usages = 0;
    const br_x509_pkey *pk = (*t->cfg.x509)->get_pkey(t->cfg.x509, &usages);
    if (!pk)
        return x509_fail(t, BR_ERR_X509_UNSUPPORTED);
    if (!(usages & BR_KEYTYPE_SIGN))
        return x509_fail(t, BR_ERR_X509_FORBIDDEN_KEY_USAGE);
    u8 th[TLS13_MAX_HASH];
    th_get(t, th);
    int e = tls13_verify_signature(pk, scheme, th, t->suite->hash_len, sig.p, sig.n);
    t->io.yield(t->io.arg);
    if (e)
        return fail_err(t, e == BR_ERR_BAD_SIGNATURE ? T13_AL_DECRYPT_ERROR : T13_AL_ILLEGAL_PARAMETER, e,
                        -CZ_EAUTH, NULL);
    return 0;
}

int tls13_handshake(tls13_t *t, int timeout_ms)
{
    u64 deadline = timeout_ms < 0 ? ~0ull : t->io.now_ms(t->io.arg) + (u64)timeout_ms;
    cz_random_bytes(t->random, sizeof(t->random));
    cz_random_bytes(t->session_id, sizeof(t->session_id));
    t->keep_early = true;
    int r = build_hello(t, BR_EC_curve25519, NULL, 0);
    if (r < 0 || (r = send_hello(t, true)) < 0)
        return r;
    r = server_hello(t, deadline);
    if (r)
        return r;
    t->io.yield(t->io.arg);

    msg_t m;
    bool cert_requested = false;
#define NEXT() do { if ((r = next_msg(t, deadline, &m)) < 0) return r; } while (0)
#define EXPECT(ty) do { if (m.type != (ty)) return fail(t, T13_AL_UNEXPECTED_MESSAGE, "unexpected handshake message"); } while (0)
    NEXT();
    EXPECT(T13_ENCRYPTED_EXTENSIONS);
    if ((r = encrypted_extensions(t, m.body)) < 0)
        return r;
    th_add(t, m.raw, m.rawlen);
    NEXT();
    if (m.type == T13_CERTIFICATE_REQUEST) {
        rd_t b = m.body, ctx = rd_vec(&b, 1), exts = rd_vec(&b, 2);
        bool sigs = false;
        if (b.bad || b.n)
            return fail_decode(t);
        while (exts.n) {
            unsigned id = rd_num(&exts, 2);
            rd_vec(&exts, 2);
            sigs |= id == EXT_SIGNATURE_ALGORITHMS;
        }
        if (exts.bad)
            return fail_decode(t);
        if (ctx.n)
            return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad CertificateRequest");
        if (!sigs)
            return fail(t, T13_AL_MISSING_EXTENSION, "bad CertificateRequest");
        cert_requested = true;
        th_add(t, m.raw, m.rawlen);
        NEXT();
    }
    EXPECT(T13_CERTIFICATE);
    if ((r = certificate(t, m.body)) < 0)
        return r;
    th_add(t, m.raw, m.rawlen);
    NEXT();
    EXPECT(T13_CERTIFICATE_VERIFY);
    if ((r = certificate_verify(t, m.body)) < 0)
        return r;
    th_add(t, m.raw, m.rawlen);
    NEXT();
    EXPECT(T13_FINISHED);
#undef NEXT
#undef EXPECT
    const tls13_suite_t *s = t->suite;
    u8 th[TLS13_MAX_HASH], tmp[TLS13_MAX_HASH], master[TLS13_MAX_HASH];
    th_get(t, th);
    tls13_finished(s, t->rx.secret, th, tmp);
    if (m.body.n != s->hash_len)
        return fail_decode(t);
    if (!cz_ct_memeq(tmp, m.body.p, s->hash_len))
        return fail_err(t, T13_AL_DECRYPT_ERROR, BR_ERR_BAD_FINISHED, -CZ_EAUTH, NULL);
    if (!at_boundary(t))
        return fail(t, T13_AL_UNEXPECTED_MESSAGE, "data after the Finished message");
    th_add(t, m.raw, m.rawlen);
    th_get(t, th);                       /* ClientHello .. server Finished: the application keys */
    tls13_derive(s, t->hs_secret, "derived", NULL, tmp);
    tls13_extract(s, tmp, s->hash_len, NULL, 0, master);
    cz_secure_zero(t->hs_secret, sizeof(t->hs_secret));
    /* our flight: (an empty Certificate,) Finished */
    r = send_ccs(t);
    u8 out[8 + 4 + TLS13_MAX_HASH];
    size_t n = 0;
    if (cert_requested) {
        static const u8 empty_cert[8] = { T13_CERTIFICATE, 0, 0, 4, 0, 0, 0, 0 };
        memcpy(out, empty_cert, sizeof(empty_cert));
        n = sizeof(empty_cert);
        th_add(t, empty_cert, sizeof(empty_cert));
    }
    out[n++] = T13_FINISHED;
    out[n++] = 0;
    out[n++] = 0;
    out[n++] = s->hash_len;
    th_get(t, tmp);
    tls13_finished(s, t->tx.secret, tmp, out + n);
    n += s->hash_len;
    if (r == 0)
        r = send_record(t, T13_REC_HANDSHAKE, out, n);
    tls13_derive(s, master, "c ap traffic", th, tmp);
    tls13_dir_init(&t->tx, s, tmp);
    tls13_derive(s, master, "s ap traffic", th, tmp);
    tls13_dir_init(&t->rx, s, tmp);
    cz_secure_zero(tmp, sizeof(tmp));
    cz_secure_zero(master, sizeof(master));
    if (r < 0)
        return r;
    t->established = true;
    t->idle_records = 0;
    /* no longer needed */
    free(t->ch);
    t->ch = NULL;
    free(t->hs);
    t->hs = NULL;
    t->hslen = t->hscap = t->hspos = 0;
    return 0;
}

/* ---- after the handshake ------------------------------------------------------------------ */
static int flush_app(tls13_t *t)
{
    if (!t->tlen)
        return 0;
    u64 max = t->suite->max_records;
#ifdef TLS13_TEST
    if (t->cfg.test && t->cfg.test->max_records)
        max = t->cfg.test->max_records;
#endif
    size_t n = t->tlen;
    t->tlen = 0;                         /* tls13_rekey flushes first: nothing left for it */
    if (t->tx.seq >= max) {
        int r = tls13_rekey(t, false);
        if (r < 0)
            return r;
    }
    t->tbuf[TLS13_HDR + n] = T13_REC_APPDATA;
    size_t len = tls13_seal(&t->tx, t->tbuf, n + 1);
    return send_all(t, t->tbuf, len);
}

int tls13_rekey(tls13_t *t, bool ask_peer)
{
    int r = flush_app(t);
    if (r < 0)
        return r;
    u8 ku[5] = { T13_KEY_UPDATE, 0, 0, 1, ask_peer };
    r = send_record(t, T13_REC_HANDSHAKE, ku, sizeof(ku));
    tls13_dir_update(&t->tx);
    return r;
}

static int post_handshake(tls13_t *t, const u8 *p, size_t n)
{
    int r = hs_append(t, p, n);
    msg_t m;
    while (r >= 0 && (r = hs_get(t, &m)) > 0) {
        rd_t b = m.body;
        if (m.type == T13_NEW_SESSION_TICKET) {
            rd_num(&b, 4);
            rd_num(&b, 4);
            rd_vec(&b, 1);
            rd_t ticket = rd_vec(&b, 2);
            rd_vec(&b, 2);
            if (b.bad || b.n || !ticket.n)
                return fail_decode(t);
        } else if (m.type == T13_KEY_UPDATE) {
            unsigned ask = rd_num(&b, 1);
            if (b.bad || b.n)
                return fail_decode(t);
            if (ask > 1)
                return fail(t, T13_AL_ILLEGAL_PARAMETER, "bad KeyUpdate");
            if (!at_boundary(t))
                return fail(t, T13_AL_UNEXPECTED_MESSAGE, "data after a KeyUpdate");
            tls13_dir_update(&t->rx);
            if (ask && !t->tx_closed && (r = tls13_rekey(t, false)) < 0)
                return r;
        } else {
            return fail(t, T13_AL_UNEXPECTED_MESSAGE, "unexpected handshake message");
        }
    }
    return r;
}

ssize_t tls13_read(tls13_t *t, u8 *buf, size_t n, int timeout_ms)
{
    u64 deadline = timeout_ms < 0 ? ~0ull : t->io.now_ms(t->io.arg) + (u64)timeout_ms;
    if (!n)
        return 0;
    while (!t->applen) {
        if (t->rx_closed)
            return 0;
        if (t->err)
            return t->err == -CZ_ECLOSED ? 0 : t->err;
        int type;
        u8 *p;
        size_t len;
        int r = read_record(t, deadline, &type, &p, &len);
        if (r >= 0 && type == T13_REC_HANDSHAKE)
            r = post_handshake(t, p, len);
        if (r == -CZ_ECLOSED)
            return 0;
        if (r < 0)
            return r;
        if (type == T13_REC_APPDATA && len) {
            t->app = p;
            t->applen = len;
            t->idle_records = 0;
        }
    }
    size_t k = CZ_MIN(n, t->applen);
    memcpy(buf, t->app, k);
    t->app += k;
    t->applen -= k;
    return (ssize_t)k;
}

ssize_t tls13_write(tls13_t *t, const u8 *buf, size_t n)
{
    size_t done = 0;
    while (done < n) {
        if (t->err)
            return t->err;
        if (t->tx_closed)
            return -CZ_ECLOSED;
        size_t k = CZ_MIN(n - done, TLS13_MAX_PLAIN - t->tlen);
        memcpy(t->tbuf + TLS13_HDR + t->tlen, buf + done, k);
        t->tlen += k;
        done += k;
        int r = t->tlen == TLS13_MAX_PLAIN ? flush_app(t) : 0;
        if (r < 0)
            return r;
    }
    return (ssize_t)n;
}

int tls13_flush(tls13_t *t)
{
    if (t->err)
        return t->err == -CZ_ECLOSED ? 0 : t->err;
    return flush_app(t);
}

void tls13_close(tls13_t *t)
{
    static const u8 bye[2] = { 1, T13_AL_CLOSE_NOTIFY };
    if (t->err || !t->established || t->tx_closed)
        return;
    if (flush_app(t) == 0)
        send_record(t, T13_REC_ALERT, bye, 2);
    t->tx_closed = true;
}

int tls13_init(tls13_t *t, const tls13_io_t *io, const tls13_cfg_t *cfg)
{
    memset(t, 0, sizeof(*t));
    t->io = *io;
    t->cfg = *cfg;
    t->alert_in = t->alert_out = -1;
    t->rbuf = malloc(TLS13_HDR + TLS13_MAX_CIPHER);
    t->tbuf = malloc(TLS13_HDR + TLS13_MAX_PLAIN + 1 + TLS13_TAG);
    if (!t->rbuf || !t->tbuf) {
        tls13_free(t);
        return -CZ_ENOMEM;
    }
    return 0;
}

void tls13_free(tls13_t *t)
{
    if (t->rbuf)
        cz_secure_zero(t->rbuf, TLS13_HDR + TLS13_MAX_CIPHER);
    if (t->tbuf)
        cz_secure_zero(t->tbuf, TLS13_HDR + TLS13_MAX_PLAIN + 1 + TLS13_TAG);
    free(t->rbuf);
    free(t->tbuf);
    free(t->hs);
    free(t->early);
    free(t->ch);
    cz_secure_zero(t, sizeof(*t));
}
