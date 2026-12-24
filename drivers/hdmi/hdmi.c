/* HDMI output: mode/EDID queries, scan-out layers, hot-plug, power.
 *
 * The firmware drives HDMI (encoder, PHY, PLLH, EDID, mode).  We only hand
 * it pixels, two ways (see include/cz/hdmi.h):
 *
 *  plane (hardware)  mailbox SET_PLANE (0x00048015), the "firmware KMS"
 *                    interface of Linux' vc4_firmware_kms.c: the HVS scans
 *                    a buffer in ARM RAM out (bus address, 0xC0000000 alias)
 *                    and scales it to dst_w x dst_h.  Layers are plane ids
 *                    0..7 of display 2 (HDMI0).  An empty SET_PLANE (no
 *                    pixels) hides a plane.
 *  fb (QEMU)         the classic ALLOCATE_BUFFER frame buffer, which QEMU's
 *                    bcm2835_fb displays.  One layer, no scaling.
 *
 * Hot-plug: the sink's HPD reaches the CM0 on GPIO28, active low (Linux
 * bcm2710-rpi-cm0.dts: hpd-gpios = <&gpio 28 GPIO_ACTIVE_LOW>).  Both edges
 * interrupt; the worker debounces, re-reads the timing and the EDID and
 * tells the listeners.  In the emulator the PV poll watches hdmi_hpd.
 *
 * Power: SET_DISPLAY_POWER (0x00048019) turns the output off while no layer
 * is shown, while no sink is connected and while blanked.
 */
#include <cz/kernel.h>
#include <cz/hdmi.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/board.h>
#include <cz/pv_guest.h>
#include <cz/mmio.h>
#include <stdlib.h>
#include <string.h>
#include "hdmi_mode.h"

#define TAG_GET_EDID_BLOCK_DISPLAY 0x00030023
#define TAG_FB_ALLOCATE            0x00040001
#define TAG_FB_BLANK               0x00040002
#define TAG_FB_GET_PHYS_WH         0x00040003
#define TAG_FB_GET_PITCH           0x00040008
#define TAG_FB_RELEASE             0x00048001
#define TAG_FB_SET_PHYS_WH         0x00048003
#define TAG_FB_SET_VIRT_WH         0x00048004
#define TAG_FB_SET_DEPTH           0x00048005
#define TAG_FB_SET_PIXEL_ORDER     0x00048006
#define TAG_FB_SET_VIRT_OFFSET     0x00048009
#define TAG_GET_NUM_DISPLAYS       0x00040013
#define TAG_SET_DISPLAY_NUM        0x00048013
#define TAG_GET_DISPLAY_ID         0x00040016
#define TAG_GET_DISPLAY_TIMING     0x00040017
#define TAG_GET_DISPLAY_CFG        0x00040018
#define TAG_SET_DISPLAY_TIMING     0x00048017
#define TAG_SET_PLANE              0x00048015
#define TAG_SET_DISPLAY_POWER      0x00048019
#define TAG_GET_DOMAIN_STATE       0x00030030

#define HDMI_DOMAIN    6      /* firmware power domain of the HDMI block and its PixelValve */

#define HDMI0_DISPLAY  2      /* firmware display number of HDMI0 */
#define PLANES_PER_CRTC 8     /* firmware plane ids per display (fkms) */
#define HPD_GPIO       28     /* active low */
#define HPD_DEBOUNCE_MS 150
#define WAKE_SETTLE_US  5000000u    /* after the output comes back on ... */
#define WAKE_PULSE_MS   1500        /* ... a sink may let go of HPD for this long */

#define VC_IMAGE_RGB565   1
#define VC_IMAGE_ARGB8888 43
#define VC_IMAGE_XRGB8888 44

/* SET_PLANE payload (vc4_firmware_kms.c struct set_plane), 60 bytes. */
typedef struct CZ_PACKED {
    u8  display, plane_id, vc_image_type;
    i8  layer;
    u16 width, height;
    u16 pitch, vpitch;
    u32 src_x, src_y, src_w, src_h;       /* 16.16 */
    i16 dst_x, dst_y;
    u16 dst_w, dst_h;
    u8  alpha, num_planes, is_vu, color_encoding;
    u32 planes[4];                        /* bus addresses */
    u32 transform;
} set_plane_t;
_Static_assert(sizeof(set_plane_t) == 60, "set_plane layout");

static struct {
    bool inited;
    int  method;                  /* 0 none, 1 plane, 2 fb */
    bool connected, active, on, want_on, powered;
    bool missed;                  /* HPD moved while blanked: look at the sink when the output is back */
    u64  on_us;                   /* when cz_hdmi_set_power(true) ended a blank */
    int  w, h, hz;
    u32  pixel_khz;
    int  display_id;
    u8   edid[256];
    int  edid_len;
    int  mm_w, mm_h;
    char monitor[14];
    u32  planes_set, hotplugs;
    u32  shown;                   /* bit n: layer n visible */
    cz_hdmi_layer_t layers[CZ_HDMI_PLANES];
    /* fb (QEMU) */
    void *fb;
    int  fb_pitch, fb_format;
    u32  fb_size;
} hd;

static cz_mutex_t hd_mx = CZ_MUTEX_INIT(hd_mx);
static cz_sem_t hd_sem;
static struct { cz_hdmi_listener_t fn; void *arg; } listeners[4];

