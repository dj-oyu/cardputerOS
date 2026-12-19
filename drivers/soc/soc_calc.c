/* Portable divider / decoding helpers for the SoC drivers.  No register
 * access here: this file is also compiled on the host (tests/host/soc). */
#include <cz/types.h>
#include <string.h>
#include <stdio.h>
#include "soc_priv.h"

/* ---- clock manager ---------------------------------------------------------- */
static bool cm_candidate(u32 src, u32 src_hz, u32 hz, soc_cm_div_t *c)
{
    /* divisor in 12.12 fixed point, rounded to nearest */
    u64 div = (((u64)src_hz << 12) + hz / 2) / hz;
    u32 divi = (u32)(div >> 12), divf = (u32)(div & 0xFFF);
    u32 mash = divf ? 1 : 0;
    if (divi > 4095)
        return false;                       /* too slow for this source */
    if (mash ? divi < 2 : divi < 1)
        return false;                       /* MASH-1 needs DIVI >= 2 */
    u64 actual = (((u64)src_hz << 12) + div / 2) / div;
    if (actual > SOC_CM_MAX_HZ)
        return false;
    c->src = src;
    c->src_hz = src_hz;
    c->divi = divi;
    c->divf = divf;
    c->mash = mash;
    c->actual = (u32)actual;
    return true;
}

static u32 absdiff(u32 a, u32 b) { return a > b ? a - b : b - a; }

int soc_cm_calc(u32 hz, soc_cm_div_t *out)
{
    if (!hz || !out)
        return -CZ_EINVAL;
    soc_cm_div_t c[2];
    int n = 0;
    if (cm_candidate(SOC_CM_SRC_OSC, SOC_OSC_HZ, hz, &c[n]))
        n++;
    if (cm_candidate(SOC_CM_SRC_PLLD, SOC_PLLD_HZ, hz, &c[n]))
        n++;
    if (!n)
        return -CZ_EINVAL;
    int best = 0;
    if (n == 2) {
        u32 tol = hz / 100000;              /* 10 ppm counts as "equal" */
        if (tol < 1)
            tol = 1;
        u32 e0 = absdiff(c[0].actual, hz), e1 = absdiff(c[1].actual, hz);
        if (e0 > e1 + tol)
            best = 1;
        else if (e1 > e0 + tol)
            best = 0;
        else if (c[0].mash != c[1].mash)
            best = c[0].mash < c[1].mash ? 0 : 1;      /* integer divider: no jitter */
        else if (c[0].mash)
            best = c[0].src_hz > c[1].src_hz ? 0 : 1;  /* MASH: faster source = less jitter */
        else
            best = c[0].src_hz < c[1].src_hz ? 0 : 1;  /* integer: slower source = less power */
    }
    *out = c[best];
    /* reject results that are far off (e.g. hz above the possible range) */
    if (absdiff(out->actual, hz) > hz / 100)
        return -CZ_EINVAL;
    return 0;
}

/* ---- SPI ------------------------------------------------------------------ */
u32 soc_spi_cdiv(u32 core_hz, u32 hz, u32 *actual_hz)
{
    u32 cdiv;
    if (!hz)
        cdiv = 65536;
    else {
        u64 d = ((u64)core_hz + hz - 1) / hz;      /* never faster than asked */
        if (d < 2)
            d = 2;
        if (d & 1)
            d++;                                   /* errata: must be even */
        cdiv = d > 65536 ? 65536 : (u32)d;
    }
    if (actual_hz)
        *actual_hz = core_hz / cdiv;
    return cdiv >= 65536 ? 0 : cdiv;               /* 0 encodes 65536 */
}

/* ---- I2C ------------------------------------------------------------------ */
void soc_i2c_timing(u32 core_hz, u32 hz, u32 *div, u32 *del, u32 *clkt, u32 *actual_hz)
{
    if (!hz)
        hz = 100000;
    u32 d = (core_hz + hz - 1) / hz;
    if (d & 1)
        d++;                       /* the LSB is ignored by the hardware */
    if (d < 2)
        d = 2;
    if (d > 0xFFFE)
        d = 0xFFFE;
    u32 fedl = d / 16, redl = d / 4;
    if (fedl < 1)
        fedl = 1;
    if (redl < 1)
        redl = 1;
    u32 bus_hz = core_hz / d;
    /* clock stretch timeout 35 ms, in SCL cycles */
    u32 tout = bus_hz > 1000 ? (u32)((u64)35 * bus_hz / 1000) : 0xFFFF;
    if (tout > 0xFFFF)
        tout = 0xFFFF;
    if (div)
        *div = d;
    if (del)
        *del = (fedl << 16) | redl;
    if (clkt)
        *clkt = tout;
    if (actual_hz)
        *actual_hz = bus_hz;
}

