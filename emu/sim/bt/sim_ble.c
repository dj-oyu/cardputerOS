/* The LE side of the simulated keyboard: AES-128, the pairing functions of
 * the Security Manager as the peripheral (legacy; LE Secure Connections when
 * the host program lends P-256, bt_sim_set_ec), and a GATT server with the
 * HID service.  Written against the specification, not shared with
 * drivers/bt, so that the two check each other.  Plain C99. */
#include "sim_ble.h"
#include <string.h>

/* ---- AES-128 encryption (byte oriented; the S-box is computed) ---- */
static uint8_t sbox[256];
static uint8_t xt(uint8_t a) { return (uint8_t)(a << 1 ^ (a >> 7) * 0x1B); }

static void sbox_init(void)
{
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ xt(p));                          /* p * 3 */
        q ^= (uint8_t)(q << 1);                            /* q / 3 */
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        q ^= (uint8_t)((q >> 7) * 0x09);
        uint8_t x = q, r = q;
        for (int i = 0; i < 4; i++) {
            x = (uint8_t)(x << 1 | x >> 7);
            r ^= x;
        }
        sbox[p] = r ^ 0x63;
    } while (p != 1);
    sbox[0] = 0x63;
}

void sim_aes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t k[16], s[16], t[16], rc = 1;
    if (!sbox[0])
        sbox_init();
    memcpy(k, key, 16);
    for (int i = 0; i < 16; i++)
        s[i] = in[i] ^ k[i];
    for (int r = 1; r <= 10; r++) {
        for (int i = 0; i < 16; i++)
            t[i] = sbox[s[(i + 4 * (i % 4)) % 16]];        /* SubBytes + ShiftRows */
        for (int c = 0; c < 4 && r < 10; c++) {
            uint8_t *a = t + 4 * c, all = a[0] ^ a[1] ^ a[2] ^ a[3], first = a[0];
            for (int i = 0; i < 4; i++)
                a[i] ^= all ^ xt((uint8_t)(a[i] ^ (i < 3 ? a[i + 1] : first)));
        }
        for (int i = 0; i < 4; i++)
            k[i] ^= sbox[k[12 + (i + 1) % 4]] ^ (i ? 0 : rc);
        for (int i = 4; i < 16; i++)
            k[i] ^= k[i - 4];
        rc = xt(rc);
        for (int i = 0; i < 16; i++)
            s[i] = t[i] ^ k[i];
    }
    memcpy(out, s, 16);
}

static void cmac(const uint8_t key[16], const uint8_t *m, size_t n, uint8_t out[16])
{
    uint8_t k[16] = { 0 }, x[16] = { 0 };
    sim_aes(key, k, k);
    for (int r = 0; r < (n % 16 || !n ? 2 : 1); r++) {
        int top = k[0] & 0x80;
        for (int i = 0; i < 16; i++)
            k[i] = (uint8_t)(k[i] << 1 | (i < 15 ? k[i + 1] >> 7 : 0));
        if (top)
            k[15] ^= 0x87;
    }
    while (n > 16) {
        for (int i = 0; i < 16; i++)
            x[i] ^= m[i];
        sim_aes(key, x, x);
        m += 16;
        n -= 16;
    }
    for (size_t i = 0; i < 16; i++)
        x[i] ^= k[i] ^ (i < n ? m[i] : i == n ? 0x80 : 0);
    sim_aes(key, x, out);
}

static void rev(uint8_t *o, const uint8_t *i, size_t n) { for (size_t k = 0; k < n; k++) o[k] = i[n - 1 - k]; }
static void app(uint8_t *m, size_t *n, const uint8_t *p, size_t l) { memcpy(m + *n, p, l); *n += l; }

static void f4(const uint8_t *u, const uint8_t *v, const uint8_t *x, uint8_t z, uint8_t *out)
{
    uint8_t m[65];
    size_t n = 0;
    app(m, &n, u, 32); app(m, &n, v, 32); app(m, &n, &z, 1);
    cmac(x, m, n, out);
}

static void f6(const uint8_t *w, const uint8_t *n1, const uint8_t *n2, const uint8_t *r, const uint8_t *io,
               const uint8_t *a1, const uint8_t *a2, uint8_t *out)
{
    uint8_t m[65];
    size_t n = 0;
    app(m, &n, n1, 16); app(m, &n, n2, 16); app(m, &n, r, 16); app(m, &n, io, 3);
    app(m, &n, a1, 7); app(m, &n, a2, 7);
    cmac(w, m, n, out);
}

