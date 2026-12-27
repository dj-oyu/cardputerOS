/* IR protocols: encoding, decoding and learning (portable, host tested by
 * tests/host/ir).  Written from the protocols' public timing descriptions;
 * names and the meaning of address / command follow the .ir file format.
 *
 * Durations alternate mark, space, mark ... in microseconds; index 0 is a
 * mark.  A receiver module stretches marks by up to ~100 us and shortens the
 * spaces by as much, so bits are read from the one duration that differs
 * most, and the tolerances are wide. */
#include <cz/ir.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAME_GAP_US 5500      /* longer spaces separate frames (NEC header space: 4500) */
#define RAW_GAP_US   40000     /* between repeated raw frames when the capture shows none */

static const char *const names[CZ_IR_PROTO_COUNT] = {
    [CZ_IR_UNSUPPORTED] = "?", [CZ_IR_RAW] = "raw", [CZ_IR_NEC] = "NEC", [CZ_IR_NECEXT] = "NECext",
    [CZ_IR_SAMSUNG32] = "Samsung32", [CZ_IR_KASEIKYO] = "Kaseikyo", [CZ_IR_SIRC] = "SIRC",
    [CZ_IR_SIRC15] = "SIRC15", [CZ_IR_SIRC20] = "SIRC20", [CZ_IR_RC5] = "RC5", [CZ_IR_RC5X] = "RC5X",
    [CZ_IR_RC6] = "RC6",
};

const char *cz_ir_proto_name(int p) { return p >= 0 && p < CZ_IR_PROTO_COUNT ? names[p] : "?"; }

int cz_ir_proto_find(const char *name)
{
    for (int i = CZ_IR_NEC; i < CZ_IR_PROTO_COUNT; i++)
        if (!strcasecmp(name, names[i]))
            return i;
    return CZ_IR_UNSUPPORTED;
}

void cz_ir_signal_free(cz_ir_signal_t *s)
{
    free(s->raw);
    memset(s, 0, sizeof(*s));
}

static bool near(u32 v, u32 t, u32 min_tol)
{
    u32 tol = CZ_MAX(t * 3 / 10, min_tol), d = v > t ? v - t : t - v;
    return d <= tol;
}

/* ---- pulse distance (NEC, Samsung, AEHA): the space carries the bit ------- */
static int put_distance(u32 *o, u32 hm, u32 hs, u32 t, u32 s1, const u8 *data, int bits)
{
    int n = 0;
    o[n++] = hm;
    o[n++] = hs;
    for (int i = 0; i < bits; i++) {
        o[n++] = t;
        o[n++] = (data[i / 8] >> (i % 8)) & 1 ? s1 : t;
    }
    o[n++] = t;                                /* stop mark */
    return n;
}

/* The bits after the header into data[] (LSB first), -1 when a duration does
 * not fit.  At most max bits are stored, all are counted. */
static int get_distance(const u32 *d, int n, u32 t, u32 s1, u8 *data, int max)
{
    int bits = 0;
    memset(data, 0, (size_t)(max + 7) / 8);
    if (!(n & 1))
        return -1;
    for (int i = 2; i < n; i += 2) {
        if (!near(d[i], t, 220))
            return -1;
        if (i + 1 >= n)
            break;
        bool one = d[i + 1] > (t + s1) / 2;
        if (!near(d[i + 1], one ? s1 : t, 320))
            return -1;
        if (one && bits < max)
            data[bits / 8] |= (u8)(1u << (bits % 8));
        bits++;
    }
    return bits;
}

/* ---- bi-phase (RC5, RC6): lists of half bits ------------------------------- */
static int put_halves(u32 *o, const u8 *h, int nh, u32 t)
{
    int n = 0, i = 0;
    while (i < nh && !h[i])
        i++;                                   /* starts with a mark */
    for (; i < nh; i++) {
        if (n && (n & 1) == h[i])
            o[n - 1] += t;                     /* entry n-1 is a mark when n is odd */
        else
            o[n++] = t;
    }
    return n & 1 ? n : n - 1;                  /* ends with one */
}

/* Durations to half bits, -1 when one is no multiple of t. */
static int get_halves(const u32 *d, int n, u32 t, u8 *h, int max)
{
    int nh = 0;
    for (int i = 0; i < n; i++) {
        u32 k = (d[i] + t / 2) / t, e = k * t;
        u32 diff = d[i] > e ? d[i] - e : e - d[i];
        if (!k || diff > t * 45 / 100 || nh + (int)k > max)
            return -1;
        while (k--)
            h[nh++] = !(i & 1);
    }
    return nh;
}

/* ---- encoding ------------------------------------------------------------------ */
static u8 nib(u8 v) { return (v & 15) ^ (v >> 4); }

