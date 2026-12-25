/* Picks a mode from an EDID, for a monitor plugged in after a boot without
 * one: the firmware only picks a mode at boot. */
#include <string.h>
#include "hdmi_mode.h"

/* CEA-861 / DMT modes to fall back on, best first */
static const timings_t std_modes[] = {
    { .vic = 16, .clock_khz = 148500, .hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
      .vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125, .vrefresh = 60,
      .flags = HDMI_T_HSYNC_POS | HDMI_T_VSYNC_POS | HDMI_T_ASPECT_16_9 },
    { .vic = 4, .clock_khz = 74250, .hdisplay = 1280, .hsync_start = 1390, .hsync_end = 1430, .htotal = 1650,
      .vdisplay = 720, .vsync_start = 725, .vsync_end = 730, .vtotal = 750, .vrefresh = 60,
      .flags = HDMI_T_HSYNC_POS | HDMI_T_VSYNC_POS | HDMI_T_ASPECT_16_9 },
    { .vic = 0, .clock_khz = 65000, .hdisplay = 1024, .hsync_start = 1048, .hsync_end = 1184, .htotal = 1344,
      .vdisplay = 768, .vsync_start = 771, .vsync_end = 777, .vtotal = 806, .vrefresh = 60 },
    { .vic = 1, .clock_khz = 25175, .hdisplay = 640, .hsync_start = 656, .hsync_end = 752, .htotal = 800,
      .vdisplay = 480, .vsync_start = 490, .vsync_end = 492, .vtotal = 525, .vrefresh = 60,
      .flags = HDMI_T_ASPECT_4_3 },
};
enum { STD_1080, STD_720, STD_768, STD_480 };

static bool same_mode(const timings_t *a, const timings_t *b)
{
    return a->clock_khz == b->clock_khz && a->hdisplay == b->hdisplay && a->vdisplay == b->vdisplay &&
           a->htotal == b->htotal && a->vtotal == b->vtotal;
}

/* 18-byte detailed timing descriptor; false if it is no usable mode */
static bool parse_dtd(const u8 *b, u32 max_khz, timings_t *t)
{
    memset(t, 0, sizeof(*t));
    t->clock_khz = (u32)(b[0] | b[1] << 8) * 10;
    if (!t->clock_khz || t->clock_khz > max_khz || (b[17] & 0x80))       /* interlaced */
        return false;
    int ha = b[2] | (b[4] & 0xF0) << 4, hbl = b[3] | (b[4] & 0x0F) << 8;
    int va = b[5] | (b[7] & 0xF0) << 4, vbl = b[6] | (b[7] & 0x0F) << 8;
    int hso = b[8] | (b[11] & 0xC0) << 2, hsw = b[9] | (b[11] & 0x30) << 4;
    int vso = b[10] >> 4 | (b[11] & 0x0C) << 2, vsw = (b[10] & 0x0F) | (b[11] & 0x03) << 4;
    if (ha < 640 || ha > 1920 || va < 480 || va > 1200 || hso + hsw > hbl || vso + vsw > vbl || !hsw || !vsw)
        return false;
    t->hdisplay = (u16)ha;
    t->hsync_start = (u16)(ha + hso);
    t->hsync_end = (u16)(ha + hso + hsw);
    t->htotal = (u16)(ha + hbl);
    t->vdisplay = (u16)va;
    t->vsync_start = (u16)(va + vso);
    t->vsync_end = (u16)(va + vso + vsw);
    t->vtotal = (u16)(va + vbl);
    u32 tot = (u32)t->htotal * t->vtotal;
    t->vrefresh = (u16)((t->clock_khz * 1000u + tot / 2) / tot);
    if (t->vrefresh < 23 || t->vrefresh > 76)
        return false;
    if ((b[17] & 0x18) == 0x18)                       /* separate digital sync */
        t->flags |= (b[17] & 2 ? HDMI_T_HSYNC_POS : 0) | (b[17] & 4 ? HDMI_T_VSYNC_POS : 0);
    if (ha * 9 == va * 16)
        t->flags |= HDMI_T_ASPECT_16_9;
    else if (ha * 3 == va * 4)
        t->flags |= HDMI_T_ASPECT_4_3;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(std_modes); i++)
        if (same_mode(t, &std_modes[i]))
            t->vic = std_modes[i].vic;
    return true;
}

void hdmi_pick_mode(const u8 *e, int len, u32 max_khz, timings_t *t)
{
    static const u8 magic[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    bool ok = false, hdmi = false;
    u32 vics = 0;                                     /* bit v: CEA mode v listed (1..31) */
    timings_t c;
    if (len >= 128 && !memcmp(e, magic, 8)) {
        for (int d = 0; d < 4 && !ok; d++)            /* the first one is the preferred mode */
            ok = parse_dtd(e + 54 + d * 18, max_khz, t);
        if (len >= 256 && e[128] == 0x02) {           /* CEA extension */
            const u8 *x = e + 128;
            int dtd = x[2] >= 4 && x[2] <= 127 ? x[2] : 127;
            for (int o = 4; o < dtd && o + 1 + (x[o] & 0x1F) <= dtd; o += 1 + (x[o] & 0x1F)) {
                int tag = x[o] >> 5, n = x[o] & 0x1F;
                if (tag == 3 && n >= 3 && x[o + 1] == 0x03 && x[o + 2] == 0x0C && x[o + 3] == 0x00)
                    hdmi = true;
                for (int i = 1; tag == 2 && i <= n; i++) {
                    int v = x[o + i] >= 129 && x[o + i] <= 192 ? x[o + i] & 0x7F : x[o + i];
                    if (v < 32)
                        vics |= 1u << v;
                }
            }
            for (int o = dtd; !ok && o + 18 <= 127; o += 18)
                if (parse_dtd(x + o, max_khz, &c)) {
                    *t = c;
                    ok = true;
                }
        }
        if (!ok) {
            int m = (vics & 1u << 16) && max_khz >= 148500 ? STD_1080
                  : (vics & 1u << 4) && max_khz >= 74250 ? STD_720
                  : (e[36] & 0x08) && max_khz >= 65000 ? STD_768 : STD_480;     /* established timings */
            *t = std_modes[m];
            ok = true;
        }
    }
    if (!ok)
        *t = std_modes[STD_480];
    if (!hdmi) {
        t->flags |= HDMI_T_DVI;                       /* no infoframes, full range */
        t->vic = 0;
    } else if (t->vic > 1) {
        t->flags |= HDMI_T_RGB_LIMITED;               /* CEA-861 default for these modes */
    }
}
