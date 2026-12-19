/* USB gadget core: device / configuration / string / qualifier descriptors and
 * the chapter 9 standard requests on ep0, for a device with one function
 * (usbg_func_t: by default one interface with a bulk IN and a bulk OUT
 * endpoint; CDC ACM adds a second interface and an interrupt IN endpoint).
 *
 * Device: VID 0x1209 PID 0x0001 (pid.codes test PID), bcdUSB 2.00, one
 * configuration, self-powered, no remote wakeup.  High-speed capable: device
 * qualifier and other-speed configuration are served at both speeds.
 * Runs in the UDC driver's worker thread (gadget ops callbacks).           */
#include <cz/kernel.h>
#include <cz/usb_udc.h>
#include <string.h>
#include "usb_priv.h"

void (*usbg_port_hook)(bool taken);

extern const char cz_version_string[];

#define EP0_BUF 256

static struct {
    const usbg_func_t *f;
    char serial[40];
    int  speed;
    u8   config;               /* bConfigurationValue, 0 = not configured */
    bool eps_on;
    cz_usb_req_t ep0req[2];
    u8   ep0buf[2][EP0_BUF] __attribute__((aligned(64)));
    bool ep0busy[2];
} g;

/* ------------------------------------------------------------ descriptors */
static u16 bcd_device(void)
{
    /* "CardputerOS 1.2 (...)" -> 0x0120: major in the high byte, minor BCD */
    const char *s = cz_version_string;
    while (*s && (*s < '0' || *s > '9'))
        s++;
    unsigned maj = 0, min = 0;
    while (*s >= '0' && *s <= '9')
        maj = maj * 10 + (unsigned)(*s++ - '0');
    if (*s == '.')
        s++;
    int digits = 0;
    while (*s >= '0' && *s <= '9' && digits < 2) {
        min = min * 16 + (unsigned)(*s++ - '0');
        digits++;
    }
    if (digits == 1)
        min <<= 4;
    return (u16)(((maj % 100 / 10) << 12) | ((maj % 10) << 8) | (min & 0xFF));
}

static void put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

static const usbg_func_t *func(void) { return g.f ? g.f : &usb_msc_func; }
static u8 n_ifaces(void) { return func()->n_ifaces ? func()->n_ifaces : 1; }

static int config_desc(u8 *b, int max, u8 type, int eps_speed)
{
    const usbg_func_t *f = func();
    u16 mps = eps_speed == CZ_USB_SPEED_HIGH ? 512 : 64;
    int total = 9 + 9 + 7 + 7;
    u8 *p = b;
    if (f->ifdesc) {
        int n = f->ifdesc(b + 9, max - 9, eps_speed);
        if (n < 0)
            return -1;
        total = 9 + n;
    }
    /* configuration */
    *p++ = 9; *p++ = type; put16(p, (u16)total); p += 2;
    *p++ = n_ifaces();              /* bNumInterfaces        */
    *p++ = 1;                       /* bConfigurationValue   */
    *p++ = 0;                       /* iConfiguration        */
    *p++ = 0xC0;                    /* self-powered, no remote wakeup */
    *p++ = USBG_MAX_POWER_MA / 2;   /* bMaxPower (2 mA units) */
    if (f->ifdesc)
        return total;
    /* interface 0 */
    *p++ = 9; *p++ = USB_DT_INTERFACE;
    *p++ = 0; *p++ = 0; *p++ = 2;   /* number, alt setting, endpoints */
    *p++ = f->cls; *p++ = f->subcls; *p++ = f->proto;
    *p++ = 0;                       /* iInterface            */
    /* bulk IN, bulk OUT */
    *p++ = 7; *p++ = USB_DT_ENDPOINT; *p++ = USBG_EP_IN; *p++ = CZ_USB_EP_BULK;
    put16(p, mps); p += 2; *p++ = 0;
    *p++ = 7; *p++ = USB_DT_ENDPOINT; *p++ = USBG_EP_OUT; *p++ = CZ_USB_EP_BULK;
    put16(p, mps); p += 2; *p++ = 0;
    return total;
}