/* ---- Security Manager, peripheral ---- */
static void smp_send(sim_ble_t *b, uint8_t op, const uint8_t *be, size_t n)
{
    uint8_t p[65];
    p[0] = op;
    rev(p + 1, be, n);
    b->send(b->ctx, 0x0006, p, n + 1);
}

static void smp_fail(sim_ble_t *b, uint8_t why)
{
    smp_send(b, 5, &why, 1);
    b->smp = 0;
}

static void c1(sim_ble_t *b, const uint8_t *r, uint8_t *out)
{
    uint8_t p1[16], p2[16] = { 0 }, x[16];
    rev(p1, b->pres, 7);
    rev(p1 + 7, b->preq, 7);
    p1[14] = b->own_type;
    p1[15] = 0;
    memcpy(p2 + 4, b->peer, 6);
    memcpy(p2 + 10, b->own, 6);
    for (int i = 0; i < 16; i++) x[i] = r[i] ^ p1[i];
    sim_aes(b->tk, x, x);
    for (int i = 0; i < 16; i++) x[i] ^= p2[i];
    sim_aes(b->tk, x, out);
}

static void confirm_send(sim_ble_t *b)
{
    uint8_t c[16];
    b->rnd(b->nb, 16);
    if (b->sc) {
        uint32_t pk = b->passkey;
        uint8_t z = b->use_passkey ? (uint8_t)(0x80 | (pk >> b->round & 1)) : 0;
        f4(b->pub, b->peer_pub, b->nb, z, c);
    } else {
        c1(b, b->nb, c);
    }
    smp_send(b, 3, c, 16);
}

/* The user typed the number: go on with what waited for it. */
void sim_ble_passkey(sim_ble_t *b, uint32_t pk)
{
    b->passkey = pk;
    b->have_passkey = 1;
    memset(b->tk, 0, 16);
    for (int i = 0; i < 4; i++)
        b->tk[15 - i] = (uint8_t)(pk >> (8 * i));
    if (b->confirm_waits) {
        b->confirm_waits = 0;
        confirm_send(b);
    }
}

static void smp_rx(sim_ble_t *b, const uint8_t *p, size_t n)
{
    uint8_t v[64], c[16];
    if (n < 1 || n > 65)
        return;
    rev(v, p + 1, n - 1);
    switch (p[0]) {
    case 1: {
        if (n < 7)
            return;
        memcpy(b->preq, p, 7);
        b->sc = b->want_sc && b->ec_keygen && (p[3] & 8);
        b->use_passkey = b->io == 2 && p[1] != 3;
        b->have_passkey = b->confirm_waits = b->round = 0;
        memset(b->tk, 0, 16);
        uint8_t r[7] = { 2, b->io, 0, (uint8_t)(1 | (b->io == 2 ? 4 : 0) | (b->sc ? 8 : 0)), 16, 0, 3 };
        memcpy(b->pres, r, 7);
        b->send(b->ctx, 0x0006, r, 7);
        b->smp = 1;
        break;
    }
    case 0x0C:
        if (!b->sc || n < 65)
            break;
        memcpy(b->peer_pub, v + 32, 32);
        memcpy(b->peer_pub + 32, v, 32);
        b->ec_keygen(b->priv, b->pub);
        rev(v, b->pub, 64);                                 /* X and Y little-endian each */
        {
            uint8_t k[65];
            k[0] = 0x0C;
            memcpy(k + 1, v + 32, 32);
            memcpy(k + 33, v, 32);
            b->send(b->ctx, 0x0006, k, 65);
        }
        if (b->ec_dh(b->priv, b->peer_pub, b->dh)) {
            smp_fail(b, 11);
            break;
        }
        if (!b->use_passkey)
            confirm_send(b);
        break;
    case 3:
        memcpy(b->peer_conf, v, 16);
        if (b->use_passkey && !b->have_passkey)
            b->confirm_waits = 1;
        else
            confirm_send(b);
        break;
    case 4:
        memcpy(b->na, v, 16);
        if (!b->sc) {
            c1(b, b->na, c);
            if (memcmp(c, b->peer_conf, 16)) {
                smp_fail(b, 4);
                break;
            }
            smp_send(b, 4, b->nb, 16);
            memcpy(v, b->nb + 8, 8);
            memcpy(v + 8, b->na + 8, 8);
            sim_aes(b->tk, v, b->stk);
            b->have_stk = 1;
            break;
        }
        if (b->use_passkey) {
            f4(b->peer_pub, b->pub, b->na, (uint8_t)(0x80 | (b->passkey >> b->round & 1)), c);
            if (memcmp(c, b->peer_conf, 16)) {
                smp_fail(b, 4);
                break;
            }
            b->round++;
        }
        smp_send(b, 4, b->nb, 16);
        break;
    case 0x0D: {
        static const uint8_t salt[16] = { 0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38,
                                          0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE };
        uint8_t t[16], mk[16], a[7] = { 0 }, o[7], m[53], io[3], r[16] = { 0 };
        if (!b->sc || (b->use_passkey && b->round != 20)) {
            smp_fail(b, 8);
            break;
        }
        o[0] = b->own_type;
        memcpy(a + 1, b->peer, 6);
        memcpy(o + 1, b->own, 6);
        cmac(salt, b->dh, 32, t);
        size_t l = 0;
        app(m, &l, (const uint8_t *)"\0btle", 5);
        app(m, &l, b->na, 16); app(m, &l, b->nb, 16); app(m, &l, a, 7); app(m, &l, o, 7);
        app(m, &l, (const uint8_t *)"\1\0", 2);
        cmac(t, m, l, mk);
        m[0] = 1;
        cmac(t, m, l, b->ltk);
        if (b->use_passkey)
            memcpy(r, b->tk, 16);
        rev(io, b->preq + 1, 3);
        f6(mk, b->na, b->nb, r, io, a, o, c);
        if (memcmp(c, v, 16)) {
            smp_fail(b, 11);
            break;
        }
        rev(io, b->pres + 1, 3);
        f6(mk, b->nb, b->na, r, io, o, a, c);
        smp_send(b, 0x0D, c, 16);
        memset(b->ediv_rand, 0, 10);
        b->bonded = 1;
        break;
    }
    case 5:
        b->smp = 0;
        break;
    default:
        break;
    }
}

