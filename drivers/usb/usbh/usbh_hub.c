/* USB hub class driver (USB 2.0 chapter 11): port power, connect / disconnect,
 * port reset, child enumeration.  The status change endpoint (interrupt IN)
 * stays queued: the controller polls it without CPU wakeups and completes it
 * only when a port changes.  The changes are handled on the enumeration
 * thread, which then queues the endpoint again. */
#include <string.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include "usbh_priv.h"

#define TAG USBH_TAG

/* port features / status bits */
#define PORT_RESET          4
#define PORT_POWER          8
#define C_PORT_CONNECTION   16
#define C_PORT_ENABLE       17
#define C_PORT_SUSPEND      18
#define C_PORT_OVER_CURRENT 19
#define C_PORT_RESET        20
#define PS_CONNECTION       (1u << 0)
#define PS_ENABLE           (1u << 1)
#define PS_OVER_CURRENT     (1u << 3)
#define PC_CONNECTION       (1u << 0)
#define PC_ENABLE           (1u << 1)
#define PC_SUSPEND          (1u << 2)
#define PC_OVER_CURRENT     (1u << 3)
#define PC_RESET            (1u << 4)
#define MAX_PORTS           15
#define MAX_ERRORS          8

typedef struct {
    cz_usbh_dev_t *dev;
    u8   nports;
    u16  chars;
    u16  pwr_ms;
    cz_usbh_xfer_t sx;              /* status change endpoint                  */
    u8   sbuf[8];
    volatile u32 pending;           /* bit n = port n changed (bit 0 = hub)    */
    bool sx_queued;
    u32  errors;
} hub_t;

static bool hub_match(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf)
{
    (void)dev;
    return intf->bInterfaceClass == USB_CLASS_HUB;
}

static int port_status(cz_usbh_dev_t *dev, u8 port, u16 *st, u16 *ch)
{
    u8 b[4];
    int r = cz_usbh_control(dev, USB_RT_CLASS_PORT_IN, USB_REQ_GET_STATUS, 0, port, b, 4, 0);
    if (r < 4)
        return r < 0 ? r : -CZ_EIO;
    *st = (u16)(b[0] | b[1] << 8);
    *ch = (u16)(b[2] | b[3] << 8);
    return 0;
}

static int port_feature(cz_usbh_dev_t *dev, u8 port, u16 feature, bool set)
{
    int r = cz_usbh_control(dev, USB_RT_CLASS_PORT_OUT, set ? USB_REQ_SET_FEATURE : USB_REQ_CLEAR_FEATURE,
                            feature, port, NULL, 0, 0);
    return r < 0 ? r : 0;
}

static void status_complete(cz_usbh_xfer_t *x)
{
    hub_t *hub = x->ctx;
    hub->sx_queued = false;
    if (x->status == -CZ_ESHUTDOWN || x->status == -CZ_ECANCELED)
        return;                                 /* unplugged / host stopped */
    if (x->status == 0) {
        u32 bits = 0;
        for (u32 i = 0; i < x->actual && i < 4; i++)
            bits |= (u32)hub->sbuf[i] << (8 * i);
        hub->pending |= bits;
        hub->errors = 0;
    } else {
        hub->errors++;
    }
    usbh_post(USBH_EV_HUB, hub->dev);           /* handled on the thread */
}

static void queue_status(hub_t *hub)
{
    if (hub->sx_queued || hub->dev->gone || hub->errors >= MAX_ERRORS)
        return;
    if (cz_usbh_submit(&hub->sx) == 0)
        hub->sx_queued = true;
}

/* Reset port `p` and enumerate what is on it. */
static void port_attach(hub_t *hub, u8 p)
{
    cz_usbh_dev_t *dev = hub->dev;
    u16 st = 0, ch = 0;
    cz_sleep_ms(100);                           /* connect debounce */
    if (port_status(dev, p, &st, &ch) || !(st & PS_CONNECTION))
        return;
    if (port_feature(dev, p, PORT_RESET, true))
        return;
    for (int i = 0; i < 50; i++) {              /* reset takes 10-20 ms */
        cz_sleep_ms(10);
        if (port_status(dev, p, &st, &ch))
            return;
        if (ch & PC_RESET)
            break;
    }
    port_feature(dev, p, C_PORT_RESET, false);
    if (!(st & PS_ENABLE) || !(st & PS_CONNECTION)) {
        CZ_LOGW(TAG, "usb %u port %u: not enabled after reset (status %04x)", dev->addr, p, st);
        return;
    }
    cz_sleep_ms(10);                            /* reset recovery */
    usbh_enumerate(dev, p, usbh_hub_port_speed(st));
}