static int string_desc(u8 *b, int max, const char *s)
{
    int n = 2;
    while (*s && n + 2 <= max && n + 2 <= 254) {
        b[n++] = (u8)*s++;          /* ASCII -> UTF-16LE */
        b[n++] = 0;
    }
    b[0] = (u8)n;
    b[1] = USB_DT_STRING;
    return n;
}

int usbg_descriptor(u8 type, u8 index, int speed, u8 *b, int max)
{
    if (max < 64)
        return -1;
    switch (type) {
    case USB_DT_DEVICE:
        if (index)
            return -1;
        b[0] = 18; b[1] = USB_DT_DEVICE;
        put16(b + 2, 0x0200);                     /* bcdUSB 2.00            */
        b[4] = func()->dev_cls;                   /* 0 = class per interface */
        b[5] = func()->dev_subcls;
        b[6] = func()->dev_proto;
        b[7] = USBG_EP0_MPS;
        put16(b + 8, USBG_VID);
        put16(b + 10, USBG_PID);
        put16(b + 12, bcd_device());
        b[14] = 1; b[15] = 2; b[16] = 3;          /* string indexes         */
        b[17] = 1;                                /* bNumConfigurations     */
        return 18;
    case USB_DT_DEVICE_QUALIFIER:
        if (index)
            return -1;
        b[0] = 10; b[1] = USB_DT_DEVICE_QUALIFIER;
        put16(b + 2, 0x0200);
        b[4] = func()->dev_cls; b[5] = func()->dev_subcls; b[6] = func()->dev_proto;
        b[7] = USBG_EP0_MPS;
        b[8] = 1; b[9] = 0;
        return 10;
    case USB_DT_CONFIG:
        if (index)
            return -1;
        return config_desc(b, max, USB_DT_CONFIG, speed);
    case USB_DT_OTHER_SPEED_CONFIG:
        if (index)
            return -1;
        return config_desc(b, max, USB_DT_OTHER_SPEED_CONFIG,
                           speed == CZ_USB_SPEED_HIGH ? CZ_USB_SPEED_FULL : CZ_USB_SPEED_HIGH);
    case USB_DT_STRING:
        switch (index) {
        case 0:
            b[0] = 4; b[1] = USB_DT_STRING; put16(b + 2, 0x0409);   /* en-US */
            return 4;
        case 1: return string_desc(b, max, USBG_MANUFACTURER);
        case 2: return string_desc(b, max, USBG_PRODUCT);
        case 3: return string_desc(b, max, g.serial[0] ? g.serial : "000000000001");
        default: return -1;
        }
    default:
        return -1;
    }
}

/* ------------------------------------------------------------------ ep0 */
static void ep0_complete(cz_usb_req_t *r)
{
    g.ep0busy[(int)(uintptr_t)r->ctx] = false;
}

int usbg_ep0_reply(const void *data, u32 len, u16 wLength)
{
    int i = g.ep0busy[0] ? 1 : 0;
    if (g.ep0busy[i]) {
        CZ_LOGW("usb", "ep0: both requests busy");
        return -CZ_EBUSY;
    }
    if (len > wLength)
        len = wLength;
    if (len > EP0_BUF)
        len = EP0_BUF;
    cz_usb_req_t *r = &g.ep0req[i];
    memset(r, 0, sizeof(*r));
    if (data != g.ep0buf[i])
        memmove(g.ep0buf[i], data, len);
    r->buf = g.ep0buf[i];
    r->length = len;
    r->zero = false;           /* the UDC ends a short data stage itself */
    r->complete = ep0_complete;
    r->ctx = (void *)(uintptr_t)i;
    g.ep0busy[i] = true;
    int e = cz_udc_ep_queue(0x00, r);
    if (e)
        g.ep0busy[i] = false;
    return e;
}