static void keys_give(sim_ble_t *b)
{
    uint8_t v[16];
    if (!b->sc) {
        b->rnd(b->ltk, 16);
        b->rnd(b->ediv_rand, 10);
        b->bonded = 1;
        smp_send(b, 6, b->ltk, 16);
        memcpy(v, b->ediv_rand + 2, 8);                     /* rand and ediv, both big-endian here */
        memcpy(v + 8, b->ediv_rand, 2);
        smp_send(b, 7, v, 10);
    }
    smp_send(b, 8, b->irk, 16);
    memcpy(v, b->own, 6);
    v[6] = b->own_type;
    smp_send(b, 9, v, 7);
    b->smp = 0;
}

int sim_ble_encrypt(sim_ble_t *b, const uint8_t rnd[8], const uint8_t ediv[2], const uint8_t ltk[16])
{
    uint8_t k[16], er[10];
    rev(k, ltk, 16);
    rev(er, ediv, 2);
    rev(er + 2, rnd, 8);
    if (b->smp && !b->sc && b->have_stk && !memcmp(k, b->stk, 16))
        return 0;
    return b->bonded && !memcmp(k, b->ltk, 16) && !memcmp(er, b->ediv_rand, 10) ? 0 : 0x06;
}

void sim_ble_encrypted(sim_ble_t *b)
{
    b->enc = 1;
    if (b->smp)
        keys_give(b);
}

/* ---- GATT: one HID service ---- */
typedef struct { uint16_t type; uint8_t len; uint8_t v[5]; } attr_t;    /* handle = index + 1 */
#define CH(props, value, uuid) { 0x2803, 5, { props, value, 0, (uuid) & 0xFF, (uuid) >> 8 } }
static const attr_t attrs[] = {
    { 0x2800, 2, { 0x00, 0x18 } },                          /* 1: GAP service, before the HID one */
    CH(0x02, 3, 0x2A00), { 0x2A00, 2, { 'K', 'B' } },
    { 0x2800, 2, { 0x12, 0x18 } },                          /* 4: HID service 4..18 */
    CH(0x02, 6, 0x2A4B), { 0x2A4B, 0, { 0 } },              /* 6: report map */
    CH(0x12, 8, 0x2A4D), { 0x2A4D, 0, { 0 } },              /* 8: keys, report 1 */
    { 0x2902, 2, { 0 } }, { 0x2908, 2, { 1, 1 } },
    CH(0x0E, 12, 0x2A4D), { 0x2A4D, 1, { 0 } },             /* 12: lights, report 1 output */
    { 0x2908, 2, { 1, 2 } },
    CH(0x12, 15, 0x2A4D), { 0x2A4D, 0, { 0 } },             /* 15: mouse, report 2 */
    { 0x2902, 2, { 0 } }, { 0x2908, 2, { 2, 1 } },
    { 0x2901, 0, { 0 } },
};
#define NATTR ((int)(sizeof(attrs) / sizeof(attrs[0])))
#define HID_LAST 18

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void att_error(sim_ble_t *b, uint8_t op, uint16_t h, uint8_t code)
{
    uint8_t r[5] = { 0x01, op, (uint8_t)h, (uint8_t)(h >> 8), code };
    b->send(b->ctx, 0x0004, r, 5);
}

