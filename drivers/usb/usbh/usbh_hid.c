/* USB HID class driver: mice, trackballs, tablets -> cz_pointer_report().
 *
 * Binds HID interfaces that are not boot keyboards.  probe() reads the
 * report descriptor (usbh_hidparse.c finds buttons, X, Y, wheel, AC Pan);
 * an interface without a pointer is left alone (a keyboard's media keys, a
 * UPS, ...).  A boot mouse whose descriptor makes no sense is switched to
 * the boot protocol (fixed 3-4 byte reports).  SET_IDLE(0): the device
 * reports only when something changes.
 *
 * Polling: one interrupt IN transfer stays queued.  Without a transaction
 * translator (QEMU, or a high-speed device) the controller's hardware NAK
 * retry waits for the report at no CPU cost.  Behind the Cardputer's
 * high-speed hub every poll is a split transaction the worker drives
 * (dwc2_host.c): the transfer asks every bInterval ms (at least
 * POLL_MIN_MS) while the mouse moves and slows down to POLL_IDLE_MS after
 * a few seconds of NAKs, so an idle mouse costs about 1000 / POLL_IDLE_MS
 * polls per second and the first report after a pause arrives within
 * POLL_IDLE_MS.
 *
 * Reports go to cz_pointer_report() (gui/ui/pointer.c, linked weakly: a
 * build without the UI still links).
 */
#include <string.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/mem.h>
#include <cz/pointer.h>
#include "usbh_priv.h"

#define TAG "usb-hid"
#define HID_MAX         4
#define REPORT_DESC_MAX 1024u
#define REPORT_MAX      64u
#define POLL_MIN_MS     4u
#define POLL_IDLE_MS    64u
#define ERR_RETRY_MS    100u
#define ERR_MAX         8u

#define USB_CLASS_HID      0x03
#define HID_SUBCLASS_BOOT  0x01
#define HID_PROTO_KEYBOARD 0x01
#define HID_PROTO_MOUSE    0x02
#define HID_DT_HID         0x21
#define HID_DT_REPORT      0x22
#define HID_REQ_SET_IDLE     0x0A
#define HID_REQ_SET_PROTOCOL 0x0B
#define USB_RT_STD_INTF_IN   0x81u

extern void cz_pointer_report(const cz_pointer_report_t *r) __attribute__((weak));
extern void cz_pointer_attach(bool on) __attribute__((weak));

typedef struct {
    bool used, bound, queued;
    cz_usbh_dev_t *dev;
    u8   intf, ep;
    u16  mps;
    u8   interval;          /* bInterval (ms at full / low speed) */
    bool boot;              /* boot protocol */
    usbh_hid_ptr_t map;
    cz_usbh_xfer_t x;
    u8   buf[REPORT_MAX];
    u8   errs;
    u32  reports;
    cz_timer_t retry;
} hid_t;

static hid_t hids[HID_MAX];
static cz_usbh_driver_t hid_driver;

static void submit(hid_t *d)
{
    d->queued = cz_usbh_submit(&d->x) == 0;
    if (!d->queued)
        CZ_LOGW(TAG, "usb %u: cannot queue the report transfer", d->dev->addr);
}

static void retry_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    hid_t *d = arg;
    if (d->bound && !d->queued)
        submit(d);
}

static void report_complete(cz_usbh_xfer_t *x)
{
    hid_t *d = x->ctx;
    d->queued = false;
    if (!d->bound || x->status == -CZ_ESHUTDOWN || x->status == -CZ_ECANCELED)
        return;
    if (x->status) {
        /* a stall: clear it once and go on; errors: back off a little */
        if (++d->errs > ERR_MAX) {
            CZ_LOGW(TAG, "usb %u: report endpoint keeps failing (%d), giving up", d->dev->addr, x->status);
            return;
        }
        cz_timer_start(&d->retry, ERR_RETRY_MS, 0, retry_cb, d);
        return;
    }
    d->errs = 0;
    cz_pointer_report_t r;
    if (x->actual && usbh_hid_decode_pointer(&d->map, d->buf, (int)x->actual, &r)) {
        d->reports++;
        if (cz_pointer_report)
            cz_pointer_report(&r);
    }
    submit(d);
}

static bool hid_match(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf)
{
    (void)dev;
    /* boot keyboards are not ours; any other HID interface may hold a pointer */
    return intf->bInterfaceClass == USB_CLASS_HID &&
           !(intf->bInterfaceSubClass == HID_SUBCLASS_BOOT && intf->bInterfaceProtocol == HID_PROTO_KEYBOARD);
}

