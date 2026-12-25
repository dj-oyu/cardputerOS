/* LE pairing (Security Manager, Bluetooth Core Vol 3 Part H) as the central:
 * LE Secure Connections (P-256) with just works, numeric comparison and
 * passkey entry, and LE legacy pairing for older devices.
 *
 * bt_smp_pair() runs in the caller's thread; PDUs come from the RX thread
 * through a small queue.  Numbers are little-endian on the air and big-endian
 * in the crypto functions here (as in the specification's formulas).        */
#include <string.h>
#include <cz/kernel.h>
#include <cz/crypto.h>
#include "bt_internal.h"

enum { SMP_REQ = 1, SMP_RSP, SMP_CONFIRM, SMP_RANDOM, SMP_FAILED, SMP_LTK, SMP_EDIV_RAND, SMP_IRK, SMP_ID_ADDR,
       SMP_CSRK, SMP_SECURITY_REQ, SMP_PUBKEY, SMP_DHCHECK, SMP_KEYPRESS };
enum { AUTH_BOND = 0x01, AUTH_MITM = 0x04, AUTH_SC = 0x08 };
enum { M_JUST_WORKS, M_NUMERIC, M_PASSKEY };
enum { FAIL_PASSKEY = 1, FAIL_AUTH_REQ = 3, FAIL_CONFIRM = 4, FAIL_KEY_SIZE = 6, FAIL_UNSPECIFIED = 8,
       FAIL_DHKEY = 11, FAIL_NUMERIC = 12 };

#define QN 8
static struct { u8 len; u8 d[65]; } q[QN];
static volatile int q_head, q_count;
static u16 q_handle = 0xFFFF;                  /* the link that pairs now */

/* ---- cryptographic toolbox (big-endian) ---- */
static void rev(u8 *out, const u8 *in, size_t n) { for (size_t i = 0; i < n; i++) out[i] = in[n - 1 - i]; }

static void aes_e(const u8 k[16], const u8 in[16], u8 out[16])
{
    cz_aes_ctx c;
    cz_aes_init(&c, k, 16);
    cz_aes_encrypt_block(&c, in, out);
}

void bt_smp_cmac(const u8 key[16], const u8 *m, size_t n, u8 mac[16])
{
    cz_aes_ctx c;
    u8 k[16] = { 0 }, x[16] = { 0 }, b[16];
    cz_aes_init(&c, key, 16);
    cz_aes_encrypt_block(&c, k, k);
    bool full = n && n % 16 == 0;
    for (int r = 0; r < (full ? 1 : 2); r++) {           /* K1, K2: doubling in GF(2^128) */
        u8 top = k[0] >> 7;
        for (int i = 0; i < 16; i++)
            k[i] = (u8)(k[i] << 1 | (i < 15 ? k[i + 1] >> 7 : 0));
        k[15] ^= top ? 0x87 : 0;
    }
    size_t blocks = n ? (n + 15) / 16 : 1;
    for (size_t j = 0; j < blocks; j++) {
        size_t l = CZ_MIN(n - 16 * j, (size_t)16);
        memset(b, 0, 16);
        memcpy(b, m + 16 * j, l);
        if (l < 16)
            b[l] = 0x80;
        for (int i = 0; i < 16; i++)
            x[i] ^= b[i] ^ (j == blocks - 1 ? k[i] : 0);
        cz_aes_encrypt_block(&c, x, x);
    }
    memcpy(mac, x, 16);
}

void bt_smp_f4(const u8 u[32], const u8 v[32], const u8 x[16], u8 z, u8 out[16])
{
    u8 m[65];
    memcpy(m, u, 32);
    memcpy(m + 32, v, 32);
    m[64] = z;
    bt_smp_cmac(x, m, 65, out);
}

void bt_smp_f5(const u8 w[32], const u8 n1[16], const u8 n2[16], const u8 a1[7], const u8 a2[7], u8 mackey[16], u8 ltk[16])
{
    static const u8 salt[16] = { 0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38, 0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60,
                                 0x83, 0xBE };
    u8 t[16], m[53] = { 0, 'b', 't', 'l', 'e' };
    bt_smp_cmac(salt, w, 32, t);
    memcpy(m + 5, n1, 16);
    memcpy(m + 21, n2, 16);
    memcpy(m + 37, a1, 7);
    memcpy(m + 44, a2, 7);
    m[51] = 0x01;                              /* length: 256 bits */
    bt_smp_cmac(t, m, 53, mackey);
    m[0] = 1;
    bt_smp_cmac(t, m, 53, ltk);
}

