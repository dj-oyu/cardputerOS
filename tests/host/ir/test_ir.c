/* Host tests for the portable part of drivers/ir. */
#include "ir_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

static cz_ir_signal_t sig(int p, u32 a, u32 c) { return (cz_ir_signal_t){ .proto = (u8)p, .address = a, .command = c }; }

/* What a receiver module makes of it: longer marks, shorter spaces, jitter. */
static void distort(u32 *d, int n, int stretch)
{
    for (int i = 0; i < n; i++)
        d[i] = (u32)((int)d[i] + (i & 1 ? -stretch : stretch) + rand() % 41 - 20);
}

static int enc(const cz_ir_signal_t *s, bool tog, bool rep, u32 *d, u32 *per)
{
    return cz_ir_encode(s, tog, rep, d, 256, per, NULL, NULL);
}

static void test_roundtrip(void)
{
    static const struct { int p; u32 a, c; } v[] = {
        { CZ_IR_NEC, 0x04, 0x08 }, { CZ_IR_NEC, 0xFF, 0x00 }, { CZ_IR_NECEXT, 0xFB04, 0x1234 },
        { CZ_IR_NECEXT, 0xFFFF, 0xFFFF }, { CZ_IR_NECEXT, 0, 0 }, { CZ_IR_SAMSUNG32, 0x07, 0x02 },
        { CZ_IR_KASEIKYO, 0x200280, 0x3D0 }, { CZ_IR_KASEIKYO, 0x3FFFFFF, 0x3FF }, { CZ_IR_KASEIKYO, 0, 0 },
        { CZ_IR_SIRC, 0x01, 0x15 }, { CZ_IR_SIRC, 0x1F, 0x7F }, { CZ_IR_SIRC, 0, 0 }, { CZ_IR_SIRC15, 0xA4, 0x15 },
        { CZ_IR_SIRC20, 0x1FFF, 0x2A }, { CZ_IR_RC5, 0, 0 }, { CZ_IR_RC5, 31, 63 }, { CZ_IR_RC5, 5, 0x35 },
        { CZ_IR_RC5X, 5, 0x35 }, { CZ_IR_RC6, 0, 0x0C }, { CZ_IR_RC6, 0xFF, 0xFF }, { CZ_IR_RC6, 0x55, 0xAA },
        { CZ_IR_RC6, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); i++)
        for (int st = -60; st <= 100; st += 40)
            for (int tog = 0; tog < 2; tog++) {
                u32 d[256], per;
                cz_ir_signal_t s = sig(v[i].p, v[i].a, v[i].c), o;
                int n = enc(&s, tog, false, d, &per);
                CHECK(n > 10 && (n & 1));
                u32 sum = 0;
                for (int k = 0; k < n; k++)
                    sum += d[k];
                CHECK(sum + 5500 < per);        /* the gap separates the frames */
                distort(d, n, st);
                bool ok = cz_ir_decode(d, n, &o);
                CHECK(ok && o.proto == v[i].p && o.address == v[i].a && o.command == v[i].c);
                if (!ok || o.proto != v[i].p)
                    printf("  %s a=%x c=%x stretch=%d -> %d\n", cz_ir_proto_name(v[i].p), v[i].a, v[i].c, st, o.proto);
            }
}