static void kaseikyo_bytes(u32 a, u32 c, u8 b[6])
{
    u8 id = (a >> 24) & 3, genre1 = (a >> 4) & 15, genre2 = a & 15;
    b[0] = (u8)(a >> 8);
    b[1] = (u8)(a >> 16);
    b[2] = (u8)(nib(b[0] ^ b[1]) | genre1 << 4);
    b[3] = (u8)(genre2 | (c & 15) << 4);
    b[4] = (u8)(((c >> 4) & 0x3F) | id << 6);
    b[5] = b[2] ^ b[3] ^ b[4];
}

int cz_ir_encode(const cz_ir_signal_t *s, bool toggle, bool repeat, u32 *o, int max,
                 u32 *period_us, int *min_frames, u32 *hz)
{
    u32 a = s->address, c = s->command, per = 108000, f = 38000;
    int n, min = 1;
    u8 b[6], h[64];
    if (max < 128)
        return -CZ_ENOSPC;
    switch (s->proto) {
    case CZ_IR_NEC:
    case CZ_IR_NECEXT:
        if (repeat) {
            o[0] = 9000, o[1] = 2250, o[2] = 560;
            n = 3;
            break;
        }
        b[0] = (u8)a, b[1] = s->proto == CZ_IR_NEC ? (u8)~a : (u8)(a >> 8);
        b[2] = (u8)c, b[3] = s->proto == CZ_IR_NEC ? (u8)~c : (u8)(c >> 8);
        n = put_distance(o, 9000, 4500, 560, 1690, b, 32);
        break;
    case CZ_IR_SAMSUNG32:
        b[0] = b[1] = (u8)a, b[2] = (u8)c, b[3] = (u8)~c;
        n = put_distance(o, 4500, 4500, 560, 1690, b, 32);
        break;
    case CZ_IR_KASEIKYO:
        kaseikyo_bytes(a, c, b);
        n = put_distance(o, 3456, 1728, 432, 1296, b, 48);
        f = 37000;
        per = 130000;
        break;
    case CZ_IR_SIRC:
    case CZ_IR_SIRC15:
    case CZ_IR_SIRC20: {
        int bits = s->proto == CZ_IR_SIRC ? 12 : s->proto == CZ_IR_SIRC15 ? 15 : 20;
        u32 v = (c & 0x7F) | a << 7;
        n = 0;
        o[n++] = 2400;
        for (int i = 0; i < bits; i++) {       /* the mark carries the bit */
            o[n++] = 600;
            o[n++] = (v >> i) & 1 ? 1200 : 600;
        }
        f = 40000;
        per = 45000;
        min = 3;
        break;
    }
    case CZ_IR_RC5:
    case CZ_IR_RC5X: {
        u32 v = 1u << 13 | (s->proto == CZ_IR_RC5 ? 1u << 12 : 0) | (toggle ? 1u << 11 : 0) | (a & 31) << 6 | (c & 63);
        for (int i = 0; i < 14; i++) {         /* 1 = space, mark */
            bool one = (v >> (13 - i)) & 1;
            h[2 * i] = !one;
            h[2 * i + 1] = one;
        }
        n = put_halves(o, h, 28, 889);
        f = 36000;
        per = 113800;
        break;
    }
    case CZ_IR_RC6: {
        int k = 0;
        for (int i = 0; i < 8; i++)
            h[k++] = i < 6;                    /* header */
        u32 v = 1u << 20 | (toggle ? 1u << 16 : 0) | (a & 255) << 8 | (c & 255);
        for (int i = 20; i >= 0; i--) {        /* start, mode 0, toggle (double width), data; 1 = mark, space */
            bool one = (v >> i) & 1;
            for (int j = 0; j < (i == 16 ? 4 : 2); j++)
                h[k++] = (j < (i == 16 ? 2 : 1)) == one;
        }
        n = put_halves(o, h, k, 444);
        f = 36000;
        per = 107000;
        break;
    }
    default:
        return -CZ_EINVAL;
    }
    if (period_us)
        *period_us = per;
    if (min_frames)
        *min_frames = min;
    if (hz)
        *hz = f;
    return n;
}