void bt_smp_f6(const u8 w[16], const u8 n1[16], const u8 n2[16], const u8 r[16], const u8 io[3], const u8 a1[7],
               const u8 a2[7], u8 out[16])
{
    u8 m[65];
    memcpy(m, n1, 16);
    memcpy(m + 16, n2, 16);
    memcpy(m + 32, r, 16);
    memcpy(m + 48, io, 3);
    memcpy(m + 51, a1, 7);
    memcpy(m + 58, a2, 7);
    bt_smp_cmac(w, m, 65, out);
}

u32 bt_smp_g2(const u8 u[32], const u8 v[32], const u8 x[16], const u8 y[16])
{
    u8 m[80], o[16];
    memcpy(m, u, 32);
    memcpy(m + 32, v, 32);
    memcpy(m + 64, y, 16);
    bt_smp_cmac(x, m, 80, o);
    return (u32)o[12] << 24 | (u32)o[13] << 16 | (u32)o[14] << 8 | o[15];
}

/* c1 (legacy confirm).  preq, pres: as sent (7 bytes, opcode first); ia, ra: display order. */
void bt_smp_c1(const u8 k[16], const u8 r[16], const u8 preq[7], const u8 pres[7], u8 iat, const u8 ia[6], u8 rat,
               const u8 ra[6], u8 out[16])
{
    u8 p1[16], p2[16] = { 0 }, b[16];
    rev(p1, pres, 7);
    rev(p1 + 7, preq, 7);
    p1[14] = rat;
    p1[15] = iat;
    memcpy(p2 + 4, ia, 6);
    memcpy(p2 + 10, ra, 6);
    for (int i = 0; i < 16; i++)
        b[i] = r[i] ^ p1[i];
    aes_e(k, b, b);
    for (int i = 0; i < 16; i++)
        b[i] ^= p2[i];
    aes_e(k, b, out);
}

void bt_smp_s1(const u8 k[16], const u8 r1[16], const u8 r2[16], u8 out[16])
{
    u8 b[16];
    memcpy(b, r1 + 8, 8);
    memcpy(b + 8, r2 + 8, 8);
    aes_e(k, b, out);
}

/* Resolvable private address (display order: prand, hash) of this IRK (big-endian)? */
bool bt_smp_resolve(const u8 irk[16], const u8 a[6])
{
    u8 b[16] = { 0 };
    if ((a[0] & 0xC0) != 0x40)
        return false;
    memcpy(b + 13, a, 3);
    aes_e(irk, b, b);
    return !memcmp(b + 13, a + 3, 3);
}

/* ---- PDUs ---- */
void bt_smp_rx(u16 handle, const u8 *p, size_t n)
{
    if (n < 1 || handle != q_handle || n > sizeof(q[0].d))
        return;                                /* a Security Request on an idle link: we encrypt anyway */
    if (p[0] == SMP_SECURITY_REQ || p[0] == SMP_KEYPRESS || q_count >= QN)
        return;
    int i = (q_head + q_count) % QN;
    memcpy(q[i].d, p, n);
    q[i].len = (u8)n;
    q_count++;
    bt_os_wake();
}

static int send(u16 h, const u8 *p, size_t n)
{
    u8 b[4 + 65];
    bt_put16(b, (u16)n);
    bt_put16(b + 2, L2CAP_CID_SMP);
    memcpy(b + 4, p, n);
    return bt_acl_send(h, b, n + 4, 2000);
}

static int fail(u16 h, u8 reason)
{
    const u8 p[2] = { SMP_FAILED, reason };
    send(h, p, 2);
    return -CZ_EAUTH;
}

/* The next PDU: its value (without the opcode, len bytes) reversed into out. */
static int get(u16 h, u8 op, u8 *out, size_t len, u64 dl)
{
    u64 now = bt_os_ms();
    int left = dl > now ? (int)CZ_MIN(dl - now, (u64)30000) : 0;
    if (BT_WAIT(q_count > 0 || !bt_conn_alive(h), left) < 0)
        return -CZ_ETIMEDOUT;
    if (!q_count)
        return -CZ_ENOTCONN;
    int i = q_head;
    int r = 0;
    if (q[i].d[0] == SMP_FAILED) {
        CZ_LOGW(BT_TAG, "LE pairing: the device says no (%u)", q[i].len > 1 ? q[i].d[1] : 0);
        r = -CZ_EAUTH;
    } else if (q[i].d[0] != op || q[i].len < len + 1) {
        CZ_LOGW(BT_TAG, "LE pairing: PDU %02x (%u bytes), expected %02x", q[i].d[0], q[i].len, op);
        r = fail(h, FAIL_UNSPECIFIED);
    } else {
        rev(out, q[i].d + 1, len);
    }
    q_head = (q_head + 1) % QN;
    q_count--;
    return r;
}