static void port_change(hub_t *hub, u8 p)
{
    cz_usbh_dev_t *dev = hub->dev;
    u16 st, ch;
    if (port_status(dev, p, &st, &ch))
        return;
    if (ch & PC_CONNECTION)
        port_feature(dev, p, C_PORT_CONNECTION, false);
    if (ch & PC_ENABLE)
        port_feature(dev, p, C_PORT_ENABLE, false);
    if (ch & PC_SUSPEND)
        port_feature(dev, p, C_PORT_SUSPEND, false);
    if (ch & PC_RESET)
        port_feature(dev, p, C_PORT_RESET, false);
    if (ch & PC_OVER_CURRENT) {
        port_feature(dev, p, C_PORT_OVER_CURRENT, false);
        CZ_LOGW(TAG, "usb %u port %u: over-current %s", dev->addr, p,
                (st & PS_OVER_CURRENT) ? "on" : "gone");
    }
    cz_usbh_dev_t *child = usbh_child(dev, p);
    if (child && (!(st & PS_CONNECTION) || (ch & PC_CONNECTION))) {
        usbh_remove(child);
        child = NULL;
    }
    if ((st & PS_CONNECTION) && !child)
        port_attach(hub, p);
}

void usbh_hub_event(cz_usbh_dev_t *dev)
{
    hub_t *hub = NULL;
    for (int i = 0; i < CZ_USBH_MAX_INTF && !hub; i++)
        if (dev->bound[i].drv == &usbh_hub_driver)
            hub = dev->bound[i].priv;
    if (!hub)
        return;
    u32 bits = hub->pending;
    hub->pending = 0;
    for (u8 p = 1; p <= hub->nports && !dev->gone; p++)
        if (bits & (1u << p))
            port_change(hub, p);
    if (dev->gone)
        return;
    if (hub->errors >= MAX_ERRORS && !hub->sx_queued) {
        CZ_LOGW(TAG, "usb %u: hub status endpoint keeps failing (%d): ports no longer watched",
                dev->addr, hub->sx.status);
        return;
    }
    if (hub->sx.status == -CZ_EPIPE)
        cz_usbh_clear_halt(dev, hub->sx.ep);
    queue_status(hub);
}

static int hub_probe(cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf, void **priv)
{
    const cz_usb_ep_desc_t *ep = cz_usbh_find_ep(dev, intf, CZ_USB_EP_INTR, true);
    if (!ep)
        return -CZ_ENODEV;
    if (dev->depth >= 5) {
        CZ_LOGW(TAG, "usb %u: hub nested too deep", dev->addr);
        return -CZ_ENODEV;
    }
    u8 d[16];
    int r = cz_usbh_control(dev, USB_RT_CLASS_DEV_IN, USB_REQ_GET_DESCRIPTOR, CZ_USB_DT_HUB << 8, 0, d,
                            sizeof(d), 0);
    if (r < 7 || d[1] != CZ_USB_DT_HUB)
        return r < 0 ? r : -CZ_EIO;
    hub_t *hub = cz_calloc(1, sizeof(*hub));
    if (!hub)
        return -CZ_ENOMEM;
    hub->dev = dev;
    hub->nports = (u8)CZ_MIN(d[2], (u8)MAX_PORTS);
    hub->chars = (u16)(d[3] | d[4] << 8);
    hub->pwr_ms = (u16)CZ_MAX(d[5] * 2u, 20u);
    hub->sx.dev = dev;
    hub->sx.ep = ep->bEndpointAddress;
    hub->sx.type = CZ_USB_EP_INTR;
    hub->sx.mps = ep->wMaxPacketSize & 0x7FFu;
    hub->sx.buf = hub->sbuf;
    hub->sx.length = CZ_MIN((u32)sizeof(hub->sbuf), (u32)(hub->nports + 8u) / 8u);
    hub->sx.complete = status_complete;
    hub->sx.ctx = hub;
    CZ_LOGI(TAG, "usb %u: hub, %u ports%s", dev->addr, hub->nports,
            dev->desc.bDeviceProtocol == 2 ? " (multi TT)" : "");
    for (u8 p = 1; p <= hub->nports; p++)
        port_feature(dev, p, PORT_POWER, true);
    cz_sleep_ms(hub->pwr_ms);
    *priv = hub;
    /* look at every port once (devices that were there before power-on),
     * then let the status endpoint report changes */
    hub->pending = ((1u << hub->nports) - 1u) << 1;
    usbh_post(USBH_EV_HUB, dev);
    return 0;
}

static void hub_disconnect(cz_usbh_dev_t *dev, void *priv)
{
    (void)dev;
    cz_free(priv);                              /* children went first (usbh_remove) */
}

cz_usbh_driver_t usbh_hub_driver = {
    .name = "hub",
    .match = hub_match,
    .probe = hub_probe,
    .disconnect = hub_disconnect,
};
