/* Paravirtual display backend (emulator): the RGB565 frame buffer lives in the
 * PV window and the bridge shows it on the device skin.
 *
 * The PV frame buffer is itself the "panel RAM", so flush() compares the
 * caller's rectangle against it and only copies the pixel spans that changed;
 * dirty_* reports the bounding box of what really changed and frame_seq is
 * bumped only if something did (an unchanged redraw costs the host nothing).
 * Note for hosts: dirty_* describes the last flush only; if frame_seq advanced
 * by more than one since the host last looked, repaint everything.        */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include <cz/mem.h>
#include <string.h>
#include "display_priv.h"

#define W CZ_LCD_WIDTH
#define H CZ_LCD_HEIGHT

static bool active;
static cz_display_stats_t stats;

static int pv_flush(const u16 *fb, const cz_rect_t *r)
{
    volatile struct czpv_display *d = CZ_PV_DISPLAY;
    /* Normal non-cacheable memory: plain (vectorisable) accesses are fine */
    u16 *dst = (u16 *)(uintptr_t)cz_pv(CZPV_OFF_FB);
    int x0 = CZ_CLAMP(r->x0, 0, W), x1 = CZ_CLAMP(r->x1, 0, W);
    int y0 = CZ_CLAMP(r->y0, 0, H), y1 = CZ_CLAMP(r->y1, 0, H);
    if (x0 >= x1 || y0 >= y1)
        return 0;
    stats.flushes++;
    int bx0 = W, bx1 = 0, by0 = H, by1 = 0;
    for (int y = y0; y < y1; y++) {
        const u16 *s = fb + y * W;
        u16 *o = dst + y * W;
        if (memcmp(s + x0, o + x0, (size_t)(x1 - x0) * 2) == 0)
            continue;
        int l = x0, rr = x1 - 1;
        while (s[l] == o[l]) l++;
        while (s[rr] == o[rr]) rr--;
        memcpy(o + l, s + l, (size_t)(rr - l + 1) * 2);
        stats.pixels_sent += (u64)(rr - l + 1);
        bx0 = CZ_MIN(bx0, l); bx1 = CZ_MAX(bx1, rr + 1);
        by0 = CZ_MIN(by0, y); by1 = y + 1;
    }
    if (by0 >= by1) {
        stats.flushes_skipped++;
        return 0;
    }
    stats.rects_sent++;
    d->dirty_x0 = bx0; d->dirty_y0 = by0; d->dirty_x1 = bx1; d->dirty_y1 = by1;
    CZ_DMB();
    d->frame_seq++;
    return 0;
}

static void pv_wait_idle(void) {}   /* flushes are synchronous */

static void pv_backlight(int p)
{
    CZ_PV_DISPLAY->backlight = (u32)CZ_CLAMP(p, 0, 100);
    stats.backlight_permille = cz_display_bl_permille(p);
}

static void pv_power(bool on)
{
    if (on == (stats.state == 1))
        return;
    CZ_DMB();
    CZ_PV_DISPLAY->power = on;
    if (on)
        stats.wakes++;
    else
        stats.sleeps++;
    stats.state = on ? 1 : 2;
}

static const cz_display_ops_t pv_ops = {
    .name = "pv-display",
    .flush = pv_flush,
    .wait_idle = pv_wait_idle,
    .set_backlight = pv_backlight,
    .set_power = pv_power,
};

bool cz_pv_display_active(void) { return active; }

void cz_pv_display_get_stats(cz_display_stats_t *st)
{
    *st = stats;
    st->backend = "pv-display";
}

int cz_pv_display_init(void)
{
    if (!cz_pv_present())
        return 0;
    volatile struct czpv_display *d = CZ_PV_DISPLAY;
    d->width = W;
    d->height = H;
    d->format = 0;
    d->fb_offset = CZPV_OFF_FB;
    d->power = 1;
    stats.state = 1;
    active = true;
    cz_pv_set_feature(CZPV_F_DISPLAY);

    /* instant splash, overwritten by the GUI's first frame */
    u16 *tmp = cz_malloc(W * H * 2);
    if (tmp) {
        cz_display_splash_render(tmp, NULL);
        static const cz_rect_t full = { 0, 0, W, H };
        pv_flush(tmp, &full);
        cz_free(tmp);
    }
    cz_display_register_backend(&pv_ops);
    return 0;
}
CZ_INIT(cz_pv_display_init, CZ_INIT_DRIVER);