static bool our_ep(u8 ep)
{
    return ep == USBG_EP_IN || ep == USBG_EP_OUT || (g.f->intr_ep && ep == g.f->intr_ep);
}

static void eps_disable_all(void)
{
    cz_udc_ep_disable(USBG_EP_IN);
    cz_udc_ep_disable(USBG_EP_OUT);
    if (g.f->intr_ep)
        cz_udc_ep_disable(g.f->intr_ep);
}

static void eps_off(bool host_released)
{
    if (g.eps_on) {
        eps_disable_all();
        g.eps_on = false;
    }
    g.f->disable(host_released);
}

static int eps_on(void)
{
    u16 mps = g.speed == CZ_USB_SPEED_HIGH ? 512 : 64;
    int r = cz_udc_ep_enable(USBG_EP_IN, CZ_USB_EP_BULK, mps);
    if (r == 0)
        r = cz_udc_ep_enable(USBG_EP_OUT, CZ_USB_EP_BULK, mps);
    if (r == 0 && g.f->intr_ep)
        r = cz_udc_ep_enable(g.f->intr_ep, CZ_USB_EP_INTR, g.f->intr_mps ? g.f->intr_mps : 16);
    if (r) {
        CZ_LOGE("usb", "endpoint enable failed: %d", r);
        eps_disable_all();
        return r;
    }
    g.eps_on = true;
    g.f->enable(g.speed, mps);
    return 0;
}

static int std_request(const cz_usb_setup_t *s)
{
    u8 recip = s->bmRequestType & USB_RECIP_MASK;
    bool in = (s->bmRequestType & USB_DIR_IN) != 0;
    u8 *b = g.ep0buf[g.ep0busy[0] ? 1 : 0];

    switch (s->bRequest) {
    case USB_REQ_GET_STATUS:
        if (!in || s->wValue || s->wLength != 2)
            return -1;
        b[0] = b[1] = 0;
        if (recip == USB_RECIP_DEVICE) {
            b[0] = 0x01;                              /* self-powered */
        } else if (recip == USB_RECIP_INTERFACE) {
            if (!g.config || s->wIndex >= n_ifaces())
                return -1;
        } else if (recip == USB_RECIP_ENDPOINT) {
            u8 ep = (u8)s->wIndex;
            if (ep & 0x7F) {
                if (!g.config || !our_ep(ep))
                    return -1;
                b[0] = cz_udc_ep_is_halted(ep) ? 1 : 0;
            }
        } else {
            return -1;
        }
        return usbg_ep0_reply(b, 2, s->wLength);

    case USB_REQ_CLEAR_FEATURE:
    case USB_REQ_SET_FEATURE:
        if (in || s->wLength)
            return -1;
        if (recip == USB_RECIP_ENDPOINT && s->wValue == USB_FEAT_ENDPOINT_HALT) {
            u8 ep = (u8)s->wIndex;
            if (!(ep & 0x7F))
                return s->bRequest == USB_REQ_CLEAR_FEATURE ? 0 : -1;
            if (!g.config || !our_ep(ep))
                return -1;
            if (s->bRequest == USB_REQ_SET_FEATURE)
                return cz_udc_ep_set_halt(ep, true) == 0 ? 0 : -1;
            /* clear: also resets the data toggle; ignored (but ACKed) while the
             * function is wedged - Bulk-Only needs a Reset Recovery first */
            if (g.f->may_clear_halt(ep))
                cz_udc_ep_set_halt(ep, false);
            return 0;
        }
        return -1;             /* no remote wakeup, no test modes */

    case USB_REQ_GET_DESCRIPTOR: {
        if (!in || recip != USB_RECIP_DEVICE)
            return -1;
        int n = usbg_descriptor((u8)(s->wValue >> 8), (u8)s->wValue, g.speed, b, EP0_BUF);
        if (n < 0)
            return -1;
        return usbg_ep0_reply(b, (u32)n, s->wLength);
    }

    case USB_REQ_GET_CONFIGURATION:
        if (!in || recip != USB_RECIP_DEVICE || s->wLength != 1)
            return -1;
        b[0] = g.config;
        return usbg_ep0_reply(b, 1, s->wLength);

    case USB_REQ_SET_CONFIGURATION:
        if (in || recip != USB_RECIP_DEVICE || s->wLength || s->wValue > 1)
            return -1;
        if (g.config) {
            g.config = 0;
            eps_off(s->wValue == 0);
            cz_udc_set_configured(false);
        }
        if (s->wValue == 1) {
            if (eps_on())
                return -1;
            g.config = 1;
            cz_udc_set_configured(true);
        }
        return 0;

    case USB_REQ_GET_INTERFACE:
        if (!in || recip != USB_RECIP_INTERFACE || s->wIndex >= n_ifaces() || s->wLength != 1 || !g.config)
            return -1;
        b[0] = 0;
        return usbg_ep0_reply(b, 1, s->wLength);

    case USB_REQ_SET_INTERFACE:
        if (in || recip != USB_RECIP_INTERFACE || s->wIndex >= n_ifaces() || s->wValue != 0 || s->wLength ||
            !g.config)
            return -1;
        /* alt 0 again: endpoints back to their initial state (halt and toggle
         * cleared) and the function restarts */
        eps_off(false);
        return eps_on() ? -1 : 0;

    default:                   /* SET_DESCRIPTOR, SYNCH_FRAME, ... */
        return -1;
    }
}