/* ======================================================================
 * firmware helpers
 * ====================================================================== */
static int mbox_tag(u32 tag, void *data, u32 req, u32 len)
{
    int r = cz_mbox_call_tag(tag, data, req, len);
    return r < 0 ? r : 0;
}

static int set_display_power(bool on)
{
    if (hd.method != 1)
        return 0;
    u32 v[2] = { (u32)hd.display_id, on ? 1u : 0u };
    int r = mbox_tag(TAG_SET_DISPLAY_POWER, v, 8, 8);
    if (!r)
        hd.powered = on;
    return r;
}

static void parse_edid(void)
{
    hd.mm_w = hd.mm_h = 0;
    hd.monitor[0] = 0;
    if (hd.edid_len < 128)
        return;
    static const u8 magic[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    if (memcmp(hd.edid, magic, 8))
        return;
    hd.mm_w = hd.edid[21] * 10;              /* cm */
    hd.mm_h = hd.edid[22] * 10;
    for (int d = 0; d < 4; d++) {
        const u8 *b = hd.edid + 54 + d * 18;
        if (b[0] || b[1]) {                  /* detailed timing: size in mm */
            if (d == 0) {
                int mw = b[12] | ((b[14] & 0xF0) << 4), mh = b[13] | ((b[14] & 0x0F) << 8);
                if (mw && mh) {
                    hd.mm_w = mw;
                    hd.mm_h = mh;
                }
            }
            continue;
        }
        if (b[3] == 0xFC) {                  /* monitor name */
            int n = 0;
            for (; n < 13 && b[5 + n] != 0x0A; n++)
                hd.monitor[n] = (char)(b[5 + n] >= 0x20 && b[5 + n] < 0x7F ? b[5 + n] : '?');
            while (n > 0 && hd.monitor[n - 1] == ' ')
                n--;
            hd.monitor[n] = 0;
        }
    }
}

static void read_edid(void)
{
    hd.edid_len = 0;
    for (int blk = 0; blk < 2; blk++) {
        u32 buf[2 + 32];
        memset(buf, 0, sizeof(buf));
        buf[0] = (u32)blk;
        buf[1] = (u32)hd.display_id;
        if (mbox_tag(TAG_GET_EDID_BLOCK_DISPLAY, buf, 8, sizeof(buf)) || buf[0] != (u32)blk)
            break;
        memcpy(hd.edid + blk * 128, &buf[2], 128);
        hd.edid_len = (blk + 1) * 128;
        if (blk == 0 && hd.edid[126] == 0)   /* no extension blocks */
            break;
    }
    parse_edid();
}

/* The cut-down firmware does not answer GET_DISPLAY_TIMING: read the mode
 * from PixelValve 2 (HDMI), which the firmware programmed.  PV_HORZA =
 * HBP << 16 | HSYNC, PV_HORZB = HFP << 16 | HACTIVE, PV_VERTA/B likewise;
 * the pixel clock comes from the mailbox (clock 9, PIXEL). */
/* The PixelValve and HVS registers are read only while the firmware reports
 * the HDMI power domain on: with the domain off (or on a QEMU without those
 * blocks, as the CZ_FORCE_PLATFORM_HW build runs) the access aborts. */
static bool hdmi_domain_on(void)
{
    u32 v[2] = { HDMI_DOMAIN, ~0u };
    int r = cz_mbox_call_tag(TAG_GET_DOMAIN_STATE, v, sizeof(v), sizeof(v));
    return r >= (int)sizeof(v) && v[0] == HDMI_DOMAIN && v[1] != ~0u && v[1] != 0;
}

static bool pv2_mode(void)
{
    if (!hdmi_domain_on())
        return false;
    uintptr_t pv = CZ_PERIPH_BASE + 0x807000;
    u32 c = mmio_read32(pv + 0x00);
    if (!(c & 1))                                   /* PV_CONTROL_EN */
        return false;
    u32 ha = mmio_read32(pv + 0x0c), hb = mmio_read32(pv + 0x10);
    u32 va = mmio_read32(pv + 0x14), vb = mmio_read32(pv + 0x18);
    u32 hact = hb & 0xFFFF, vact = vb & 0xFFFF;
    if (!hact || !vact)
        return false;
    u32 htot = hact + (hb >> 16) + (ha >> 16) + (ha & 0xFFFF);
    u32 vtot = vact + (vb >> 16) + (va >> 16) + (va & 0xFFFF);
    hd.w = (int)hact;
    hd.h = (int)vact;
    u32 hz = 0;
    if (!cz_mbox_get_clock_rate(CZ_CLK_PIXEL, &hz) && hz > 1000000 && htot && vtot) {
        hd.pixel_khz = hz / 1000;
        hd.hz = (int)((hz + htot * vtot / 2) / (htot * vtot));
    } else {
        hd.pixel_khz = 0;
        hd.hz = 60;
    }
    return true;
}

/* Re-read the firmware's view of the output (hardware). */
static void query_hw(void)
{
    timings_t t;
    memset(&t, 0, sizeof(t));
    t.display = (u8)hd.display_id;
    hd.active = false;
    if (!mbox_tag(TAG_GET_DISPLAY_TIMING, &t, sizeof(t), sizeof(t)) && t.clock_khz && t.hdisplay &&
        t.vdisplay) {
        hd.active = true;
        hd.w = t.hdisplay;
        hd.h = t.vdisplay;
        hd.pixel_khz = t.clock_khz;
        u32 tot = (u32)t.htotal * t.vtotal;
        hd.hz = t.vrefresh ? t.vrefresh : tot ? (int)((t.clock_khz * 1000u + tot / 2) / tot) : 0;
    } else if (pv2_mode()) {
        hd.active = true;
    } else {
        /* the frame buffer size the firmware reports for this display */
        u32 v[2] = { (u32)hd.display_id, 0 };
        u32 wh[2] = { 0, 0 };
        if (!mbox_tag(TAG_SET_DISPLAY_NUM, v, 4, 4) && !mbox_tag(TAG_FB_GET_PHYS_WH, wh, 0, 8) && wh[0] &&
            wh[1]) {
            hd.active = true;
            hd.w = (int)wh[0];
            hd.h = (int)wh[1];
        }
    }
    read_edid();
}

/* Booted without a monitor, the firmware has HDMI off and never picks a mode
 * by itself: choose one from the EDID and set it, as Linux' firmware KMS does. */
static int set_mode(void)
{
    timings_t t;
    u32 cfg[2] = { 0, 0 };
    if (mbox_tag(TAG_GET_DISPLAY_CFG, cfg, 0, 8) || cfg[0] < 25175000)
        cfg[0] = 162000000;
    hdmi_pick_mode(hd.edid, hd.edid_len, cfg[0] / 1000, &t);
    t.display = (u8)hd.display_id;
    /* like SET_PLANE, applied without the response bit: look at the result */
    cz_mbox_call_tag(TAG_SET_DISPLAY_TIMING, &t, sizeof(t), sizeof(t));
    set_display_power(true);
    cz_sleep_ms(200);
    query_hw();
    CZ_LOGI("hdmi", "set mode %ux%u@%u %u kHz vic %u flags %x: %s", t.hdisplay, t.vdisplay, t.vrefresh,
            t.clock_khz, t.vic, t.flags, hd.active ? "active" : "not taken");
    return hd.active ? 0 : -CZ_EIO;
}

static bool hpd_level(void)
{
    if (cz_platform() == CZ_PLATFORM_HW)
        return !cz_gpio_read(HPD_GPIO);
    if (cz_pv_host_features() & CZPV_F_HDMI)
        return CZ_PV_HDR->hdmi_hpd != 0;
    return false;
}

/* ======================================================================
 * QEMU frame buffer (ALLOCATE_BUFFER)
 * ====================================================================== */
static void fb_release(void)
{
    if (!hd.fb)
        return;
    u32 v[1] = { 0 };
    mbox_tag(TAG_FB_RELEASE, v, 0, 4);
    hd.fb = NULL;
    CZ_PV_HDR->hdmi_fb = 0;
}

static void *fb_alloc(int w, int h, int format, int *pitch)
{
    fb_release();
    int depth = format == CZ_HDMI_RGB565 ? 16 : 32;
    u32 msg[64] CZ_ALIGNED(16);
    int i = 2;
#define TAG(t, n, ...) do { u32 vals_[] = { __VA_ARGS__ }; msg[i++] = (t); msg[i++] = (n) * 4; \
        msg[i++] = 0; for (unsigned k_ = 0; k_ < (n); k_++) msg[i++] = k_ < CZ_ARRAY_SIZE(vals_) ? vals_[k_] : 0; } while (0)
    TAG(TAG_FB_SET_PHYS_WH, 2, (u32)w, (u32)h);
    TAG(TAG_FB_SET_VIRT_WH, 2, (u32)w, (u32)h);
    TAG(TAG_FB_SET_VIRT_OFFSET, 2, 0, 0);
    TAG(TAG_FB_SET_DEPTH, 1, (u32)depth);
    TAG(TAG_FB_SET_PIXEL_ORDER, 1, 1);          /* RGB */
    int alloc_at = i;
    TAG(TAG_FB_ALLOCATE, 2, 4096, 0);
    int pitch_at = i;
    TAG(TAG_FB_GET_PITCH, 1, 0);
#undef TAG
    msg[i++] = 0;
    msg[0] = (u32)i * 4;
    msg[1] = 0;
    if (cz_mbox_property(msg) < 0)
        return NULL;
    u32 base = msg[alloc_at + 3], size = msg[alloc_at + 4], p = msg[pitch_at + 3];
    if (!base || !size || !p)
        return NULL;
    hd.fb = (void *)(uintptr_t)CZ_BUS_TO_PHYS(base);
    hd.fb_size = size;
    hd.fb_pitch = (int)p;
    hd.fb_format = format;
    if (pitch)
        *pitch = (int)p;
    return hd.fb;
}