/* Known frames, bit by bit. */
static void test_vectors(void)
{
    u32 d[256], per, hz;
    int min;
    cz_ir_signal_t s = sig(CZ_IR_KASEIKYO, 0x200280, 0x3D0);     /* Panasonic TV power: 02 20 80 00 3D BD */
    static const u8 pana[6] = { 0x02, 0x20, 0x80, 0x00, 0x3D, 0xBD };
    int n = enc(&s, false, false, d, &per);
    CHECK(n == 99);
    for (int i = 0; i < 48; i++)
        CHECK((d[3 + 2 * i] > 900) == ((pana[i / 8] >> (i % 8)) & 1));
    s = sig(CZ_IR_NEC, 0x04, 0x08);
    static const u8 nec[4] = { 0x04, 0xFB, 0x08, 0xF7 };
    CHECK(enc(&s, false, false, d, &per) == 67 && per == 108000);
    for (int i = 0; i < 32; i++)
        CHECK((d[3 + 2 * i] > 900) == ((nec[i / 8] >> (i % 8)) & 1));
    CHECK(enc(&s, false, true, d, &per) == 3 && d[1] == 2250);
    s = sig(CZ_IR_SIRC, 1, 0x15);                                 /* Sony TV power: 0xA90 MSB first */
    CHECK(cz_ir_encode(&s, false, false, d, 256, &per, &min, &hz) == 25 && min == 3 && hz == 40000 && per == 45000);
    for (int i = 0; i < 12; i++)
        CHECK((d[2 + 2 * i] > 900) == ((0xA90 >> (11 - i)) & 1));
    s = sig(CZ_IR_RC5, 0, 12);                                    /* 11 0 00000 001100 */
    static const u32 rc5[] = { 889, 889, 1778, 889, 889, 889, 889, 889, 889, 889, 889, 889, 889, 889, 889, 889, 889,
                               1778, 889, 889, 1778, 889, 889 };
    n = enc(&s, false, false, d, &per);
    CHECK(n == 23 && !memcmp(d, rc5, sizeof(rc5)));
    s = sig(CZ_IR_RAW, 0, 0);
    CHECK(enc(&s, false, false, d, &per) == -CZ_EINVAL);
    s = sig(CZ_IR_NEC, 0, 0);
    CHECK(cz_ir_encode(&s, false, false, d, 10, NULL, NULL, NULL) == -CZ_ENOSPC);
}

/* frames of s as captured: count of them, the first cut by cut durations */
static int capture(u32 *d, const cz_ir_signal_t *s, int count, bool nec_repeat, int cut)
{
    int n = 0;
    for (int k = 0; k < count; k++) {
        u32 f[256], per, sum = 0;
        int m = enc(s, false, nec_repeat && k, f, &per);
        for (int i = 0; i < m; i++)
            sum += f[i];
        int from = k ? 0 : cut;
        if (k)
            d[n++] = per - sum;
        memcpy(d + n, f + from, (size_t)(m - from) * 4);
        n += m - from;
    }
    /* jitter, but the gaps stay */
    for (int i = 0; i < n; i++)
        if (d[i] < 9500)
            d[i] += (u32)((i & 1 ? -50 : 50) + rand() % 21 - 10);
    return n;
}