static int put(u16 h, u8 op, const u8 *be, size_t len)
{
    u8 b[17];
    b[0] = op;
    rev(b + 1, be, len);
    return send(h, b, len + 1);
}

#define TRY(x) do { int r_ = (x); if (r_ < 0) return r_; } while (0)

typedef struct {
    u16 h;
    u64 dl;
    const u8 *ia, *ra;                          /* display order = big-endian */
    u8  rat;
    u8  preq[7], pres[7];
    int method;
    u32 passkey;
} pair_t;

static u32 new_passkey(void)
{
    u32 r;
    do {
        cz_random_bytes(&r, sizeof(r));
    } while (r >= 4294000000u);                 /* no modulo bias */
    return r % 1000000;
}

static int legacy(pair_t *p, bt_le_keys_t *k)
{
    u8 tk[16] = { 0 }, mrand[16], srand[16], conf[16], sconf[16], stk[16], le[16];
    if (p->method == M_PASSKEY) {
        p->passkey = new_passkey();
        for (int i = 0; i < 4; i++)
            tk[15 - i] = (u8)(p->passkey >> (8 * i));
        bt_pair_show(p->ra, p->passkey);
    }
    cz_random_bytes(mrand, 16);
    bt_smp_c1(tk, mrand, p->preq, p->pres, 0, p->ia, p->rat, p->ra, conf);
    TRY(put(p->h, SMP_CONFIRM, conf, 16));
    TRY(get(p->h, SMP_CONFIRM, sconf, 16, p->dl));
    TRY(put(p->h, SMP_RANDOM, mrand, 16));
    TRY(get(p->h, SMP_RANDOM, srand, 16, p->dl));
    bt_smp_c1(tk, srand, p->preq, p->pres, 0, p->ia, p->rat, p->ra, conf);
    if (memcmp(conf, sconf, 16))
        return fail(p->h, FAIL_CONFIRM);
    bt_smp_s1(tk, srand, mrand, stk);
    rev(le, stk, 16);
    static const u8 zero[8];
    TRY(bt_le_encrypt(p->h, zero, zero, le));
    /* the real key comes over the encrypted link */
    u8 v[16];
    if (!(p->pres[6] & 0x01)) {
        CZ_LOGW(BT_TAG, "LE pairing: the device gives no key to keep");
        return -CZ_EAUTH;
    }
    TRY(get(p->h, SMP_LTK, v, 16, p->dl));
    rev(k->ltk, v, 16);
    TRY(get(p->h, SMP_EDIV_RAND, v, 10, p->dl));
    rev(k->rand, v, 8);
    rev(k->ediv, v + 8, 2);
    return 0;
}