/* ======================================================================
 * public API
 * ====================================================================== */
void cz_hdmi_info(cz_hdmi_info_t *o)
{
    memset(o, 0, sizeof(*o));
    cz_mutex_lock(&hd_mx);
    o->connected = hd.connected;
    o->active = hd.active;
    o->on = hd.powered || (hd.method == 2 && hd.fb);
    o->width = hd.w;
    o->height = hd.h;
    o->refresh_hz = hd.hz;
    o->pixel_khz = hd.pixel_khz;
    o->mm_w = hd.mm_w;
    o->mm_h = hd.mm_h;
    memcpy(o->monitor, hd.monitor, sizeof(o->monitor));
    o->display_id = hd.display_id;
    o->method = hd.method == 1 ? "plane" : hd.method == 2 ? "fb" : "none";
    o->planes_set = hd.planes_set;
    o->hotplugs = hd.hotplugs;
    cz_mutex_unlock(&hd_mx);
}

bool cz_hdmi_connected(void) { return hd.connected && hd.active; }

int cz_hdmi_edid(u8 *buf, int len)
{
    cz_mutex_lock(&hd_mx);
    int n = CZ_MIN(len, hd.edid_len);
    memcpy(buf, hd.edid, (size_t)n);
    cz_mutex_unlock(&hd_mx);
    return n;
}

