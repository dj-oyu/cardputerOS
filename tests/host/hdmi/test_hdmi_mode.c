/* hdmi_pick_mode: EDIDs built here (no real monitor's serial number). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../drivers/hdmi/hdmi_mode.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const u8 dtd_1080[18] = { 0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0x00, 0x0F, 0x28, 0x21, 0, 0, 0x1E };
static const u8 dtd_720[18] = { 0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28, 0x55, 0x00, 0x0F, 0x28, 0x21, 0, 0, 0x1E };
/* 1920x1080 at 144 Hz: 325.08 MHz */
static const u8 dtd_144[18] = { 0xFC, 0x7E, 0x80, 0x88, 0x70, 0x38, 0x12, 0x40, 0x18, 0x20, 0x35, 0x00, 0x0F, 0x28, 0x21, 0, 0, 0x1E };
/* 1280x1024 at 60 Hz: 108 MHz */
static const u8 dtd_sxga[18] = { 0x30, 0x2A, 0x00, 0x98, 0x51, 0x00, 0x2A, 0x40, 0x30, 0x70, 0x13, 0x00, 0x0F, 0x28, 0x21, 0, 0, 0x1E };
static const u8 hdmi_vsdb[] = { 0x65, 0x03, 0x0C, 0x00, 0x10, 0x00 };

static void edid(u8 e[256], const u8 *dtd, const u8 *vics, int nv, bool hdmi, const u8 *ext_dtd)
{
    static const u8 magic[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    memset(e, 0, 256);
    memcpy(e, magic, 8);
    if (dtd)
        memcpy(e + 54, dtd, 18);
    e[126] = 1;
    u8 *x = e + 128;
    x[0] = 0x02; x[1] = 0x03;
    int o = 4;
    if (nv) {
        x[o++] = (u8)(0x40 | nv);
        memcpy(x + o, vics, (size_t)nv);
        o += nv;
    }
    if (hdmi) {
        memcpy(x + o, hdmi_vsdb, sizeof(hdmi_vsdb));
        o += (int)sizeof(hdmi_vsdb);
    }
    x[2] = (u8)o;
    if (ext_dtd)
        memcpy(x + o, ext_dtd, 18);
}

static bool sane(const timings_t *t)
{
    return t->hdisplay >= 640 && t->hdisplay <= 1920 && t->vdisplay >= 480 && t->vdisplay <= 1200 &&
           t->hdisplay <= t->hsync_start && t->hsync_start < t->hsync_end && t->hsync_end <= t->htotal &&
           t->vdisplay <= t->vsync_start && t->vsync_start < t->vsync_end && t->vsync_end <= t->vtotal &&
           t->clock_khz && t->clock_khz <= 162000 && t->vrefresh >= 23;
}

int main(void)
{
    u8 e[256];
    timings_t t;
    static const u8 v16[] = { 0x90, 0x04, 0x01 }, v4[] = { 0x04, 0x01 };

    /* the preferred mode, with everything the firmware needs */
    edid(e, dtd_1080, v16, 3, true, NULL);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1920 && t.hsync_start == 2008 && t.hsync_end == 2052 && t.htotal == 2200);
    CHECK(t.vdisplay == 1080 && t.vsync_start == 1084 && t.vsync_end == 1089 && t.vtotal == 1125);
    CHECK(t.clock_khz == 148500 && t.vrefresh == 60 && t.vic == 16);
    CHECK(t.flags == (HDMI_T_HSYNC_POS | HDMI_T_VSYNC_POS | HDMI_T_ASPECT_16_9 | HDMI_T_RGB_LIMITED));
    edid(e, dtd_720, NULL, 0, true, NULL);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1280 && t.vdisplay == 720 && t.vic == 4 && t.vrefresh == 60);

    /* no HDMI block (DVI): no VIC, full range */
    edid(e, dtd_1080, NULL, 0, false, NULL);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1920 && t.vic == 0 && (t.flags & HDMI_T_DVI) && !(t.flags & HDMI_T_RGB_LIMITED));
    edid(e, dtd_sxga, NULL, 0, false, NULL);
    hdmi_pick_mode(e, 128, 162000, &t);
    CHECK(t.hdisplay == 1280 && t.vdisplay == 1024 && t.clock_khz == 108000 && t.vic == 0 && sane(&t));

    /* preferred mode too fast: another detailed mode, else a listed standard one */
    edid(e, dtd_144, v16, 3, true, dtd_720);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1280 && t.vic == 4);
    edid(e, dtd_144, v16, 3, true, NULL);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1920 && t.vic == 16 && t.clock_khz == 148500);
    edid(e, dtd_144, v4, 2, true, NULL);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1280 && t.vic == 4);
    edid(e, dtd_144, NULL, 0, false, NULL);
    e[36] = 0x08;
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 1024 && t.vdisplay == 768);

    /* interlaced is not taken; no EDID or a broken one: 640x480 */
    u8 il[18];
    memcpy(il, dtd_1080, 18);
    il[17] |= 0x80;
    edid(e, il, NULL, 0, true, NULL);
    hdmi_pick_mode(e, 256, 162000, &t);
    CHECK(t.hdisplay == 640 && t.vic == 1 && !(t.flags & HDMI_T_RGB_LIMITED));
    hdmi_pick_mode(e, 0, 162000, &t);
    CHECK(t.hdisplay == 640 && t.vdisplay == 480 && sane(&t));

    /* junk: always a mode every field of which makes sense, no overrun (ASan) */
    srand(1);
    for (int i = 0; i < 200000; i++) {
        int len = i & 1 ? 256 : 128;
        u8 *h = malloc((size_t)len);
        edid(e, dtd_1080, v16, 3, true, dtd_720);
        for (int k = 0; k < 12; k++)
            e[8 + rand() % 248] = (u8)rand();
        memcpy(h, e, (size_t)len);
        hdmi_pick_mode(h, len, 162000, &t);
        if (!sane(&t)) {
            CHECK(!"sane mode from junk");
            break;
        }
        free(h);
    }
    checks++;
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails != 0;
}