static int hid_probe(cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf, void **priv)
{
    const cz_usb_ep_desc_t *ep = cz_usbh_find_ep(dev, intf, CZ_USB_EP_INTR, true);
    if (!ep)
        return -CZ_ENODEV;
    u16 rlen = 0;
    const u8 *hd = cz_usbh_next_desc(dev, intf, HID_DT_HID);
    if (hd && hd[0] >= 9) {
        for (int i = 0; i < hd[5] && 6 + 3 * i + 2 < hd[0]; i++)
            if (hd[6 + 3 * i] == HID_DT_REPORT)
                rlen = (u16)(hd[7 + 3 * i] | hd[8 + 3 * i] << 8);
    }
    bool boot_mouse = intf->bInterfaceSubClass == HID_SUBCLASS_BOOT && intf->bInterfaceProtocol == HID_PROTO_MOUSE;
    hid_t *d = NULL;
    for (int i = 0; i < HID_MAX && !d; i++)
        if (!hids[i].used)
            d = &hids[i];
    if (!d)
        return -CZ_ENOSPC;

    int r = -CZ_ENOENT;
    if (rlen) {
        u16 n = (u16)CZ_MIN(rlen, REPORT_DESC_MAX);
        u8 *desc = cz_malloc(n);
        if (!desc)
            return -CZ_ENOMEM;
        int got = cz_usbh_control(dev, USB_RT_STD_INTF_IN, USB_REQ_GET_DESCRIPTOR, HID_DT_REPORT << 8,
                                  intf->bInterfaceNumber, desc, n, 1000);
        r = got > 0 ? usbh_hid_parse_pointer(desc, got, &d->map) : got;
        cz_free(desc);
    }
    d->boot = false;
    if (r < 0) {
        if (!boot_mouse) {
            CZ_LOGD(TAG, "usb %u if %u: no pointer in the report descriptor (%d)", dev->addr,
                    intf->bInterfaceNumber, r);
            return -CZ_ENODEV;
        }
        /* a boot mouse: the fixed boot layout */
        cz_usbh_control(dev, USB_RT_CLASS_INTF_OUT, HID_REQ_SET_PROTOCOL, 0, intf->bInterfaceNumber, NULL, 0, 500);
        usbh_hid_boot_mouse(&d->map);
        d->boot = true;
    }
    /* report on change only (a STALL means "not supported": fine) */
    cz_usbh_control(dev, USB_RT_CLASS_INTF_OUT, HID_REQ_SET_IDLE, 0, intf->bInterfaceNumber, NULL, 0, 500);

    memset(&d->x, 0, sizeof(d->x));
    d->used = d->bound = true;
    d->queued = false;
    d->dev = dev;
    d->intf = intf->bInterfaceNumber;
    d->ep = ep->bEndpointAddress;
    d->mps = (u16)CZ_MIN(ep->wMaxPacketSize & 0x7FFu, REPORT_MAX);
    d->interval = ep->bInterval;
    d->errs = 0;
    d->reports = 0;
    u32 bytes = (CZ_MAX(d->map.report_bits, d->map.max_report_bits) + 7u) / 8u + (d->map.uses_ids ? 1u : 0u);
    d->x.dev = dev;
    d->x.ep = d->ep;
    d->x.type = CZ_USB_EP_INTR;
    d->x.mps = d->mps ? d->mps : 8;
    d->x.buf = d->buf;
    /* room for the largest input report: one packet, or whole packets when a
     * report is larger (a shorter report ends with a short packet) */
    d->x.length = CZ_MIN(CZ_MAX(bytes + d->x.mps - 1u, d->x.mps) / d->x.mps * d->x.mps, REPORT_MAX);
    d->x.complete = report_complete;
    d->x.ctx = d;
    /* bInterval: ms at full / low speed, 2^(n-1) microframes at high speed */
    u32 iv = dev->speed == CZ_USB_SPEED_HIGH ? (1u << CZ_MIN(CZ_MAX(d->interval, 1u) - 1u, 15u)) / 8u
                                             : d->interval;
    d->x.interval_ms = (u16)CZ_CLAMP(iv, POLL_MIN_MS, POLL_IDLE_MS);
    d->x.interval_max_ms = POLL_IDLE_MS;
    *priv = d;
    CZ_LOGI(TAG, "usb %u: %s %s: %s, %s%s%s (%s speed, every %u ms)", dev->addr, dev->manufacturer,
            dev->product, d->map.absolute ? "tablet" : "mouse", d->boot ? "boot protocol" : "report protocol",
            d->map.wheel.valid ? ", wheel" : "", d->map.pan.valid ? ", pan" : "", usbh_speed_name(dev->speed),
            d->x.interval_ms);
    if (cz_pointer_attach)
        cz_pointer_attach(true);
    submit(d);
    return 0;
}

static void hid_disconnect(cz_usbh_dev_t *dev, void *priv)
{
    (void)dev;
    hid_t *d = priv;
    cz_timer_stop(&d->retry);
    d->bound = false;
    CZ_LOGI(TAG, "usb %u: pointer removed (%u reports)", d->dev ? d->dev->addr : 0, d->reports);
    if (cz_pointer_attach)
        cz_pointer_attach(false);
    d->dev = NULL;
    d->used = false;
}

static cz_usbh_driver_t hid_driver = {
    .name = "hid-pointer",
    .match = hid_match,
    .probe = hid_probe,
    .disconnect = hid_disconnect,
};

static int hid_init(void)
{
    return cz_usbh_register_driver(&hid_driver);
}
CZ_INIT(hid_init, CZ_INIT_DRIVER);

/* ---- shell: hid ------------------------------------------------------------------- */
static int cmd_hid(cz_tty_t *t, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int n = 0;
    for (int i = 0; i < HID_MAX; i++) {
        hid_t *d = &hids[i];
        if (!d->used)
            continue;
        n++;
        cz_tty_printf(t, "usb %u if %u ep %02x: %s %s, %s%s, %u ms, %u reports%s\n", d->dev->addr, d->intf, d->ep,
                      d->map.absolute ? "tablet" : "mouse", usbh_speed_name(d->dev->speed),
                      d->boot ? "boot" : "report", d->map.uses_ids ? " (ids)" : "", d->x.interval_ms, d->reports,
                      d->queued ? "" : ", not polling");
    }
    if (!n)
        cz_tty_printf(t, "no USB pointing devices\n");
    return 0;
}
CZ_SHELL_CMD(hid, "hid - USB mice and tablets", cmd_hid);