/* ---- PL011 ---------------------------------------------------------------- */
int soc_uart_divisor(u32 uart_clk, u32 baud, u32 *ibrd, u32 *fbrd, u32 *actual_baud)
{
    if (!baud || !uart_clk)
        return -CZ_EINVAL;
    /* divisor = clk / (16 * baud) in 16.6 fixed point, rounded */
    u64 d64 = (((u64)uart_clk * 8) / baud + 1) / 2;   /* = clk*4/baud rounded */
    u32 i = (u32)(d64 >> 6), f = (u32)(d64 & 0x3F);
    if (i == 0 || i > 0xFFFF || (i == 0xFFFF && f))
        return -CZ_EINVAL;
    if (ibrd)
        *ibrd = i;
    if (fbrd)
        *fbrd = f;
    if (actual_baud)
        *actual_baud = (u32)(((u64)uart_clk * 4) / d64);
    return 0;
}

/* ---- PM ------------------------------------------------------------------- */
u32 soc_rsts_partition(u32 p)
{
    u32 r = 0;
    for (int b = 0; b < 6; b++)
        if (p & (1u << b))
            r |= 1u << (2 * b);
    return r;
}

/* ---- board revision ------------------------------------------------------- */
static const char *const type_names[] = {
    [0x00] = "A", [0x01] = "B", [0x02] = "A+", [0x03] = "B+", [0x04] = "2B",
    [0x05] = "Alpha", [0x06] = "CM1", [0x08] = "3B", [0x09] = "Zero",
    [0x0a] = "CM3", [0x0c] = "Zero W", [0x0d] = "3B+", [0x0e] = "3A+",
    [0x0f] = "internal", [0x10] = "CM3+", [0x11] = "4B", [0x12] = "Zero 2 W",
    [0x13] = "400", [0x14] = "CM4", [0x15] = "CM4S", [0x16] = "internal",
    [0x17] = "5", [0x18] = "CM5", [0x19] = "500/500+", [0x1a] = "CM5 Lite",
    [0x1b] = "CM0",            /* Cardputer Zero (raspberrypi/documentation revision-codes) */
};
static const char *const proc_names[] = { "BCM2835", "BCM2836", "BCM2837", "BCM2711", "BCM2712" };
static const char *const mfr_names[] = { "Sony UK", "Egoman", "Embest", "Sony Japan", "Embest", "Stadium" };

void soc_decode_revision(u32 rev, soc_board_info_t *in)
{
    memset(in, 0, sizeof(*in));
    in->new_style = (rev >> 23) & 1;
    if (!in->new_style) {
        in->type_name = "old-style";
        in->processor_name = "BCM2835";
        in->manufacturer_name = "?";
        in->mem_mb = 256;
        return;
    }
    in->revision = rev & 0xF;
    in->type = (rev >> 4) & 0xFF;
    in->processor = (rev >> 12) & 0xF;
    in->manufacturer = (rev >> 16) & 0xF;
    in->mem_mb = 256u << ((rev >> 20) & 7);
    in->type_name = in->type < CZ_ARRAY_SIZE(type_names) && type_names[in->type]
                    ? type_names[in->type] : "unknown";
    in->processor_name = in->processor < CZ_ARRAY_SIZE(proc_names) ? proc_names[in->processor] : "unknown";
    in->manufacturer_name = in->manufacturer < CZ_ARRAY_SIZE(mfr_names)
                            ? mfr_names[in->manufacturer] : "unknown";
}

void soc_throttled_str(u32 f, char *buf, size_t len)
{
    static const struct { u32 bit; const char *name; } bits[] = {
        { 1u << 0, "under-voltage" }, { 1u << 1, "freq-capped" },
        { 1u << 2, "throttled" }, { 1u << 3, "soft-temp-limit" },
        { 1u << 16, "under-voltage-occurred" }, { 1u << 17, "freq-capped-occurred" },
        { 1u << 18, "throttled-occurred" }, { 1u << 19, "soft-temp-limit-occurred" },
    };
    if (!len)
        return;
    buf[0] = 0;
    if (!f) {
        snprintf(buf, len, "ok");
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(bits); i++) {
        if (!(f & bits[i].bit))
            continue;
        int w = snprintf(buf + n, len - n, "%s%s", n ? "," : "", bits[i].name);
        if (w < 0 || (size_t)w >= len - n)
            return;
        n += (size_t)w;
    }
}