void *cz_hdmi_alloc(int w, int h, int format, int *pitch)
{
    if (w <= 0 || h <= 0)
        return NULL;
    int bpp = format == CZ_HDMI_RGB565 ? 2 : 4;
    if (hd.method == 2) {
        cz_mutex_lock(&hd_mx);
        void *p = fb_alloc(w, h, format, pitch);
        cz_mutex_unlock(&hd_mx);
        return p;
    }
    if (hd.method != 1)
        return NULL;
    int pt = (w * bpp + 63) & ~63;
    void *p = cz_memalign(64, (size_t)pt * h);
    if (p && pitch)
        *pitch = pt;
    return p;
}

void cz_hdmi_free(void *pixels)
{
    if (!pixels)
        return;
    cz_mutex_lock(&hd_mx);
    for (int n = 0; n < CZ_HDMI_PLANES; n++)
        if ((hd.shown & (1u << n)) && hd.layers[n].pixels == pixels)
            CZ_LOGW("hdmi", "freeing the buffer of visible layer %d", n);
    if (hd.method == 2) {
        if (pixels == hd.fb)
            fb_release();
        cz_mutex_unlock(&hd_mx);
        return;
    }
    cz_mutex_unlock(&hd_mx);
    cz_free(pixels);
}

/* emulator: tell the host where the picture is (czrun hshot) */
static void pv_publish(void)
{
    if (hd.method != 2)
        return;
    volatile struct czpv_header *h = CZ_PV_HDR;
    bool on = hd.fb && (hd.shown & 1) && hd.want_on && hd.connected;
    h->hdmi_fb_wh = hd.fb ? (u32)(hd.layers[0].width << 16 | hd.layers[0].height) : 0;
    h->hdmi_fb_pitch = (u32)hd.fb_pitch;
    h->hdmi_fb_format = (u32)hd.fb_format;
    h->hdmi_fb = on ? (u32)(uintptr_t)hd.fb : 0;
    h->hdmi_seq++;
}

void cz_hdmi_flush(const void *pixels, int pitch, int y0, int y1)
{
    if (hd.method == 2 && pixels == hd.fb) {
        CZ_PV_HDR->hdmi_seq++;
        return;
    }
    if (hd.method != 1 || !pixels || y1 <= y0)
        return;
    cz_dcache_clean((const u8 *)pixels + (size_t)y0 * pitch, (size_t)(y1 - y0) * pitch);
}

static int plane_send(int n, const cz_hdmi_layer_t *l)
{
    set_plane_t sp;
    memset(&sp, 0, sizeof(sp));
    sp.display = (u8)hd.display_id;
    sp.plane_id = (u8)n;                       /* display index 0: ids 0..7 */
    if (l) {
        sp.vc_image_type = l->format == CZ_HDMI_RGB565 ? VC_IMAGE_RGB565
                         : l->format == CZ_HDMI_ARGB8888 ? VC_IMAGE_ARGB8888 : VC_IMAGE_XRGB8888;
        sp.layer = (i8)CZ_CLAMP(l->layer, -127, 127);
        sp.width = (u16)l->width;
        sp.height = (u16)l->height;
        sp.pitch = (u16)l->pitch;
        sp.src_w = (u32)l->width << 16;
        sp.src_h = (u32)l->height << 16;
        sp.dst_x = (i16)l->dst_x;
        sp.dst_y = (i16)l->dst_y;
        sp.dst_w = (u16)(l->dst_w ? l->dst_w : l->width);
        sp.dst_h = (u16)(l->dst_h ? l->dst_h : l->height);
        sp.alpha = l->alpha;
        sp.num_planes = 1;
        sp.planes[0] = CZ_PHYS_TO_BUS(l->pixels);
    }
    /* The firmware applies the plane but does not set the tag's response bit
     * (Linux only checks the buffer status): -CZ_ENOSYS is success here. */
    int r = cz_mbox_call_tag(TAG_SET_PLANE, &sp, sizeof(sp), sizeof(sp));
    hd.planes_set++;
    return r == -CZ_ENOSYS || r >= 0 ? 0 : r;
}

/* Output on only while something is shown on a connected sink and nobody
 * blanked it.  Off also hides every plane: the pixel valve keeps running
 * with the output off, and a plane left in the display list would still be
 * fetched from DRAM 60 times a second. */