/* ---- decoding ------------------------------------------------------------------- */
bool cz_ir_decode(const u32 *d, int n, cz_ir_signal_t *out)
{
    u8 b[8], h[64];
    int bits;
    memset(out, 0, sizeof(*out));
    if (n && !(n & 1))
        n--;                                   /* a trailing space says nothing */
    if (n < 11)
        return false;
    if (near(d[0], 9000, 0) && near(d[1], 4500, 0)) {
        if (get_distance(d, n, 560, 1690, b, 32) != 32)
            return false;
        if ((u8)(b[0] ^ b[1]) == 0xFF && (u8)(b[2] ^ b[3]) == 0xFF) {
            out->proto = CZ_IR_NEC;
            out->address = b[0];
            out->command = b[2];
        } else {
            out->proto = CZ_IR_NECEXT;
            out->address = b[0] | (u32)b[1] << 8;
            out->command = b[2] | (u32)b[3] << 8;
        }
        return true;
    }
    if (near(d[0], 4500, 0) && near(d[1], 4500, 0)) {
        if (get_distance(d, n, 560, 1690, b, 32) != 32 || b[0] != b[1] || (u8)(b[2] ^ b[3]) != 0xFF)
            return false;
        out->proto = CZ_IR_SAMSUNG32;
        out->address = b[0];
        out->command = b[2];
        return true;
    }
    if (near(d[0], 3456, 0) && near(d[1], 1728, 0)) {
        if (get_distance(d, n, 432, 1296, b, 48) != 48 || (b[2] & 15) != nib(b[0] ^ b[1]) ||
            b[5] != (b[2] ^ b[3] ^ b[4]))
            return false;                      /* other AEHA codes stay raw */
        out->proto = CZ_IR_KASEIKYO;
        out->address = (u32)(b[4] >> 6) << 24 | (u32)b[1] << 16 | (u32)b[0] << 8 | (u32)(b[2] >> 4) << 4 | (b[3] & 15);
        out->command = (u32)(b[3] >> 4) | (u32)(b[4] & 0x3F) << 4;
        return true;
    }
    /* RC5X may start with a mark of 1778 (and 889 follows), RC6 with 2666 and 889 */
    if (near(d[0], 2400, 0) && d[0] > 2150 && near(d[1], 600, 220) && d[1] < 745) {
        u32 v = 0;
        bits = (n - 1) / 2;
        if (bits != 12 && bits != 15 && bits != 20)
            return false;
        for (int i = 0; i < bits; i++) {
            u32 m = d[2 * i + 2];
            bool one = m > 900;
            if (!near(d[2 * i + 1], 600, 220) || !near(m, one ? 1200 : 600, 220))
                return false;
            v |= (u32)one << i;
        }
        out->proto = bits == 12 ? CZ_IR_SIRC : bits == 15 ? CZ_IR_SIRC15 : CZ_IR_SIRC20;
        out->command = v & 0x7F;
        out->address = v >> 7;
        return true;
    }
    if (near(d[0], 2666, 0) && d[0] > 2150 && near(d[1], 889, 220)) {
        int nh = get_halves(d + 2, n - 2, 444, h, 44);
        if (nh == 43)
            h[nh++] = 0;                       /* the last space is not seen */
        if (nh != 44)
            return false;
        u32 v = 0;
        for (int i = 0, k = 0; i < 21; i++) {
            int w = i == 4 ? 2 : 1;
            for (int j = 1; j < w; j++)
                if (h[k + j] != h[k] || h[k + w + j] != h[k + w])
                    return false;
            if (h[k] == h[k + w])
                return false;
            v = v << 1 | h[k];
            k += 2 * w;
        }
        if (v >> 17 != 8)                      /* start bit, mode 0 */
            return false;
        out->proto = CZ_IR_RC6;
        out->address = (v >> 8) & 255;
        out->command = v & 255;
        return true;
    }
    h[0] = 0;                                  /* the first half of the start bit */
    int nh = get_halves(d, n, 889, h + 1, 27) + 1;
    if (nh == 27)
        h[nh++] = 0;
    if (nh != 28)
        return false;
    u32 v = 0;
    for (int i = 0; i < 14; i++) {
        if (h[2 * i] == h[2 * i + 1])
            return false;
        v = v << 1 | h[2 * i + 1];
    }
    out->proto = v & 1u << 12 ? CZ_IR_RC5 : CZ_IR_RC5X;
    out->address = (v >> 6) & 31;
    out->command = v & 63;
    return true;
}

/* ---- learning --------------------------------------------------------------------- */
static bool same_code(const cz_ir_signal_t *a, const cz_ir_signal_t *b)
{
    return a->proto == b->proto && a->address == b->address && a->command == b->command;
}

static bool same_frame(const u32 *a, int na, const u32 *b, int nb)
{
    if (na != nb)
        return false;
    for (int i = 0; i < na; i++)
        if (!near(a[i], b[i], 220))
            return false;
    return true;
}

