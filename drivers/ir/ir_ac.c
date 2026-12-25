/* Air conditioner remote controls (portable, host tested).
 *
 * An air conditioner's remote sends its whole state with every key, so a
 * preset is a state (mode, temperature, fan) and a function that packs it into
 * the bytes of one maker's code.  All of them are pulse distance codes that
 * differ in timing, layout and checksum.  The layouts are facts taken from
 * published descriptions and captures of the remotes; the tests compare with
 * captured codes.  Vanes stay on automatic, timers are off.
 * One common code per maker: older and newer series of the same maker can use
 * another one. */
#include "ir_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define M(m)      (1u << CZ_IR_AC_##m)
#define ALL_MODES (M(AUTO) | M(COOL) | M(HEAT) | M(DRY) | M(FAN))

static const char *const mode_ids[] = { "auto", "cool", "heat", "dry", "fan" };
static const char *const fan_ids[] = { "auto", "low", "mid", "high" };

typedef struct {
    const char *id, *name;
    u8  min, max;                  /* degrees C */
    u8  modes;                     /* M(...) */
    u8  temp_modes;                /* those with a temperature */
    u8  parts[3];                  /* bytes of each frame, 0: no more */
    u8  sends;                     /* how often the whole message goes out */
    bool msb;                      /* most significant bit first */
    u16 hz100;                     /* carrier / 100 */
    u16 hm, hs, bm, one, zero;     /* header mark and space, bit mark, spaces of a 1 and a 0 */
    u16 gap;                       /* between frames */
    void (*state)(const cz_ir_ac_t *a, bool was_on, u8 *b);
} ac_brand_t;

static u8 sum(const u8 *b, int n)
{
    u8 s = 0;
    while (n--)
        s = (u8)(s + *b++);
    return s;
}

static u8 xor8(const u8 *b, int n)
{
    u8 s = 0;
    while (n--)
        s ^= *b++;
    return s;
}

/* Every second byte from b[1] on is the inverse of the one before. */
static void invert_pairs(u8 *b, int n)
{
    for (int i = 0; i + 1 < n; i += 2)
        b[i + 1] = (u8)~b[i];
}

/* mode: auto, cool, heat, dry, fan.  fan: auto, low, mid, high */
static void st_daikin(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 mode[] = { 0, 3, 4, 2, 6 }, fan[] = { 0xA, 3, 5, 7 };
    for (int i = 0; i < 24; i += 8) {
        b[i] = 0x11;
        b[i + 1] = 0xDA;
        b[i + 2] = 0x27;
    }
    b[4] = 0xC5;
    b[7] = sum(b, 7);
    b[12] = 0x42;                  /* the clock follows: not set */
    b[15] = sum(b + 8, 7);
    b[21] = (u8)(mode[a->mode] << 4 | 8 | a->on);
    b[22] = (u8)(a->temp << 1);
    b[24] = (u8)(fan[a->fan] << 4);
    b[27] = 0x06;                  /* no timers */
    b[28] = 0x60;
    b[31] = 0xC0;
    b[34] = sum(b + 16, 18);
}

static void st_mitsubishi(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 mode[] = { 0x20, 0x18, 0x08, 0x10, 0x38 }, mode2[] = { 0x30, 0x36, 0x30, 0x32, 0x37 };
    static const u8 fan[] = { 0x80, 1, 2, 4 };
    b[0] = 0x23;
    b[1] = 0xCB;
    b[2] = 0x26;
    b[3] = 0x01;
    b[5] = a->on ? 0x20 : 0;
    b[6] = mode[a->mode];
    b[7] = (u8)(a->temp - 16);
    b[8] = mode2[a->mode];
    b[9] = 0x40 | fan[a->fan];
    b[17] = sum(b, 17);
}