static void update_power_locked(void)
{
    bool want = hd.want_on && hd.connected && hd.shown;
    if (hd.method == 1 && want != hd.powered) {
        if (!want)
            for (int n = 0; n < CZ_HDMI_PLANES; n++)
                if (hd.shown & (1u << n))
                    plane_send(n, NULL);
        set_display_power(want);
        hd.powered = want;
        if (want)   /* the layers come back */
            for (int n = 0; n < CZ_HDMI_PLANES; n++)
                if (hd.shown & (1u << n))
                    plane_send(n, &hd.layers[n]);
    }
}

int cz_hdmi_set_layer(int n, const cz_hdmi_layer_t *l)
{
    if (n < 0 || n >= CZ_HDMI_PLANES)
        return -CZ_EINVAL;
    if (l && (!l->pixels || l->width <= 0 || l->height <= 0 || l->pitch <= 0))
        return -CZ_EINVAL;
    cz_mutex_lock(&hd_mx);
    int r = 0;
    if (hd.method == 1) {
        if (l) {
            hd.layers[n] = *l;
            hd.shown |= 1u << n;
        } else {
            hd.shown &= ~(1u << n);
        }
        if (hd.powered || !l)
            r = plane_send(n, l);
        update_power_locked();
    } else if (hd.method == 2) {
        /* the frame buffer is always shown; layers other than 0 are not supported */
        if (n != 0)
            r = -CZ_ENOSYS;
        else if (l && l->pixels != hd.fb)
            r = -CZ_EINVAL;             /* only the frame buffer can be shown */
        else if (l) {
            hd.layers[0] = *l;
            hd.shown |= 1;
        } else
            hd.shown &= ~1u;
        pv_publish();
    } else {
        r = -CZ_ENODEV;
    }
    cz_mutex_unlock(&hd_mx);
    return r;
}

void cz_hdmi_set_power(bool on)
{
    cz_mutex_lock(&hd_mx);
    if (on && !hd.want_on)
        hd.on_us = cz_time_us();
    hd.want_on = on;
    update_power_locked();
    pv_publish();
    bool look = on && hd.missed;
    cz_mutex_unlock(&hd_mx);
    if (look)
        cz_sem_post(&hd_sem);
}

void cz_hdmi_add_listener(cz_hdmi_listener_t fn, void *arg)
{
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(listeners); i++)
        if (!listeners[i].fn) {
            listeners[i].arg = arg;
            listeners[i].fn = fn;
            return;
        }
}

/* ======================================================================
 * hot-plug
 * ====================================================================== */
static void hpd_irq(unsigned pin, void *arg)
{
    (void)pin;
    (void)arg;
    cz_sem_post(&hd_sem);
}

static void notify(bool c)
{
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(listeners); i++)
        if (listeners[i].fn)
            listeners[i].fn(c, listeners[i].arg);
}

static u32 pv_hpd_last;
static void pv_hpd_poll(void)
{
    u32 v = CZ_PV_HDR->hdmi_hpd;
    if (v != pv_hpd_last) {
        pv_hpd_last = v;
        cz_sem_post(&hd_sem);
    }
}

/* The sink after a blank or a short loss of HPD: true if it is another one (or
 * another mode).  The firmware may have dropped the planes meanwhile. */
static bool sink_changed_locked(void)
{
    if (hd.method != 1)
        return false;
    int w = hd.w, h = hd.h;
    char mon[sizeof(hd.monitor)];
    memcpy(mon, hd.monitor, sizeof(mon));
    query_hw();
    if (!hd.active) {                      /* no answer: keep what we had */
        hd.active = true;
        hd.w = w;
        hd.h = h;
        memcpy(hd.monitor, mon, sizeof(mon));
    }
    if (hd.powered)
        for (int n = 0; n < CZ_HDMI_PLANES; n++)
            if (hd.shown & (1u << n))
                plane_send(n, &hd.layers[n]);
    return w != hd.w || h != hd.h || strcmp(mon, hd.monitor) != 0;
}

