/* USB HID class driver: keyboards -> cz_keyboard_hid_usage(), mice,
 * trackballs, tablets -> cz_pointer_report().
 *
 * Binds HID interfaces.  probe() reads the report descriptor; usbh_hidparse.c
 * finds a pointer (buttons, X, Y, wheel, AC Pan) and keys (the Keyboard,
 * Keypad and Consumer Control collections: keys, modifiers, media keys, and
 * the lock LEDs' output report).  An interface with neither is left alone (a
 * UPS, a vendor interface, ...).  A boot keyboard or boot mouse whose
 * descriptor makes no sense is switched to the boot protocol (fixed 8-byte /
 * 3-4 byte reports).  SET_IDLE(0): the device reports only when something
 * changes (a keyboard does not resend held keys; drivers/input repeats them).
 *
 * Polling: one interrupt IN transfer stays queued.  Without a transaction
 * translator (QEMU, or a high-speed device) the controller's hardware NAK
 * retry waits for the report at no CPU cost.  Behind the Cardputer's
 * high-speed hub every poll is a split transaction the worker drives
 * (dwc2_host.c): the transfer asks every bInterval ms (at least
 * POLL_MIN_MS) while reports come and slows down to POLL_IDLE_MS after a
 * few seconds of NAKs, so an idle device costs about 1000 / POLL_IDLE_MS
 * polls per second and the first report after a pause arrives within
 * POLL_IDLE_MS.
 *
 * Keys go to drivers/input as HID usages (cz/input_kbd.h: layout, repeat,
 * Caps / Num Lock), which tells back the lock LEDs through a state
 * listener; they are sent to every keyboard with SET_REPORT (asynchronous).
 * Pointer reports go to gui/ui/pointer.c.  Both are weak references: a
 * build without the UI or the input driver still links.
 */
#include <string.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/mem.h>
#include <cz/pointer.h>
#include <cz/input_kbd.h>
#include "usbh_priv.h"

#define TAG "usb-hid"
#define HID_MAX         8
#define REPORT_DESC_MAX 1024u
#define REPORT_MAX      64u
#define POLL_MIN_MS     4u
#define POLL_IDLE_MS    64u
#define ERR_RETRY_MS    100u
#define ERR_MAX         8u
#define LED_MAX         8

#define USB_CLASS_HID      0x03
#define HID_SUBCLASS_BOOT  0x01
#define HID_PROTO_KEYBOARD 0x01
#define HID_PROTO_MOUSE    0x02
#define HID_DT_HID         0x21
#define HID_DT_REPORT      0x22
#define HID_REQ_SET_REPORT   0x09
#define HID_REQ_SET_IDLE     0x0A
#define HID_REQ_SET_PROTOCOL 0x0B
#define HID_REPORT_OUTPUT    2
#define USB_RT_STD_INTF_IN   0x81u

extern void cz_pointer_report(const cz_pointer_report_t *r) __attribute__((weak));
extern void cz_pointer_attach(bool on) __attribute__((weak));
extern __typeof__(cz_keyboard_hid_usage) cz_keyboard_hid_usage __attribute__((weak));
extern __typeof__(cz_keyboard_hid_attach) cz_keyboard_hid_attach __attribute__((weak));
extern __typeof__(cz_keyboard_get_state) cz_keyboard_get_state __attribute__((weak));
extern __typeof__(cz_keyboard_add_state_listener) cz_keyboard_add_state_listener __attribute__((weak));