static void st_panasonic(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 head[] = { 0x02, 0x20, 0xE0, 0x04 }, mode[] = { 0, 3, 4, 2, 6 }, fan[] = { 0xA, 3, 5, 7 };
    memcpy(b, head, 4);
    b[7] = 0x06;
    memcpy(b + 8, head, 4);
    b[13] = (u8)(mode[a->mode] << 4 | a->on);
    b[14] = (u8)(a->temp << 1);
    b[15] = 0x80;
    b[16] = (u8)(fan[a->fan] << 4 | 0xF);
    b[19] = 0x0E;                  /* no timers */
    b[20] = 0xE0;
    b[23] = 0x81;
    b[26] = (u8)(0xF4 + sum(b, 26));
}

static void st_hitachi(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 mode[] = { 3, 3, 6, 5, 1 }, fans[] = { 5, 2, 3, 4 };
    int fan = fans[a->fan];
    if (a->mode == CZ_IR_AC_DRY && fan != 5)
        fan = 2;                   /* only slow */
    if (a->mode == CZ_IR_AC_FAN && fan == 5)
        fan = 1;                   /* has no automatic speed */
    b[0] = 0x01;
    b[1] = 0x10;
    b[3] = 0x40;
    b[5] = 0xFF;
    b[7] = 0xCC;
    b[9] = fan == 1 ? 0x98 : 0x92;
    b[11] = 0x13;                  /* the key: power / mode */
    b[13] = (u8)(a->temp << 2);
    b[25] = (u8)(fan << 4 | mode[a->mode]);
    b[27] = a->on ? 0xF1 : 0xE1;
    b[33] = 0x80;
    b[35] = 0x03;
    b[37] = 0x01;
    b[39] = 0x88;
    b[45] = b[47] = b[49] = b[51] = 0xFF;
    invert_pairs(b + 3, 50);
}

static void st_fujitsu(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 mode[] = { 0, 1, 4, 2, 3 }, fan[] = { 0, 3, 2, 1 };
    b[0] = 0x14;
    b[1] = 0x63;
    b[3] = b[4] = 0x10;
    if (!a->on) {                  /* a short code of 7 bytes */
        b[5] = 0x02;
        b[6] = 0xFD;
        return;
    }
    b[5] = 0xFE;
    b[6] = 9;                      /* bytes that follow */
    b[7] = 0x30;
    b[8] = (u8)((a->temp - 16) << 4 | !was_on);
    b[9] = mode[a->mode];
    b[10] = fan[a->fan];
    b[14] = 0x20;
    b[15] = (u8)-sum(b + 7, 8);
}

static void st_toshiba(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 mode[] = { 0, 1, 3, 2, 4 }, fan[] = { 0, 2, 4, 6 };
    b[0] = 0xF2;
    b[2] = 0x03;                   /* length */
    invert_pairs(b, 4);
    b[4] = 0x01;
    b[5] = (u8)((a->temp - 17) << 4);
    b[6] = (u8)(fan[a->fan] << 5 | (a->on ? mode[a->mode] : 7));
    b[8] = xor8(b, 8);
}

static void st_sharp(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 mode[] = { 0, 2, 1, 3, 0 }, fan[] = { 2, 4, 3, 7 };
    bool temp = a->mode == CZ_IR_AC_COOL || a->mode == CZ_IR_AC_HEAT;
    b[0] = 0xAA;
    b[1] = 0x5A;
    b[2] = 0xCF;
    b[3] = 0x10;
    b[4] = temp ? (u8)(0xC0 | (a->temp - 15)) : 0;
    b[5] = !a->on ? 0x21 : was_on ? 0x31 : 0x11;
    b[6] = (u8)((temp ? fan[a->fan] : 2) << 4 | mode[a->mode]);
    b[8] = 0x08;
    b[9] = 0x80;
    b[11] = 0xE0;
    b[12] = 0x01;
    u8 x = xor8(b, 13);
    b[12] |= (u8)((x ^ x >> 4) << 4);
}

static void st_mhi(const cz_ir_ac_t *a, bool was_on, u8 *b)
{
    static const u8 head[] = { 0xAD, 0x51, 0x3C, 0xE5 }, mode[] = { 0, 1, 4, 2, 3 }, fan[] = { 0, 1, 2, 3 };
    memcpy(b, head, 4);
    b[5] = (u8)(a->on << 3 | mode[a->mode]);
    b[7] = (u8)(a->temp - 17);
    b[9] = fan[a->fan];
    b[17] = 0x80;
    invert_pairs(b + 3, 16);
}