static void hdmi_thread(void *arg)
{
    (void)arg;
    /* The firmware leaves the output on after boot.  Nobody showing anything
     * a few seconds later (no desktop, wm.enable=0): turn it off. */
    if (cz_sem_wait(&hd_sem, 5000) != 0) {
        cz_mutex_lock(&hd_mx);
        update_power_locked();
        cz_mutex_unlock(&hd_mx);
    } else {
        cz_sem_post(&hd_sem);
    }
    for (;;) {
        cz_sem_wait(&hd_sem, -1);
        cz_sleep_ms(HPD_DEBOUNCE_MS);
        while (!cz_sem_wait(&hd_sem, 0)) {}    /* collapse bounces */
        bool c = hpd_level();
        cz_mutex_lock(&hd_mx);
        /* Blanked with a picture (the display sleeps): many monitors drop HPD
         * for a moment when the signal goes, or when they go to standby.
         * Acting on it would tear the desktop down, and reading the sink
         * switches the output on, which wakes the monitor again.  Look when the
         * output is wanted again. */
        if (!hd.want_on && hd.connected && hd.shown) {
            hd.missed = true;
            cz_mutex_unlock(&hd_mx);
            CZ_LOGD("hdmi", "HPD %s while the output is off", c ? "on" : "off");
            continue;
        }
        bool check = hd.missed;
        hd.missed = false;
        if (!c && hd.connected && hd.on_us && cz_time_us() - hd.on_us < WAKE_SETTLE_US) {
            cz_mutex_unlock(&hd_mx);
            cz_sleep_ms(WAKE_PULSE_MS);        /* waking up, or really unplugged? */
            cz_mutex_lock(&hd_mx);
            c = hpd_level();
            check = true;
        }
        if (c == hd.connected) {
            bool other = c && check && sink_changed_locked();
            cz_mutex_unlock(&hd_mx);
            if (check)
                CZ_LOGI("hdmi", "output back on: %s", !c ? "no sink" : other ? "another sink" : "same sink");
            if (other)
                notify(true);
            continue;
        }
        hd.connected = c;
        hd.hotplugs++;
        if (hd.method == 1) {
            if (c) {
                /* let the firmware see the sink and pick a mode */
                set_display_power(true);
                cz_sleep_ms(200);
                query_hw();
                if (!hd.active)
                    set_mode();
                hd.powered = true;
            }
            update_power_locked();
        } else if (c) {
            hd.active = true;
        }
        cz_mutex_unlock(&hd_mx);
        CZ_LOGI("hdmi", "sink %s%s%s", c ? "connected" : "disconnected", hd.monitor[0] ? ": " : "",
                c ? hd.monitor : "");
        notify(c);
    }
}

static int hdmi_init(void)
{
    cz_sem_init(&hd_sem, 0);
    hd.want_on = true;
    hd.display_id = HDMI0_DISPLAY;
    int plat = cz_platform();
    if (plat == CZ_PLATFORM_HW) {
        u32 n = 0;
        if (!mbox_tag(TAG_GET_NUM_DISPLAYS, &n, 0, 4)) {
            for (u32 i = 0; i < n && i < 4; i++) {
                u32 id = i;
                if (!mbox_tag(TAG_GET_DISPLAY_ID, &id, 4, 4) && id == HDMI0_DISPLAY)
                    break;
            }
        }
        hd.method = 1;
        cz_gpio_fsel(HPD_GPIO, CZ_GPIO_IN);
        hd.connected = hpd_level();
        query_hw();
        hd.powered = hd.active;
        cz_gpio_irq(HPD_GPIO, CZ_EDGE_BOTH, hpd_irq, NULL);
        CZ_LOGI("hdmi", "%u display(s); HPD %s; %s %dx%d@%d %s", n, hd.connected ? "on" : "off",
                hd.active ? "mode" : "no mode", hd.w, hd.h, hd.hz, hd.monitor);
    } else if (cz_pv_host_features() & CZPV_F_HDMI) {
        hd.method = 2;
        hd.connected = hpd_level();
        pv_hpd_last = CZ_PV_HDR->hdmi_hpd;
        hd.active = true;
        u32 mode = CZ_PV_HDR->hdmi_mode;
        hd.w = mode ? (int)(mode >> 16) : 1920;
        hd.h = mode ? (int)(mode & 0xFFFF) : 1080;
        hd.hz = 60;
        hd.pixel_khz = hd.h >= 1080 ? 148500 : 74250;
        strcpy(hd.monitor, "QEMU");
        cz_pv_add_poller(pv_hpd_poll);
        cz_pv_set_feature(CZPV_F_HDMI);
    } else {
        hd.method = 0;
        return 0;
    }
    hd.inited = true;
    cz_thread_create("hdmi", hdmi_thread, NULL, 8192, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(hdmi_init, CZ_INIT_DRIVER);

/* ======================================================================
 * shell
 * ====================================================================== */
static void pattern(void *px, int w, int h, int pitch, int format)
{
    static const u32 bars[8] = { 0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFF0000, 0x0000FF, 0x000000 };
    for (int y = 0; y < h; y++) {
        u8 *row = (u8 *)px + (size_t)y * pitch;
        for (int x = 0; x < w; x++) {
            u32 c;
            if (y < h * 2 / 3)
                c = bars[x * 8 / w];
            else if (y < h * 5 / 6) {
                u32 v = (u32)(x * 255 / (w - 1));
                c = v * 0x010101u;
            } else
                c = ((x / 8 + y / 8) & 1) ? 0xFFFFFF : 0x202020;
            if (x < 4 || y < 4 || x >= w - 4 || y >= h - 4)
                c = 0xFF0000;
            if (format == CZ_HDMI_RGB565)
                ((u16 *)row)[x] = (u16)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F));
            else
                ((u32 *)row)[x] = c | 0xFF000000u;
        }
    }
}

static void *test_buf;
static u32 *cur;          /* `hdmi cursor` layer */