static void test_learn(void)
{
    static u32 d[4096];
    cz_ir_signal_t s, o;
    s = sig(CZ_IR_NEC, 0x10, 0x20);
    CHECK(cz_ir_learn(d, capture(d, &s, 1, true, 0), &o) == 0 && o.proto == CZ_IR_NEC && o.command == 0x20);
    CHECK(cz_ir_learn(d, capture(d, &s, 5, true, 0), &o) == 0 && o.proto == CZ_IR_NEC && !o.raw);
    s = sig(CZ_IR_SIRC, 1, 0x15);
    CHECK(cz_ir_learn(d, capture(d, &s, 3, false, 0), &o) == 0 && o.proto == CZ_IR_SIRC);
    CHECK(cz_ir_learn(d, capture(d, &s, 4, false, 6), &o) == 0 && o.proto == CZ_IR_SIRC);   /* cut first frame */
    s = sig(CZ_IR_SIRC20, 0x1FFF, 0x7F);                        /* the shortest gap */
    CHECK(cz_ir_learn(d, capture(d, &s, 3, false, 0), &o) == 0 && o.proto == CZ_IR_SIRC20);

    /* noise */
    u32 noise[] = { 80, 3000, 60, 20000, 100, 700, 90 };
    CHECK(cz_ir_learn(noise, 7, &o) == -CZ_EINVAL);
    CHECK(cz_ir_learn(noise, 0, &o) == -CZ_EINVAL);
    u32 rep[] = { 9000, 2250, 560, 96000, 9000, 2250, 560 };
    CHECK(cz_ir_learn(rep, 7, &o) == -CZ_EINVAL);

    /* a stray flash before the signal */
    d[0] = 90;
    d[1] = 30000;
    s = sig(CZ_IR_NEC, 0x10, 0x20);
    int n = 2 + capture(d + 2, &s, 2, true, 0);
    CHECK(cz_ir_learn(d, n, &o) == 0 && o.proto == CZ_IR_NEC);

    /* an unknown code repeated: at most three frames with the gap between */
    for (int count = 1; count <= 6; count++) {
        n = 0;
        for (int k = 0; k < count; k++) {
            if (k)
                d[n++] = 25000;
            for (int i = 0; i < 41; i++)
                d[n++] = (i % 7 == 3 ? 1000 : 500) + (u32)(rand() % 30);
        }
        CHECK(cz_ir_learn(d, n, &o) == 0 && o.proto == CZ_IR_RAW && o.n == CZ_MIN(count, 3) * 42 - 1);
        if (count > 1)
            CHECK(o.raw[41] == 25000);
        cz_ir_signal_free(&o);
    }
    /* an air conditioner: two different frames stay together */
    n = 0;
    for (int part = 0; part < 2; part++) {
        if (part)
            d[n++] = 10000;
        d[n++] = 3456;
        d[n++] = 1728;
        for (int i = 0; i < (part ? 152 : 64); i++) {
            d[n++] = 432;
            d[n++] = i % 3 ? 432 : 1296;
        }
        d[n++] = 432;
    }
    CHECK(cz_ir_learn(d, n, &o) == 0 && o.proto == CZ_IR_RAW && o.n == n && !memcmp(o.raw, d, (size_t)n * 4));
    char b[64];
    cz_ir_describe(&o, b, sizeof(b));
    CHECK(!strcmp(b, "AEHA  64 bits and more"));
    cz_ir_signal_free(&o);
    /* a 40-bit AEHA light remote, held: three equal frames, 75 ms apart */
    {
        static const u8 code[5] = { 0x2C, 0x52, 0x09, 0x2D, 0x24 };
        u32 h[3 * 84];
        int m = 0;
        for (int k = 0; k < 3; k++) {
            if (k)
                h[m++] = 75000;
            h[m++] = 3515 + (u32)k * 10;
            h[m++] = 1724;
            for (int i = 0; i < 40; i++) {
                h[m++] = 424 + (u32)(i + k) % 3 * 15;
                h[m++] = code[i / 8] >> (i % 8) & 1 ? 1320 : 446;
            }
            h[m++] = 424;
        }
        CHECK(cz_ir_learn(h, m, &o) == 0 && o.proto == CZ_IR_RAW && o.n == m);
        cz_ir_describe(&o, b, sizeof(b));
        CHECK(!strcmp(b, "AEHA  40 bits"));
        cz_ir_signal_free(&o);
    }
    /* one AEHA frame of 88 bits */
    CHECK(cz_ir_learn(d + 132, 3 + 2 * 152, &o) == 0 && o.proto == CZ_IR_RAW);
    cz_ir_describe(&o, b, sizeof(b));
    CHECK(!strcmp(b, "AEHA  152 bits"));
    cz_ir_signal_free(&o);
    /* longer than a signal may be */
    for (n = 0; n < 1501; n++)
        d[n] = 500 + (u32)(n * 7 % 13) * 100;
    CHECK(cz_ir_learn(d, n, &o) == -CZ_EINVAL);
    /* random input must not crash */
    for (int r = 0; r < 20000; r++) {
        n = rand() % 200;
        for (int i = 0; i < n; i++)
            d[i] = (u32)(rand() % 4 ? rand() % 2000 : rand() % 30000);
        if (cz_ir_learn(d, n, &o) == 0) {
            cz_ir_describe(&o, b, sizeof(b));
            cz_ir_signal_free(&o);
        }
    }
}

static int parse(const char *t, cz_ir_remote_t *r) { return cz_ir_parse(t, strlen(t), r); }