int cz_ir_learn(const u32 *d, int n, cz_ir_signal_t *out)
{
    enum { MAXF = 32 };
    struct { int at, n; } f[MAXF];
    int nf = 0;
    memset(out, 0, sizeof(*out));
    if (n && !(n & 1))
        n--;
    for (int i = 0, start = 0; i < n && nf < MAXF; i += 2)
        if (i + 1 >= n || d[i + 1] > FRAME_GAP_US) {
            f[nf].at = start;
            f[nf++].n = i + 1 - start;         /* mark .. mark */
            start = i + 2;
        }
    /* a stray flash of light before or after the signal */
    int first = 0;
    while (first < nf && f[first].n < 3)
        first++;
    while (nf > first && f[nf - 1].n < 3)
        nf--;
    int longest = 0;
    for (int k = first; k < nf; k++)
        longest = CZ_MAX(longest, f[k].n);
    if (longest < 11)
        return -CZ_EINVAL;

    /* a known protocol: every full frame has the same code.  The first may be
     * cut (the receiver opened in the middle of it), as may the last. */
    cz_ir_signal_t s, t;
    int good = 0;
    bool bad = false;
    for (int k = first; k < nf; k++) {
        if (cz_ir_decode(d + f[k].at, f[k].n, &t)) {
            if (good && !same_code(&s, &t))
                bad = true;
            s = t;
            good++;
        } else if (f[k].n > 3 && !((k == first || k == nf - 1) && f[k].n < longest)) {
            bad = true;                        /* n = 3: a NEC repeat */
        }
    }
    if (good && !bad) {
        *out = s;
        return 0;
    }

    /* raw: one frame again and again (with short repeat frames), or a long
     * message of several different ones (air conditioners) */
    int a = first, count = 1, total;
    u32 gap = RAW_GAP_US;
    if (nf - first >= 3 && f[first].n < f[first + 1].n && f[first + 1].n == f[first + 2].n)
        a++;                                   /* cut first frame */
    const u32 *fa = d + f[a].at;
    int fn = f[a].n;
    bool repeats = true;
    for (int k = a + 1; k < nf; k++) {
        if (same_frame(fa, fn, d + f[k].at, f[k].n))
            count++;
        else if (!(f[k].n <= 5 && fn > 11) && !(k == nf - 1 && k > a + 1 && f[k].n < fn))
            repeats = false;
    }
    if (repeats) {
        if (nf > a + 1)
            gap = fa[fn];
        count = CZ_MIN(count, 3);              /* a held key: no more than some remotes need */
        while (count > 1 && count * (fn + 1) - 1 > CZ_IR_MAX_RAW)
            count--;
        total = count * (fn + 1) - 1;
    } else {
        fa = d + f[first].at;
        count = 1;
        fn = total = f[nf - 1].at + f[nf - 1].n - f[first].at;
    }
    if (total > CZ_IR_MAX_RAW)
        return -CZ_EINVAL;
    out->raw = malloc((size_t)total * sizeof(u32));
    if (!out->raw)
        return -CZ_ENOMEM;
    for (int k = 0, o = 0; k < count; k++) {
        if (k)
            out->raw[o++] = gap;
        memcpy(out->raw + o, fa, (size_t)fn * sizeof(u32));
        o += fn;
    }
    out->proto = CZ_IR_RAW;
    out->n = total;
    out->hz = CZ_IR_DEFAULT_HZ;                /* the receiver module does not tell */
    out->duty = CZ_IR_DEFAULT_DUTY;
    return 0;
}

void cz_ir_describe(const cz_ir_signal_t *s, char *out, size_t n)
{
    if (s->proto == CZ_IR_UNSUPPORTED) {
        snprintf(out, n, "%s (not supported)", s->proto_name);
    } else if (s->proto != CZ_IR_RAW) {
        snprintf(out, n, "%s  address 0x%02X  command 0x%02X", cz_ir_proto_name(s->proto), (unsigned)s->address,
                 (unsigned)s->command);
    } else {
        int fn = 0;
        while (fn + 1 < s->n && s->raw[fn + 1] <= FRAME_GAP_US)
            fn += 2;
        u8 b[8];
        int bits = s->n > 2 && near(s->raw[0], 3456, 0) && near(s->raw[1], 1728, 0)
                       ? get_distance(s->raw, fn + 1, 432, 1296, b, 64) : 0;
        /* the same frame again and again is still that one code */
        int len = fn + 1, at = len + 1;
        while (at + len <= s->n && same_frame(s->raw, len, s->raw + at, len))
            at += len + 1;
        if (bits >= 8 && at > s->n)
            snprintf(out, n, "AEHA  %d bits", bits);
        else if (bits >= 8)
            snprintf(out, n, "AEHA  %d bits and more", bits);
        else
            snprintf(out, n, "Raw  %d pulses", (s->n + 1) / 2);
    }
}