/* The number of a brand is not stored, its id is: the order may change. */
static const ac_brand_t brands[] = {
    { "daikin", "Daikin", 10, 32, ALL_MODES, ALL_MODES & ~M(FAN), { 8, 8, 19 }, 1, false, 380,
      3650, 1623, 428, 1280, 428, 29428, st_daikin },
    { "mitsubishi", "Mitsubishi Electric", 16, 31, ALL_MODES, ALL_MODES & ~M(FAN), { 18 }, 2, false, 380,
      3400, 1750, 450, 1300, 420, 15500, st_mitsubishi },
    { "panasonic", "Panasonic", 16, 30, ALL_MODES, ALL_MODES & ~M(FAN), { 8, 19 }, 1, false, 367,
      3456, 1728, 432, 1296, 432, 10000, st_panasonic },
    { "hitachi", "Hitachi", 16, 32, ALL_MODES & ~M(AUTO), ALL_MODES & ~(M(AUTO) | M(FAN)), { 53 }, 1, false, 380,
      3416, 1604, 463, 1208, 372, 0, st_hitachi },
    { "fujitsu", "Fujitsu General", 16, 30, ALL_MODES, ALL_MODES & ~M(FAN), { 16 }, 1, false, 380,
      3324, 1574, 448, 1182, 390, 0, st_fujitsu },
    { "toshiba", "Toshiba", 17, 30, ALL_MODES, ALL_MODES & ~M(FAN), { 9 }, 2, true, 380,
      4400, 4300, 580, 1600, 490, 7400, st_toshiba },
    { "sharp", "Sharp", 15, 30, ALL_MODES & ~M(FAN), M(COOL) | M(HEAT), { 13 }, 1, false, 380,
      3800, 1900, 470, 1400, 500, 0, st_sharp },
    { "mhi", "Mitsubishi Heavy Ind.", 17, 31, ALL_MODES, ALL_MODES & ~M(FAN), { 19 }, 1, false, 380,
      3140, 1630, 370, 420, 1220, 0, st_mhi },
};

static const ac_brand_t *brand(int b) { return b >= 1 && b <= (int)CZ_ARRAY_SIZE(brands) ? &brands[b - 1] : NULL; }

const char *cz_ir_ac_brand_name(int b) { return brand(b) ? brand(b)->name : NULL; }

bool cz_ir_ac_has_mode(int b, int mode)
{
    return brand(b) && mode >= 0 && mode < CZ_IR_AC_MODES && brand(b)->modes >> mode & 1;
}

bool cz_ir_ac_has_temp(const cz_ir_ac_t *a) { return brand(a->brand) && brand(a->brand)->temp_modes >> a->mode & 1; }

void cz_ir_ac_fix(cz_ir_ac_t *a)
{
    const ac_brand_t *b = brand(a->brand);
    if (!b)
        return;
    if (!cz_ir_ac_has_mode(a->brand, a->mode))
        a->mode = CZ_IR_AC_COOL;
    if (a->fan >= CZ_IR_AC_FANS)
        a->fan = CZ_IR_AC_FAN_AUTO;
    a->temp = CZ_CLAMP(a->temp, b->min, b->max);
}

int ir_ac_state(const cz_ir_ac_t *ac, bool was_on, u8 *out)
{
    const ac_brand_t *b = brand(ac->brand);
    cz_ir_ac_t a = *ac;
    if (!b)
        return -CZ_EINVAL;
    cz_ir_ac_fix(&a);
    if (!(b->temp_modes >> a.mode & 1))
        a.temp = CZ_CLAMP(27, b->min, b->max);
    memset(out, 0, IR_AC_MAX_STATE);
    b->state(&a, was_on, out);
    if (b->state == st_fujitsu && !a.on)
        return 7;
    return b->parts[0] + b->parts[1] + b->parts[2];
}