static void test_file(void)
{
    static const char f[] =
        "Filetype: IR signals file\r\nVersion: 1\r\n# \r\nname: Power\r\ntype: parsed\r\nprotocol: NEC\r\n"
        "address: 04 00 00 00\r\ncommand: 08 00 00 00\r\n# comment: x\r\nname: \xE5\x86\xB7\xE6\x88\xBF 25\n"
        "type: raw\nfrequency: 37500\nduty_cycle: 0.330000\ndata: 9000 4500 560 560 560\n#\n"
        "name: TV\ntype: parsed\nprotocol: Kaseikyo\naddress: 80 02 20 00\ncommand: D0 03 00 00\n#\n"
        "name: Old\ntype: parsed\nprotocol: Pioneer\naddress: A5 00 00 00\ncommand: 1c 00 00 00";
    cz_ir_remote_t r, q;
    CHECK(parse(f, &r) == 0);
    CHECK(r.n == 4);
    CHECK(!strcmp(r.b[0].name, "Power") && r.b[0].sig.proto == CZ_IR_NEC && r.b[0].sig.address == 4 &&
          r.b[0].sig.command == 8);
    CHECK(r.b[1].sig.proto == CZ_IR_RAW && r.b[1].sig.n == 5 && r.b[1].sig.hz == 37500 && r.b[1].sig.duty == 33 &&
          r.b[1].sig.raw[1] == 4500);
    CHECK(r.b[2].sig.proto == CZ_IR_KASEIKYO && r.b[2].sig.address == 0x200280 && r.b[2].sig.command == 0x3D0);
    CHECK(r.b[3].sig.proto == CZ_IR_UNSUPPORTED && !strcmp(r.b[3].sig.proto_name, "Pioneer"));

    char *t, *t2;
    size_t n, n2;
    CHECK(cz_ir_format(&r, &t, &n) == 0);
    CHECK(cz_ir_parse(t, n, &q) == 0 && q.n == 4);
    CHECK(cz_ir_format(&q, &t2, &n2) == 0 && n == n2 && !memcmp(t, t2, n));
    static const char keep[] = "protocol: Pioneer\naddress: A5 00 00 00\ncommand: 1C 00 00 00\n";
    CHECK(n > sizeof(keep) && !memcmp(t + n - (sizeof(keep) - 1), keep, sizeof(keep) - 1));
    cz_ir_remote_remove(&q, 1);
    CHECK(q.n == 3 && !strcmp(q.b[1].name, "TV"));
    cz_ir_remote_free(&q);
    /* any prefix: an error or a remote, no crash */
    for (size_t i = 0; i <= n; i++) {
        char *c = malloc(i + 1);
        memcpy(c, t, i);
        if (cz_ir_parse(c, i, &q) == 0)
            cz_ir_remote_free(&q);
        free(c);
    }
    free(t);
    free(t2);
    cz_ir_remote_free(&r);

#define H "Filetype: IR signals file\nVersion: 1\n"
#define B(name) "name: " name "\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n"
    /* keys: kept, a second use and nonsense dropped, the others get the free ones in order */
    CHECK(parse(H "# key: 5\n" B("a") "#\n" B("b") "# key: 5\r\n" B("c") "# key: qq\n" B("d") "#key:M\n" B("e")
                "# key: Q\n" B("f"), &r) == 0 && r.n == 6);
    CHECK(r.b[0].key == '5' && !r.b[1].key && r.b[2].key == '5' && !r.b[3].key && r.b[4].key == 'M' && !r.b[5].key);
    cz_ir_keys_assign(&r);
    CHECK(r.b[0].key == '5' && r.b[1].key == '4' && r.b[2].key == '6' && r.b[3].key == '7' && r.b[4].key == 'M' &&
          r.b[5].key == '8');
    CHECK(cz_ir_key_find(&r, 'M') == 4 && cz_ir_key_find(&r, 'Q') == -1 && cz_ir_key_find(&r, 0) == -1 &&
          cz_ir_key_free(&r) == '9');
    CHECK(cz_ir_format(&r, &t, &n) == 0 && cz_ir_parse(t, n, &q) == 0 && q.n == 6 && q.b[2].key == '6' &&
          q.b[4].key == 'M');
    free(t);
    cz_ir_remote_free(&q);
    for (int i = 0; i < 40; i++) {             /* more buttons than keys */
        cz_ir_signal_t s = { .proto = CZ_IR_NEC };
        CHECK(cz_ir_remote_add(&r, "x", &s) == 0);
    }
    cz_ir_keys_assign(&r);
    CHECK(r.b[27].key == 'N' && !r.b[28].key && !r.b[45].key && !cz_ir_key_free(&r));
    cz_ir_remote_free(&r);
    CHECK(parse(H, &r) == 0 && r.n == 0);
    CHECK(parse("Filetype: IR library file\nVersion: 1\n", &r) == 0);
    CHECK(parse("", &r) == -CZ_EINVAL);
    CHECK(parse("hello\n", &r) == -CZ_EINVAL);
    CHECK(parse("Filetype: Flipper SubGhz\n", &r) == -CZ_EINVAL);
    CHECK(parse(H "name: A\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\n", &r) == -CZ_EINVAL);
    CHECK(parse(H "name: A\ntype: parsed\nprotocol: NEC\naddress: 04 00 00\ncommand: 0\n", &r) == -CZ_EINVAL);
    CHECK(parse(H "name: A\ntype: raw\ndata: 100 x\n", &r) == -CZ_EINVAL);
    CHECK(parse(H "name: A\ntype: raw\ndata: 100 0 100\n", &r) == -CZ_EINVAL);
    CHECK(parse(H "name: A\ntype: raw\ndata: 1 2 3\ndata: 1 2 3\nname: B\n", &r) == -CZ_EINVAL);
    CHECK(parse(H "name: A\ntype: raw\nfrequency: 5\ndata: 1 2 3\n", &r) == -CZ_EINVAL);
    /* long raw data and many buttons */
    char *big = malloc(100000);
    int o = snprintf(big, 100000, H "name: A\ntype: raw\ndata:");
    for (int i = 0; i < CZ_IR_MAX_RAW; i++)
        o += snprintf(big + o, 100000 - (size_t)o, " 560");
    CHECK(parse(big, &r) == 0 && r.n == 1 && r.b[0].sig.n == CZ_IR_MAX_RAW);
    cz_ir_remote_free(&r);
    snprintf(big + o, 100000 - (size_t)o, " 560");
    CHECK(parse(big, &r) == -CZ_ENOSPC);
    o = snprintf(big, 100000, H);
    for (int i = 0; i <= CZ_IR_MAX_BUTTONS; i++)
        o += snprintf(big + o, 100000 - (size_t)o, "name: %d\ntype: parsed\nprotocol: NEC\naddress: 00 00 00 00\ncommand: 00 00 00 00\n", i);
    CHECK(parse(big, &r) == -CZ_ENOSPC && r.b == NULL);
    free(big);
}