static int cmd_hdmi(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2) {
        cz_hdmi_info_t i;
        cz_hdmi_info(&i);
        cz_tty_printf(tty, "method %s, display %d, sink %s, output %s\n", i.method, i.display_id,
                      i.connected ? "connected" : "none", i.on ? "on" : "off");
        if (i.active)
            cz_tty_printf(tty, i.pixel_khz ? "mode %dx%d @ %d Hz, pixel clock %u kHz\n"
                                           : "mode %dx%d @ %d Hz, pixel clock unknown\n",
                          i.width, i.height, i.refresh_hz, i.pixel_khz);
        if (i.monitor[0] || i.mm_w)
            cz_tty_printf(tty, "monitor \"%s\", %d x %d mm\n", i.monitor, i.mm_w, i.mm_h);
        cz_tty_printf(tty, "planes set %u, hot-plugs %u, HPD pin %d\n", i.planes_set, i.hotplugs,
                      cz_platform() == CZ_PLATFORM_HW ? (int)cz_gpio_read(HPD_GPIO) : -1);
        return 0;
    }
    if (!strcmp(argv[1], "probe")) {
        u32 n = 0;
        int r = mbox_tag(TAG_GET_NUM_DISPLAYS, &n, 0, 4);
        cz_tty_printf(tty, "num displays: r=%d n=%u\n", r, n);
        for (u32 d = 0; d < n && d < 4; d++) {
            u32 id = d;
            r = mbox_tag(TAG_GET_DISPLAY_ID, &id, 4, 4);
            cz_tty_printf(tty, " [%u] id r=%d %u\n", d, r, id);
        }
        u32 cfg[2] = { 0, 0 };
        r = mbox_tag(TAG_GET_DISPLAY_CFG, cfg, 0, 8);
        cz_tty_printf(tty, "display cfg r=%d max pixel clock %u / %u Hz\n", r, cfg[0], cfg[1]);
        for (int id = 0; id < 8; id++) {
            timings_t t;
            memset(&t, 0, sizeof(t));
            t.display = (u8)id;
            r = mbox_tag(TAG_GET_DISPLAY_TIMING, &t, sizeof(t), sizeof(t));
            if (!r && t.clock_khz)
                cz_tty_printf(tty, "timing[%d]: vic %u %u kHz %ux%u (htot %u vtot %u) %u Hz flags %x\n", id,
                              t.vic, t.clock_khz, t.hdisplay, t.vdisplay, t.htotal, t.vtotal, t.vrefresh, t.flags);
        }
        u32 wh[2] = { 0, 0 };
        r = mbox_tag(TAG_FB_GET_PHYS_WH, wh, 0, 8);
        cz_tty_printf(tty, "fb phys wh r=%d %ux%u\n", r, wh[0], wh[1]);
        u32 vc[2];
        if (!cz_mbox_get_vc_memory(&vc[0], &vc[1]))
            cz_tty_printf(tty, "vc memory 0x%08x + 0x%x\n", vc[0], vc[1]);
        return 0;
    }
    if (!strcmp(argv[1], "regs") && cz_platform() == CZ_PLATFORM_HW) {
        if (!hdmi_domain_on()) {
            cz_tty_printf(tty, "the HDMI power domain is off (or unknown): registers not read\n");
            return 1;
        }
        uintptr_t hvs = CZ_PERIPH_BASE + 0x400000;
        static const struct { const char *n; u32 off; } r[] = {
            { "DISPCTRL", 0x00 }, { "DISPSTAT", 0x04 }, { "DISPID", 0x08 }, { "DISPECTRL", 0x0c },
            { "DISPPROF", 0x10 }, { "DISPDITHER", 0x14 }, { "DISPEOLN", 0x18 },
            { "DISPLIST0", 0x20 }, { "DISPLIST1", 0x24 }, { "DISPLIST2", 0x28 }, { "DISPLSTAT", 0x2c },
            { "DISPLACT0", 0x30 }, { "DISPLACT1", 0x34 }, { "DISPLACT2", 0x38 },
            { "DISPCTRL0", 0x40 }, { "DISPBKGND0", 0x44 }, { "DISPSTAT0", 0x48 }, { "DISPBASE0", 0x4c },
            { "DISPCTRL1", 0x50 }, { "DISPBKGND1", 0x54 }, { "DISPSTAT1", 0x58 }, { "DISPBASE1", 0x5c },
            { "DISPCTRL2", 0x60 }, { "DISPBKGND2", 0x64 }, { "DISPSTAT2", 0x68 }, { "DISPBASE2", 0x6c },
        };
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(r); i++)
            cz_tty_printf(tty, "%-11s %08x%s", r[i].n, mmio_read32(hvs + r[i].off), (i & 3) == 3 ? "\n" : "  ");
        cz_tty_printf(tty, "\n");
        for (int ch = 0; ch < 3; ch++) {
            u32 l = mmio_read32(hvs + 0x20 + ch * 4);
            if (l >= 4096)
                continue;
            cz_tty_printf(tty, "dlist%d @%u:", ch, l);
            for (u32 k = 0; k < 24 && l + k < 4096; k++) {
                u32 w = mmio_read32(hvs + 0x2000 + (l + k) * 4);
                cz_tty_printf(tty, " %08x", w);
                if (w & 0x80000000u)    /* SCALER_CTL0_END */
                    break;
            }
            cz_tty_printf(tty, "\n");
        }
        static const u32 pvs[3] = { 0x206000, 0x207000, 0x807000 };
        for (int p = 0; p < 3; p++) {
            uintptr_t b = CZ_PERIPH_BASE + pvs[p];
            cz_tty_printf(tty, "PV%d c %08x vc %08x hA %08x hB %08x vA %08x vB %08x st %08x\n", p,
                          mmio_read32(b + 0x00), mmio_read32(b + 0x04), mmio_read32(b + 0x0c), mmio_read32(b + 0x10),
                          mmio_read32(b + 0x14), mmio_read32(b + 0x18), mmio_read32(b + 0x28));
        }
        return 0;
    }
    if (!strcmp(argv[1], "edid")) {
        cz_mutex_lock(&hd_mx);
        read_edid();
        cz_mutex_unlock(&hd_mx);
        cz_tty_printf(tty, "%d bytes\n", hd.edid_len);
        for (int i = 0; i < hd.edid_len; i += 16) {
            cz_tty_printf(tty, "%03x:", i);
            for (int k = 0; k < 16; k++)
                cz_tty_printf(tty, " %02x", hd.edid[i + k]);
            cz_tty_printf(tty, "\n");
        }
        return 0;
    }
    if (!strcmp(argv[1], "test")) {
        int w = argc > 2 ? atoi(argv[2]) : hd.w ? hd.w : 1280;
        int h = argc > 3 ? atoi(argv[3]) : hd.h ? hd.h : 720;
        int fmt = argc > 4 && atoi(argv[4]) == 32 ? CZ_HDMI_XRGB8888 : CZ_HDMI_RGB565;
        int dw = argc > 6 ? atoi(argv[5]) : hd.w ? hd.w : w, dh = argc > 6 ? atoi(argv[6]) : hd.h ? hd.h : h;
        if (test_buf) {
            cz_hdmi_set_layer(0, NULL);
            cz_hdmi_free(test_buf);
            test_buf = NULL;
        }
        int pitch = 0;
        test_buf = cz_hdmi_alloc(w, h, fmt, &pitch);
        if (!test_buf) {
            cz_tty_printf(tty, "alloc %dx%d failed\n", w, h);
            return 1;
        }
        pattern(test_buf, w, h, pitch, fmt);
        cz_hdmi_flush(test_buf, pitch, 0, h);
        cz_hdmi_layer_t l = { .pixels = test_buf, .width = w, .height = h, .pitch = pitch, .format = fmt,
                              .dst_w = dw, .dst_h = dh, .layer = 0, .alpha = 255 };
        int r = cz_hdmi_set_layer(0, &l);
        cz_tty_printf(tty, "layer 0: %dx%d pitch %d fmt %d at %p -> %d\n", w, h, pitch, fmt, test_buf, r);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "cursor")) {
        /* ARGB layer test: a 64x64 translucent disc on layer 1 at x y */
        int pitch = 64 * 4;
        if (!cur)
            cur = cz_hdmi_alloc(64, 64, CZ_HDMI_ARGB8888, &pitch);
        if (!cur)
            return 1;
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) {
                int dx = x - 32, dy = y - 32, d2 = dx * dx + dy * dy;
                u32 a = d2 < 30 * 30 ? 0xC0 : d2 < 32 * 32 ? 0xFF : 0;
                u32 c = d2 < 30 * 30 ? 0x3080FF : 0xFFFFFF;
                /* the HVS blends premultiplied: colour channels scaled by alpha */
                u32 r = ((c >> 16) & 0xFF) * a / 255, g = ((c >> 8) & 0xFF) * a / 255, b = (c & 0xFF) * a / 255;
                cur[y * (pitch / 4) + x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        cz_hdmi_flush(cur, pitch, 0, 64);
        cz_hdmi_layer_t l = { .pixels = cur, .width = 64, .height = 64, .pitch = pitch,
                              .format = CZ_HDMI_ARGB8888, .dst_x = argc > 2 ? atoi(argv[2]) : 100,
                              .dst_y = argc > 3 ? atoi(argv[3]) : 100, .layer = 2, .alpha = 255 };
        int r = cz_hdmi_set_layer(1, &l);
        cz_tty_printf(tty, "cursor -> %d\n", r);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "off") || !strcmp(argv[1], "on")) {
        cz_hdmi_set_power(argv[1][1] == 'n');
        return 0;
    }
    if (!strcmp(argv[1], "clear")) {
        cz_hdmi_set_layer(0, NULL);
        if (test_buf)
            cz_hdmi_free(test_buf);
        test_buf = NULL;
        if (cur) {
            cz_hdmi_set_layer(1, NULL);
            cz_hdmi_free(cur);
            cur = NULL;
        }
        return 0;
    }
    if (!strcmp(argv[1], "mode") && hd.method == 1) {
        cz_mutex_lock(&hd_mx);
        int r = hd.connected ? set_mode() : -CZ_ENOTCONN;
        cz_mutex_unlock(&hd_mx);
        cz_tty_printf(tty, "mode from the EDID -> %d (%dx%d@%d)\n", r, hd.w, hd.h, hd.hz);
        return r ? 1 : 0;
    }
    if (!strcmp(argv[1], "power") && argc > 2) {
        cz_mutex_lock(&hd_mx);
        int r = set_display_power(atoi(argv[2]) != 0);
        cz_mutex_unlock(&hd_mx);
        cz_tty_printf(tty, "display power -> %d\n", r);
        return 0;
    }
    cz_tty_printf(tty, "usage: hdmi [probe|edid|mode|test [w h [16|32]]|clear|on|off|power 0|1]\n");
    return 1;
}
CZ_SHELL_CMD(hdmi, "hdmi [probe|edid|test|clear|on|off] - HDMI output", cmd_hdmi);