int cz_ir_ac_encode(const cz_ir_ac_t *ac, bool was_on, cz_ir_signal_t *out)
{
    u8 st[IR_AC_MAX_STATE];
    memset(out, 0, sizeof(*out));
    int len = ir_ac_state(ac, was_on, st), n = 0;
    if (len < 0)
        return len;
    const ac_brand_t *b = brand(ac->brand);
    u32 *o = malloc(CZ_IR_MAX_RAW * sizeof(u32));
    if (!o)
        return -CZ_ENOMEM;
    if (b->state == st_daikin) {               /* five zeros wake the receiver */
        for (int i = 0; i < 5; i++) {
            o[n++] = b->bm;
            o[n++] = b->zero;
        }
        o[n++] = b->bm;
        o[n++] = b->gap;
    } else if (b->state == st_hitachi) {
        o[n++] = 29784;
        o[n++] = 49290;
    }
    for (int k = 0; k < b->sends; k++) {
        const u8 *p = st, *end = st + len;
        for (int f = 0; f < 3 && p < end; f++) {
            o[n++] = b->hm;
            o[n++] = b->hs;
            for (int i = 0; i < b->parts[f] && p < end; i++, p++)
                for (int j = 0; j < 8; j++) {
                    o[n++] = b->bm;
                    o[n++] = *p >> (b->msb ? 7 - j : j) & 1 ? b->one : b->zero;
                }
            o[n++] = b->bm;
            o[n++] = b->gap;
        }
    }
    out->proto = CZ_IR_RAW;
    out->duty = CZ_IR_DEFAULT_DUTY;
    out->hz = b->hz100 * 100u;
    out->n = n - 1;                            /* ends with a mark */
    out->raw = o;
    return 0;
}

/* ---- text: "daikin on cool 26 auto" ------------------------------------------ */
void cz_ir_ac_format(const cz_ir_ac_t *a, char *out, size_t n)
{
    snprintf(out, n, "%s %s %s %d %s", brand(a->brand) ? brand(a->brand)->id : "?", a->on ? "on" : "off",
             mode_ids[a->mode], a->temp, fan_ids[a->fan]);
}

static int find(const char *w, const char *const *list, int n)
{
    for (int i = 0; i < n; i++)
        if (!strcasecmp(w, list[i]))
            return i;
    return -1;
}

int cz_ir_ac_parse(const char *text, size_t len, cz_ir_ac_t *out)
{
    char w[5][12];
    const char *p = text, *e = text + len;
    int n = 0;
    for (;;) {
        while (p < e && *p == ' ')
            p++;
        if (p >= e)
            break;
        const char *s = p;
        while (p < e && *p != ' ')
            p++;
        if (n == 5 || (size_t)(p - s) >= sizeof(w[0]))
            return -CZ_EINVAL;
        memcpy(w[n], s, (size_t)(p - s));
        w[n++][p - s] = 0;
    }
    if (n != 5)
        return -CZ_EINVAL;
    cz_ir_ac_t a = { 0 };
    for (int i = 0; i < (int)CZ_ARRAY_SIZE(brands); i++)
        if (!strcasecmp(w[0], brands[i].id))
            a.brand = (u8)(i + 1);
    int mode = find(w[2], mode_ids, CZ_IR_AC_MODES), fan = find(w[4], fan_ids, CZ_IR_AC_FANS), t = 0;
    for (const char *c = w[3]; *c; c++) {
        if (*c < '0' || *c > '9' || t > 99)
            return -CZ_EINVAL;
        t = t * 10 + *c - '0';
    }
    a.on = !strcasecmp(w[1], "on");
    if (!a.brand || (!a.on && strcasecmp(w[1], "off")) || mode < 0 || fan < 0 || t < brands[a.brand - 1].min ||
        t > brands[a.brand - 1].max || !cz_ir_ac_has_mode(a.brand, mode))
        return -CZ_EINVAL;
    a.mode = (u8)mode;
    a.fan = (u8)fan;
    a.temp = (u8)t;
    *out = a;
    return 0;
}