static void test_plan(void)
{
    u32 d[] = { 9000, 4500, 560, 560, 560, 1690, 560, 1, 560, 600000 };
    ir_seg_t s[32];
    int n = ir_plan(d, 10, 38000, 16000, s, 32);
    CHECK(n == 11);                             /* the last space takes two */
    u64 t = 0, p = 0;
    for (int i = 0; i < 7; i++) {
        t += d[i];
        p += s[i].periods;
        CHECK(s[i].mark == !(i & 1));
        i64 err = (i64)(p * 1000000 / 38000) - (i64)t;
        CHECK(err > -15 && err < 15);           /* half a period, never more */
    }
    CHECK(s[7].periods == 1 && !s[7].mark);
    CHECK(s[9].periods == 16000 && !s[9].mark && !s[10].mark);
    CHECK(ir_plan(d, 10, 38000, 16000, s, 10) == -CZ_ENOSPC);
    CHECK(ir_plan(d, 10, 0, 16000, s, 10) == -CZ_EINVAL);
}

/* The state bytes as hex, "" for an error. */
static const char *ac_hex(const char *text, bool was_on)
{
    static char h[2 * IR_AC_MAX_STATE + 1];
    u8 b[IR_AC_MAX_STATE];
    cz_ir_ac_t a;
    h[0] = 0;
    if (cz_ir_ac_parse(text, strlen(text), &a) < 0)
        return h;
    int n = ir_ac_state(&a, was_on, b);
    for (int i = 0; i < n; i++)
        snprintf(h + 2 * i, 3, "%02X", b[i]);
    return h;
}