typedef struct {
    bool used, bound, queued;
    cz_usbh_dev_t *dev;
    u8   intf, ep;
    u16  mps;
    u8   interval;          /* bInterval (ms at full / low speed) */
    bool boot;              /* boot protocol */
    bool ptr, kbd;          /* what the interface has */
    u8   country;           /* bCountryCode of the HID descriptor */
    usbh_hid_ptr_t map;
    usbh_hid_keys_t keys;
    usbh_hid_keystate_t kst;
    cz_usbh_xfer_t x;
    u8   buf[REPORT_MAX];
    u8   errs;
    u32  reports;
    u32  empty, unused;     /* completions with no data / with data nobody used */
    u8   last[16], last_len;/* the last report with data (`hid -v`) */
    cz_timer_t retry;
    /* lock LEDs (SET_REPORT, one at a time) */
    cz_usbh_xfer_t ledx;
    u8   ledbuf[LED_MAX];
    bool led_busy, led_dead;
    u8   led_sent, led_want, led_sending;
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

static void key_cb(u32 usage, bool pressed, void *arg)
{
    (void)arg;
    if (cz_keyboard_hid_usage)
        cz_keyboard_hid_usage(usage, pressed);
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
    bool used = false;
    if (!x->actual)
        d->empty++;
    else {
        d->last_len = (u8)CZ_MIN(x->actual, 255u);
        memcpy(d->last, d->buf, CZ_MIN(x->actual, sizeof(d->last)));
    }
    if (x->actual && d->kbd)
        used = usbh_hid_keys_report(&d->keys, &d->kst, d->buf, (int)x->actual, key_cb, d);
    cz_pointer_report_t r;
    if (x->actual && d->ptr && usbh_hid_decode_pointer(&d->map, d->buf, (int)x->actual, &r)) {
        used = true;
        if (cz_pointer_report)
            cz_pointer_report(&r);
    }
    if (used)
        d->reports++;
    else if (x->actual)
        d->unused++;
    submit(d);
}

/* ---- lock LEDs ------------------------------------------------------------------------ */
static void led_kick(hid_t *d);

static void led_complete(cz_usbh_xfer_t *x)
{
    hid_t *d = x->ctx;
    d->led_busy = false;
    if (!d->bound || x->status == -CZ_ESHUTDOWN)
        return;
    if (x->status) {
        /* a keyboard without lights may stall it: stop asking */
        CZ_LOGD(TAG, "usb %u: SET_REPORT (LEDs) failed (%d)", d->dev->addr, x->status);
        d->led_dead = true;
        return;
    }
    d->led_sent = d->led_sending;
    led_kick(d);
}

/* Send the wanted lights if they changed (any thread but IRQ; never blocks). */
static void led_kick(hid_t *d)
{
    if (!d->bound || !d->kbd || !d->keys.leds || d->led_dead || d->led_busy || d->led_want == d->led_sent)
        return;
    int n = usbh_hid_led_report(&d->keys, d->led_want, d->ledbuf, LED_MAX);
    if (n <= 0)
        return;
    memset(&d->ledx, 0, sizeof(d->ledx));
    d->ledx.dev = d->dev;
    d->ledx.type = CZ_USB_EP_CONTROL;
    d->ledx.setup.bmRequestType = USB_RT_CLASS_INTF_OUT;
    d->ledx.setup.bRequest = HID_REQ_SET_REPORT;
    d->ledx.setup.wValue = (u16)(HID_REPORT_OUTPUT << 8 | (d->keys.uses_ids ? d->keys.led_id : 0));
    d->ledx.setup.wIndex = d->intf;
    d->ledx.setup.wLength = (u16)n;
    d->ledx.buf = d->ledbuf;
    d->ledx.length = (u32)n;
    d->ledx.complete = led_complete;
    d->ledx.ctx = d;
    d->led_sending = d->led_want;
    d->led_busy = true;
    if (cz_usbh_submit(&d->ledx) != 0) {
        d->led_busy = false;
        CZ_LOGD(TAG, "usb %u: cannot queue SET_REPORT (LEDs)", d->dev->addr);
    }
}

/* drivers/input: the external keyboards' lock state changed (kbd thread) */
static void kbd_state_cb(const cz_kbd_state_t *st, void *arg)
{
    (void)arg;
    for (int i = 0; i < HID_MAX; i++) {
        hid_t *d = &hids[i];
        if (!d->used || !d->bound || !d->kbd)
            continue;
        d->led_want = st->ext_leds;
        led_kick(d);
    }
}

/* ---- binding ------------------------------------------------------------------------- */
static bool hid_match(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf)
{
    (void)dev;
    return intf->bInterfaceClass == USB_CLASS_HID;
}

static int hid_probe(cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf, void **priv)
{
    const cz_usb_ep_desc_t *ep = cz_usbh_find_ep(dev, intf, CZ_USB_EP_INTR, true);
    if (!ep)
        return -CZ_ENODEV;
    u16 rlen = 0;
    u8 country = 0;
    const u8 *hd = cz_usbh_next_desc(dev, intf, HID_DT_HID);
    if (hd && hd[0] >= 9) {
        country = hd[4];
        for (int i = 0; i < hd[5] && 6 + 3 * i + 2 < hd[0]; i++)
            if (hd[6 + 3 * i] == HID_DT_REPORT)
                rlen = (u16)(hd[7 + 3 * i] | hd[8 + 3 * i] << 8);
    }
    bool boot_sub = intf->bInterfaceSubClass == HID_SUBCLASS_BOOT;
    bool boot_mouse = boot_sub && intf->bInterfaceProtocol == HID_PROTO_MOUSE;
    bool boot_kbd = boot_sub && intf->bInterfaceProtocol == HID_PROTO_KEYBOARD;
    hid_t *d = NULL;
    for (int i = 0; i < HID_MAX && !d; i++)
        if (!hids[i].used)
            d = &hids[i];
    if (!d)
        return -CZ_ENOSPC;

    int rp = -CZ_ENOENT, rk = -CZ_ENOENT;
    if (rlen) {
        u16 n = (u16)CZ_MIN(rlen, REPORT_DESC_MAX);
        u8 *desc = cz_malloc(n);
        if (!desc)
            return -CZ_ENOMEM;
        int got = cz_usbh_control(dev, USB_RT_STD_INTF_IN, USB_REQ_GET_DESCRIPTOR, HID_DT_REPORT << 8,
                                  intf->bInterfaceNumber, desc, n, 1000);
        if (got > 0) {
            rp = usbh_hid_parse_pointer(desc, got, &d->map);
            rk = usbh_hid_parse_keys(desc, got, &d->keys);
        } else {
            rp = rk = got;
        }
        cz_free(desc);
    }
    d->boot = false;
    d->ptr = rp == 0;
    d->kbd = rk == 0;
    if (!d->ptr && !d->kbd) {
        if (!boot_kbd && !boot_mouse) {
            CZ_LOGD(TAG, "usb %u if %u: no pointer or keys in the report descriptor (%d / %d)", dev->addr,
                    intf->bInterfaceNumber, rp, rk);
            return -CZ_ENODEV;
        }
        /* a boot device: the fixed boot layout */
        cz_usbh_control(dev, USB_RT_CLASS_INTF_OUT, HID_REQ_SET_PROTOCOL, 0, intf->bInterfaceNumber, NULL, 0, 500);
        if (boot_kbd) {
            usbh_hid_boot_keyboard(&d->keys);
            d->kbd = true;
        } else {
            usbh_hid_boot_mouse(&d->map);
            d->ptr = true;
        }
        d->boot = true;
    }
    /* report on change only (a STALL means "not supported": fine) */
    cz_usbh_control(dev, USB_RT_CLASS_INTF_OUT, HID_REQ_SET_IDLE, 0, intf->bInterfaceNumber, NULL, 0, 500);

    memset(&d->x, 0, sizeof(d->x));
    memset(&d->kst, 0, sizeof(d->kst));
    d->used = d->bound = true;
    d->queued = false;
    d->dev = dev;
    d->intf = intf->bInterfaceNumber;
    d->ep = ep->bEndpointAddress;
    d->mps = (u16)CZ_MIN(ep->wMaxPacketSize & 0x7FFu, REPORT_MAX);
    d->interval = ep->bInterval;
    d->country = country;
    d->errs = 0;
    d->reports = 0;
    d->led_busy = d->led_dead = false;
    d->led_sent = d->led_want = 0xFF;          /* unknown: sent below */
    u32 bits = d->ptr ? CZ_MAX(d->map.report_bits, d->map.max_report_bits) : 0;
    if (d->kbd)
        bits = CZ_MAX(bits, d->keys.max_report_bits);
    bool ids = d->ptr ? d->map.uses_ids : d->keys.uses_ids;
    u32 bytes = (bits + 7u) / 8u + (ids ? 1u : 0u);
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
    if (d->ptr) {
        CZ_LOGI(TAG, "usb %u: %s %s: %s, %s%s%s (%s speed, every %u ms)", dev->addr, dev->manufacturer,
                dev->product, d->map.absolute ? "tablet" : "mouse", d->boot ? "boot protocol" : "report protocol",
                d->map.wheel.valid ? ", wheel" : "", d->map.pan.valid ? ", pan" : "", usbh_speed_name(dev->speed),
                d->x.interval_ms);
        if (cz_pointer_attach)
            cz_pointer_attach(true);
    }
    if (d->kbd) {
        CZ_LOGI(TAG, "usb %u: %s %s: %s, %s%s, country %u (%s speed, every %u ms)", dev->addr, dev->manufacturer,
                dev->product, d->keys.keyboard ? "keyboard" : "media keys",
                d->boot ? "boot protocol" : "report protocol", d->keys.leds ? ", LEDs" : "", country,
                usbh_speed_name(dev->speed), d->x.interval_ms);
        if (cz_keyboard_hid_attach)
            cz_keyboard_hid_attach(true, country);
        /* the lights as they are now (Num Lock is on at start) */
        if (d->keys.leds) {
            cz_kbd_state_t st;
            u8 want = CZ_KBD_EXT_LED_NUM;
            if (cz_keyboard_get_state) {
                cz_keyboard_get_state(&st);
                want = st.ext_leds;
            }
            int n = usbh_hid_led_report(&d->keys, want, d->ledbuf, LED_MAX);
            int r = n > 0 ? cz_usbh_control(dev, USB_RT_CLASS_INTF_OUT, HID_REQ_SET_REPORT,
                                            (u16)(HID_REPORT_OUTPUT << 8 | (d->keys.uses_ids ? d->keys.led_id : 0)),
                                            d->intf, d->ledbuf, (u16)n, 500)
                          : -CZ_EINVAL;
            if (r < 0) {
                CZ_LOGD(TAG, "usb %u: SET_REPORT (LEDs) failed (%d)", dev->addr, r);
                d->led_dead = true;
            } else {
                d->led_sent = want;
            }
            d->led_want = want;
        }
    }
    submit(d);
    return 0;
}

static void hid_disconnect(cz_usbh_dev_t *dev, void *priv)
{
    (void)dev;
    hid_t *d = priv;
    cz_timer_stop(&d->retry);
    d->bound = false;
    if (d->ptr) {
        CZ_LOGI(TAG, "usb %u: pointer removed (%u reports)", d->dev ? d->dev->addr : 0, d->reports);
        if (cz_pointer_attach)
            cz_pointer_attach(false);
    }
    if (d->kbd) {
        CZ_LOGI(TAG, "usb %u: keyboard removed (%u reports)", d->dev ? d->dev->addr : 0, d->reports);
        usbh_hid_keys_release_all(&d->kst, key_cb, d);      /* nothing stays held */
        if (cz_keyboard_hid_attach)
            cz_keyboard_hid_attach(false, 0);
    }
    d->dev = NULL;
    d->used = false;
}

static cz_usbh_driver_t hid_driver = {
    .name = "hid",
    .match = hid_match,
    .probe = hid_probe,
    .disconnect = hid_disconnect,
};

static int hid_init(void)
{
    if (cz_keyboard_add_state_listener)
        cz_keyboard_add_state_listener(kbd_state_cb, NULL);
    return cz_usbh_register_driver(&hid_driver);
}
CZ_INIT(hid_init, CZ_INIT_DRIVER);

/* ---- shell: hid ------------------------------------------------------------------- */
static int cmd_hid(cz_tty_t *t, int argc, char **argv)
{
    bool verbose = argc > 1 && !strcmp(argv[1], "-v");
    int n = 0;
    for (int i = 0; i < HID_MAX; i++) {
        hid_t *d = &hids[i];
        if (!d->used)
            continue;
        n++;
        char what[40] = "";
        if (d->kbd)
            strcat(what, d->keys.keyboard ? "keyboard" : "media keys");
        if (d->kbd && d->ptr)
            strcat(what, " + ");
        if (d->ptr)
            strcat(what, d->map.absolute ? "tablet" : "mouse");
        cz_tty_printf(t, "usb %u if %u ep %02x: %s %s, %s%s, %u ms, %u reports%s%s\n", d->dev->addr, d->intf, d->ep,
                      what, usbh_speed_name(d->dev->speed), d->boot ? "boot" : "report",
                      (d->ptr ? d->map.uses_ids : d->keys.uses_ids) ? " (ids)" : "", d->x.interval_ms, d->reports,
                      d->kbd && d->keys.leds ? (d->led_dead ? ", LEDs failed" : ", LEDs") : "",
                      d->queued ? "" : ", not polling");
        if (verbose) {
            cz_tty_printf(t, "  mps %u, transfer %u bytes, %u empty, %u not used, last %u bytes:", d->x.mps,
                          d->x.length, d->empty, d->unused, d->last_len);
            for (unsigned k = 0; k < CZ_MIN(d->last_len, sizeof(d->last)); k++)
                cz_tty_printf(t, " %02x", d->last[k]);
            cz_tty_printf(t, "\n");
            if (d->ptr) {
                /* where the motion is in the report (after the ID byte): a 16-bit
                 * field carries larger moves per report than an 8-bit one */
                const usbh_hid_field_t *f[4] = { &d->map.x, &d->map.y, &d->map.wheel, &d->map.pan };
                static const char *const nm[4] = { "x", "y", "wheel", "pan" };
                cz_tty_printf(t, "  fields%s:", d->map.uses_ids ? " (after the report ID)" : "");
                for (int k = 0, n = 0; k < 4; k++)
                    if (f[k]->valid)
                        cz_tty_printf(t, "%s %s %u bits at bit %u%s%s", n++ ? ";" : "", nm[k], f[k]->size,
                                      f[k]->bit, f[k]->sign ? ", signed" : "", f[k]->rel ? "" : ", absolute");
                cz_tty_printf(t, "\n");
            }
        }
    }
    if (!n)
        cz_tty_printf(t, "no USB keyboards or pointing devices\n");
    return 0;
}
CZ_SHELL_CMD(hid, "hid [-v] - USB keyboards, mice and tablets", cmd_hid);