static void att_rx(sim_ble_t *b, const uint8_t *p, size_t n)
{
    uint8_t r[64];
    size_t o = 2, mtu = b->mtu ? b->mtu : 23;
    if (n < 3)
        return;
    uint16_t h = g16(p + 1);
    switch (p[0]) {
    case 0x02:
        b->mtu = g16(p + 1) < 48 ? g16(p + 1) : 48;
        r[0] = 0x03;
        p16(r + 1, 48);
        b->send(b->ctx, 0x0004, r, 3);
        break;
    case 0x06:                                              /* find by type value: a service */
        if (n == 9 && h <= 4 && g16(p + 7) == 0x1812) {
            uint8_t a[5] = { 0x07, 4, 0, HID_LAST, 0 };
            b->send(b->ctx, 0x0004, a, 5);
        } else {
            att_error(b, p[0], h, 0x0A);
        }
        break;
    case 0x08:                                              /* read by type: characteristics */
        r[0] = 0x09;
        r[1] = 7;
        for (int i = h ? h : 1; n >= 7 && i <= NATTR && i <= g16(p + 3) && o + 7 <= mtu; i++)
            if (attrs[i - 1].type == g16(p + 5) && attrs[i - 1].type == 0x2803) {
                p16(r + o, (uint16_t)i);
                memcpy(r + o + 2, attrs[i - 1].v, 5);
                o += 7;
            }
        if (o == 2)
            att_error(b, p[0], h, 0x0A);
        else
            b->send(b->ctx, 0x0004, r, o);
        break;
    case 0x04:                                              /* find information: descriptors */
        r[0] = 0x05;
        r[1] = 1;
        for (int i = h ? h : 1; n >= 5 && i <= NATTR && i <= g16(p + 3) && o + 4 <= mtu; i++) {
            p16(r + o, (uint16_t)i);
            p16(r + o + 2, attrs[i - 1].type);
            o += 4;
        }
        if (o == 2)
            att_error(b, p[0], h, 0x0A);
        else
            b->send(b->ctx, 0x0004, r, o);
        break;
    case 0x0A:
    case 0x0C: {
        size_t off = p[0] == 0x0C && n >= 5 ? g16(p + 3) : 0;
        if (h < 1 || h > NATTR) {
            att_error(b, p[0], h, 0x01);
            break;
        }
        if (!b->enc) {
            att_error(b, p[0], h, 0x0F);
            break;
        }
        const uint8_t *v = h == 6 ? b->map : attrs[h - 1].v;
        size_t l = h == 6 ? b->map_len : attrs[h - 1].len;
        if (off > l) {
            att_error(b, p[0], h, 0x07);
            break;
        }
        r[0] = p[0] + 1;
        l = l - off < mtu - 1 ? l - off : mtu - 1;
        memcpy(r + 1, v + off, l);
        b->send(b->ctx, 0x0004, r, l + 1);
        break;
    }
    case 0x12:
    case 0x52:
        if (b->enc && h == 12 && n == 4)
            b->leds = p[3];
        if (b->enc && (h == 9 || h == 16) && n == 5)
            b->notify[h == 16] = p[3] & 1;
        if (p[0] == 0x12) {
            if (b->enc) {
                r[0] = 0x13;
                b->send(b->ctx, 0x0004, r, 1);
            } else {
                att_error(b, p[0], h, 0x0F);
            }
        }
        break;
    default:
        if (!(p[0] & 0x41))
            att_error(b, p[0], h, 0x06);
        break;
    }
}

void sim_ble_rx(sim_ble_t *b, uint16_t cid, const uint8_t *p, size_t n)
{
    if (cid == 0x0006)
        smp_rx(b, p, n);
    else if (cid == 0x0004)
        att_rx(b, p, n);
}

void sim_ble_link(sim_ble_t *b)
{
    b->smp = b->enc = b->have_stk = 0;
    b->mtu = 23;
}

int sim_ble_report(sim_ble_t *b, const uint8_t *rep, size_t n)
{
    uint8_t p[32] = { 0x1B, rep[0] == 2 ? 15 : 8, 0 };
    if (!b->enc || !b->notify[rep[0] == 2] || n < 2 || n > 24)
        return -1;
    memcpy(p + 3, rep + 1, n - 1);
    b->send(b->ctx, 0x0004, p, n + 2);
    return 0;
}