static void test_ac(void)
{
    /* from captures of real remotes, but for vane, quiet and timer bits that we leave alone */
    CHECK(!strcmp(ac_hex("mitsubishi off cool 24 auto", true), "23CB26010000180836C0000000000000002B"));
    CHECK(!strncmp(ac_hex("mitsubishi on heat 20 auto", false), "23CB260100200804", 16));
    CHECK(!strcmp(ac_hex("fujitsu on cool 24 auto", true), "1463001010FE0930800100000000202F"));
    CHECK(!strcmp(ac_hex("fujitsu on heat 24 auto", false), "1463001010FE0930810400000000202B"));
    CHECK(!strcmp(ac_hex("fujitsu on auto 24 auto", false), "1463001010FE0930810000000000202F"));
    CHECK(!strcmp(ac_hex("fujitsu off cool 24 auto", true), "146300101002FD"));
    CHECK(!strcmp(ac_hex("toshiba on auto 17 auto", false), "F20D03FC0100000001"));
    CHECK(!strcmp(ac_hex("toshiba off cool 20 auto", true), "F20D03FC0130070036"));
    CHECK(!strcmp(ac_hex("sharp on auto 25 auto", false), "AA5ACF1000112000088000E001"));
    CHECK(!strcmp(ac_hex("sharp off auto 25 auto", true), "AA5ACF1000212000088000E031"));
    CHECK(!strncmp(ac_hex("sharp on cool 27 auto", true), "AA5ACF10CC3122000880", 20));
    CHECK(!strcmp(ac_hex("mhi on heat 24 high", false), "AD513CE51A0CF307F803FC00FF00FF00FF807F"));
    CHECK(!strcmp(ac_hex("mhi off heat 24 auto", true), "AD513CE51A04FB07F800FF00FF00FF00FF807F"));
    CHECK(!strcmp(ac_hex("hitachi on cool 23 auto", false),
                  "01100040BFFF00CC33926D13EC5CA300FF00FF00FF00FF00FF53ACF10E00FF00FF807F03FC01FE887700FF00FFFF00"
                  "FF00FF00FF00"));
    const char *h = ac_hex("daikin on cool 29 auto", false);
    CHECK(strlen(h) == 70 && !strncmp(h, "11DA2700C50000D711DA270042000054", 32) &&
          !strcmp(h + 32, "11DA270000393A00A0000006600000C000004B"));
    h = ac_hex("panasonic off cool 25 auto", true);
    CHECK(strlen(h) == 54 && !strncmp(h, "0220E004000000060220E00400303280AF00", 36));

    /* the checksum rules on captures with settings that we do not send */
    static const u8 pana[] = { 0x02, 0x20, 0xE0, 0x04, 0, 0, 0, 0x06, 0x02, 0x20, 0xE0, 0x04, 0, 0x39, 0x34, 0x80, 0xAF,
                               0x0D, 0, 0x0E, 0xE0, 0, 0, 0x81, 0, 0, 0x1E };
    u8 b[IR_AC_MAX_STATE];
    cz_ir_ac_t a = { .brand = 3, .on = true, .mode = CZ_IR_AC_COOL, .temp = 26 };
    CHECK(ir_ac_state(&a, true, b) == 27);
    b[13] |= 8;                                 /* what differs: this bit and the vane */
    b[17] = 0x0D;
    b[26] = (u8)(b[26] + 8 + 0x0D);
    CHECK(!memcmp(b, pana, 27));

    /* every brand, state and the signal: read the bits back */
    int brands = 0;
    for (int br = 1; cz_ir_ac_brand_name(br); br++, brands++)
        for (int k = 0; k < 2 * CZ_IR_AC_MODES * CZ_IR_AC_FANS * 45; k++) {
            cz_ir_ac_t x = { .brand = (u8)br, .on = k & 1, .mode = (u8)(k / 2 % CZ_IR_AC_MODES),
                             .fan = (u8)(k / 10 % CZ_IR_AC_FANS), .temp = (u8)(k / 40) }, y;
            cz_ir_ac_fix(&x);
            char text[48];
            cz_ir_ac_format(&x, text, sizeof(text));
            CHECK(cz_ir_ac_parse(text, strlen(text), &y) == 0 && y.brand == x.brand && y.on == x.on &&
                  y.mode == x.mode && y.fan == x.fan && y.temp == x.temp);
            cz_ir_signal_t s;
            int n = ir_ac_state(&x, false, b);
            CHECK(cz_ir_ac_encode(&x, false, &s) == 0 && s.proto == CZ_IR_RAW && (s.n & 1) && s.n <= CZ_IR_MAX_RAW);
            u8 got[2 * IR_AC_MAX_STATE] = { 0 };
            int bits = 0;
            u64 us = s.raw[0];
            for (int i = 2; i + 1 < s.n; i += 2)
                us += s.raw[i - 1] + s.raw[i];
            CHECK(us < 1000000);
            for (int i = 0; i + 1 < s.n; i += 2) {
                if (br == 1 && i < 12)
                    continue;                   /* the zeros ahead */
                if (s.raw[i] > 1000 || s.raw[i + 1] > 5000)
                    continue;                   /* header, leader, stop mark */
                bool one = (s.raw[i + 1] > 800) != (br == 8);
                if (one)
                    got[bits / 8] |= (u8)(br == 6 ? 0x80 >> bits % 8 : 1 << bits % 8);
                bits++;
            }
            int sends = br == 2 || br == 6 ? 2 : 1;
            CHECK(bits == n * 8 * sends && !memcmp(got, b, (size_t)n) && (sends == 1 || !memcmp(got + n, b, (size_t)n)));
            cz_ir_signal_free(&s);
        }
    CHECK(brands == 8);

    static const char *const bad[] = { "", "daikin", "acme on cool 26 auto", "daikin maybe cool 26 auto",
        "daikin on cold 26 auto", "daikin on cool 9 auto", "daikin on cool 33 auto", "daikin on cool x auto",
        "daikin on cool 26 fast", "daikin on cool 26 auto x", "hitachi on auto 26 auto", "sharp on fan 26 auto",
        "daikin on cool 99999999999 auto", "averyveryverylongword on cool 26 auto" };
    for (int i = 0; i < (int)CZ_ARRAY_SIZE(bad); i++)
        CHECK(cz_ir_ac_parse(bad[i], strlen(bad[i]), &a) == -CZ_EINVAL);
    a = (cz_ir_ac_t){ 0 };
    cz_ir_signal_t s;
    CHECK(cz_ir_ac_encode(&a, false, &s) == -CZ_EINVAL && !s.raw);

    /* in a file, beside buttons; a broken comment is only a comment */
    cz_ir_remote_t r = { 0 };
    char *text;
    size_t len;
    CHECK(cz_ir_ac_parse("sharp on heat 21 low", 20, &r.ac) == 0);
    CHECK(cz_ir_format(&r, &text, &len) == 0 && strstr(text, "# ac: sharp on heat 21 low\n"));
    cz_ir_remote_t q;
    CHECK(cz_ir_parse(text, len, &q) == 0 && !memcmp(&q.ac, &r.ac, sizeof(q.ac)) && q.n == 0);
    free(text);
    cz_ir_remote_free(&q);
    static const char other[] = "Filetype: IR signals file\nVersion: 1\n# ac: see the manual\n# ac:\n";
    CHECK(cz_ir_parse(other, sizeof(other) - 1, &q) == 0 && !q.ac.brand);
    cz_ir_remote_free(&q);
}

int main(void)
{
    srand(1);
    test_roundtrip();
    test_vectors();
    test_learn();
    test_file();
    test_plan();
    test_ac();
    printf("ir: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