static int secure(pair_t *p, bt_le_keys_t *k)
{
    u8 priv[CZ_EC_MAX_PRIV], pub[CZ_EC_MAX_PUB], peer[65], dh[CZ_EC_MAX_PRIV], b[65];
    size_t privl, publ;
    u8 na[16], nb[16], c[16], c2[16], r[16] = { 0 };
    if (cz_ec_keygen(CZ_EC_P256, priv, &privl, pub, &publ) < 0)
        return fail(p->h, FAIL_UNSPECIFIED);
    b[0] = SMP_PUBKEY;
    rev(b + 1, pub + 1, 32);
    rev(b + 33, pub + 33, 32);
    TRY(send(p->h, b, 65));
    if (p->method == M_PASSKEY) {
        p->passkey = new_passkey();
        for (int i = 0; i < 4; i++)
            r[15 - i] = (u8)(p->passkey >> (8 * i));
    }
    TRY(get(p->h, SMP_PUBKEY, b, 64, p->dl));   /* reversed as a whole: Y, X */
    peer[0] = 0x04;
    memcpy(peer + 1, b + 32, 32);
    memcpy(peer + 33, b, 32);
    /* our own key sent back would let the peer answer without the passkey */
    if (!memcmp(peer + 1, pub + 1, 32) || cz_ecdh(CZ_EC_P256, priv, privl, peer, 65, dh) != 32)
        return fail(p->h, FAIL_DHKEY);
    memset(priv, 0, sizeof(priv));
    const u8 *pka = pub + 1, *pkb = peer + 1;
    if (p->method == M_PASSKEY) {
        bt_pair_show(p->ra, p->passkey);
        for (int i = 0; i < 20; i++) {
            u8 z = (u8)(0x80 | (p->passkey >> i & 1));
            cz_random_bytes(na, 16);
            bt_smp_f4(pka, pkb, na, z, c);
            TRY(put(p->h, SMP_CONFIRM, c, 16));
            TRY(get(p->h, SMP_CONFIRM, c, 16, p->dl));
            TRY(put(p->h, SMP_RANDOM, na, 16));
            TRY(get(p->h, SMP_RANDOM, nb, 16, p->dl));
            bt_smp_f4(pkb, pka, nb, z, c2);
            if (memcmp(c, c2, 16))
                return fail(p->h, FAIL_CONFIRM);
        }
    } else {
        TRY(get(p->h, SMP_CONFIRM, c, 16, p->dl));
        cz_random_bytes(na, 16);
        TRY(put(p->h, SMP_RANDOM, na, 16));
        TRY(get(p->h, SMP_RANDOM, nb, 16, p->dl));
        bt_smp_f4(pkb, pka, nb, 0, c2);
        if (memcmp(c, c2, 16))
            return fail(p->h, FAIL_CONFIRM);
        if (p->method == M_NUMERIC && !bt_pair_confirm(p->ra, bt_smp_g2(pka, pkb, na, nb) % 1000000, p->dl))
            return fail(p->h, FAIL_NUMERIC);
    }
    u8 a[7] = { 0 }, bb[7] = { p->rat }, mk[16], ltk[16], io[3];
    memcpy(a + 1, p->ia, 6);
    memcpy(bb + 1, p->ra, 6);
    bt_smp_f5(dh, na, nb, a, bb, mk, ltk);
    rev(io, p->preq + 1, 3);
    bt_smp_f6(mk, na, nb, r, io, a, bb, c);
    TRY(put(p->h, SMP_DHCHECK, c, 16));
    TRY(get(p->h, SMP_DHCHECK, c, 16, p->dl));
    rev(io, p->pres + 1, 3);
    bt_smp_f6(mk, nb, na, r, io, bb, a, c2);
    if (memcmp(c, c2, 16))
        return fail(p->h, FAIL_DHKEY);
    rev(k->ltk, ltk, 16);
    k->sc = true;
    return bt_le_encrypt(p->h, k->rand, k->ediv, k->ltk);
}

static int pair_run(pair_t *p, int io_cap, bt_le_keys_t *k)
{
    bool io = io_cap != CZ_BT_IO_NO_IO;
    const u8 preq[7] = { SMP_REQ, (u8)io_cap, 0, (u8)(AUTH_BOND | AUTH_SC | (io ? AUTH_MITM : 0)), 16, 0x00, 0x03 };
    u8 v[7];
    memcpy(p->preq, preq, 7);
    TRY(send(p->h, preq, 7));
    TRY(get(p->h, SMP_RSP, v, 6, p->dl));
    p->pres[0] = SMP_RSP;
    rev(p->pres + 1, v, 6);
    int rio = p->pres[1], auth = p->pres[3];
    if (p->pres[4] < 16)
        return fail(p->h, FAIL_KEY_SIZE);
    bool sc = (auth & AUTH_SC) != 0;
    p->method = M_JUST_WORKS;
    if (io && (rio == 2 || rio == 4))                       /* it has a keyboard: type our number there */
        p->method = M_PASSKEY;
    if (io_cap == CZ_BT_IO_DISPLAY_YESNO && sc && (rio == 1 || rio == 4))
        p->method = M_NUMERIC;
    CZ_LOGI(BT_TAG, "LE pairing: %s, %s", sc ? "secure connections" : "legacy",
            p->method == M_PASSKEY ? "passkey" : p->method == M_NUMERIC ? "numeric comparison" : "just works");
    k->mitm = p->method != M_JUST_WORKS;
    TRY(sc ? secure(p, k) : legacy(p, k));
    if (p->pres[6] & 0x02) {                                /* identity: the key of its private addresses */
        u8 id[7];
        TRY(get(p->h, SMP_IRK, k->irk, 16, p->dl));
        TRY(get(p->h, SMP_ID_ADDR, id, 7, p->dl));
        memcpy(k->id_addr, id, 6);
        k->id_type = id[6] & 1;
        k->has_irk = true;
    }
    return 0;
}

int bt_smp_pair(u16 handle, const u8 ia[6], const u8 ra[6], u8 rat, int io_cap, bt_le_keys_t *k, u64 dl)
{
    pair_t p;
    memset(&p, 0, sizeof(p));
    memset(k, 0, sizeof(*k));
    p.h = handle;
    p.dl = dl;
    p.ia = ia;
    p.ra = ra;
    p.rat = rat & 1;
    q_head = q_count = 0;
    q_handle = handle;
    int r = pair_run(&p, io_cap, k);
    q_handle = 0xFFFF;
    return r;
}