/* ------------------------------------------------------ UDC callbacks */
static void unconfigure(void)
{
    if (g.config) {
        g.config = 0;
        g.eps_on = false;      /* the UDC disabled them */
        g.f->disable(false);
        cz_udc_set_configured(false);
    }
}

static void on_reset(void *ctx, int speed)
{
    (void)ctx;
    unconfigure();
    g.speed = speed;
    g.f->event(USBG_EV_RESET, speed);
}

static void on_disconnect(void *ctx)
{
    (void)ctx;
    unconfigure();
    g.f->event(USBG_EV_DISCONNECT, g.speed);
}

static void on_suspend(void *ctx) { (void)ctx; g.f->event(USBG_EV_SUSPEND, g.speed); }
static void on_resume(void *ctx) { (void)ctx; g.f->event(USBG_EV_RESUME, g.speed); }

static int on_setup(void *ctx, const cz_usb_setup_t *s)
{
    (void)ctx;
    switch (s->bmRequestType & USB_TYPE_MASK) {
    case USB_TYPE_STANDARD:
        return std_request(s);
    case USB_TYPE_CLASS:
        if ((s->bmRequestType & USB_RECIP_MASK) == USB_RECIP_INTERFACE && (s->wIndex & 0xFF) < n_ifaces() &&
            g.config)
            return g.f->setup(s);
        return -1;
    default:
        return -1;
    }
}

static const cz_usb_gadget_ops_t gadget_ops = {
    .reset = on_reset,
    .disconnect = on_disconnect,
    .suspend = on_suspend,
    .resume = on_resume,
    .setup = on_setup,
};

int usbg_start(const usbg_func_t *f, const char *serial)
{
    memset(&g, 0, sizeof(g));
    g.f = f;
    g.speed = CZ_USB_SPEED_HIGH;
    size_t n = 0;
    for (; serial && serial[n] && n < sizeof(g.serial) - 1; n++)
        g.serial[n] = serial[n];
    g.serial[n] = 0;
    return cz_udc_start(&gadget_ops, NULL);
}

void usbg_stop(void)
{
    cz_udc_stop();             /* completes every request, callbacks done */
    g.config = 0;
    g.eps_on = false;
}
