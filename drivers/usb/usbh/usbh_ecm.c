/* CDC ECM (Ethernet Control Model) class driver -> cz_netdev "ethN".
 *
 * The Cardputer Zero's wired LAN is a CoreChips SR9900A (0fe6:9900) on port 1
 * of the internal hub.  It has two configurations: 1 = vendor protocol
 * (RTL8152 compatible), 2 = standard CDC ECM; the stack picks 2 because this
 * driver matches it.  QEMU's usb-net offers CDC ECM too, which is what the
 * emulator tests use.  Any other ECM adapter on the USB-A port works the
 * same way.
 *
 * Data path: one Ethernet frame (no FCS) per bulk transfer.  Two RX transfers
 * stay queued (the controller runs one per endpoint at a time; the second one
 * starts without waiting for the completion callback).  TX copies the frame
 * into one of 8 buffers and queues it; a frame of a multiple of wMaxPacketSize
 * gets a ZLP.  With all 8 in flight, TX waits (up to TX_WAIT_MS) for one: it
 * runs in the net thread, which may block (net_core), and a dropped frame
 * costs TCP a retransmission - dropping made sending 20x slower on the device.  Link state comes from NETWORK_CONNECTION notifications on the
 * interrupt endpoint (no notification within 1 s: assume link up).
 *
 * The controller runs the interrupt endpoint like a bulk one (its NAK retry,
 * no bInterval, see dwc2_host.c).  A device that NAKs until something
 * changes (QEMU's usb-net does not, nor the SR9900A) costs nothing; one that
 * answers every poll with the current state would complete it in a tight
 * loop.  So: every valid notification is applied, and after NOTIFY_EAGER
 * answers in a row that came at once (< NOTIFY_FAST_US) the next poll waits
 * 50 ms, doubling up to NOTIFY_SLOW_MS - such a device is asked for its
 * link state once a second.  An answer that took its time resets this.
 * (The SR9900A says "link down" for the first seconds while the PHY
 * negotiates, then "link up": repeats are normal, not an error.) */
#include <string.h>
#include <stdio.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include "usbh_priv.h"

#define TAG "usb-eth"
#define ECM_RX_XFERS   2
#define ECM_RX_SIZE    2048u        /* a multiple of 512, >= 1514              */
#define ECM_TX_XFERS   8
#define ECM_TX_SIZE    1536u
#define ECM_SLOTS      4
#define LINK_GUESS_MS  1000u
#define RETRY_MS       100u
#define TX_WAIT_MS     50              /* all TX buffers in flight: wait this long */
#define NOTIFY_FAST_US 20000u       /* answered within this: the device did not wait */
#define NOTIFY_EAGER   4            /* such answers in a row before slowing down */
#define NOTIFY_FIRST_MS 50u
#define NOTIFY_SLOW_MS 1000u        /* poll interval for a device that always answers */
#define NOTIFY_LOG_MAX 16           /* distinct notifications logged per adapter */

#define CDC_SUBTYPE_UNION     0x06
#define CDC_SUBTYPE_ETHERNET  0x0F
#define CDC_SET_ETH_PACKET_FILTER 0x43
#define CDC_FILTER_ALL_MULTICAST 0x02
#define CDC_FILTER_DIRECTED      0x04
#define CDC_FILTER_BROADCAST     0x08
#define CDC_NOTIFY_NETWORK_CONNECTION 0x00
#define CDC_NOTIFY_SPEED_CHANGE       0x2A

typedef struct ecm {
    cz_netdev_t nd;
    char name[8];
    bool registered, bound, link, link_known;
    cz_usbh_dev_t *dev;
    u8   ctrl_if, data_if, data_alt;
    u8   ep_in, ep_out, ep_int;
    u16  mps_in, mps_out, mps_int;
    u16  max_seg;
    cz_usbh_xfer_t rx[ECM_RX_XFERS];
    u8  *rxbuf[ECM_RX_XFERS];
    bool rx_queued[ECM_RX_XFERS];   /* owned by the controller until complete() */
    cz_usbh_xfer_t tx[ECM_TX_XFERS];
    u8  *txbuf[ECM_TX_XFERS];
    bool tx_busy[ECM_TX_XFERS];
    cz_usbh_xfer_t nx, cx;          /* notifications, async clear-halt         */
    u8   nbuf[16];
    bool nx_queued, cx_busy;
    cz_timer_t link_timer, retry_timer, notify_timer;
    u8   eager;                     /* immediate answers in a row              */
    u8   n_logged;
    u16  poll_ms;                   /* delay before the next poll (0 = at once) */
    u8   last_n[16];                /* previous notification (for the log)     */
    u32  last_n_len;
    u64  nx_submit_us;
    u32  down_bps, up_bps;
    u32  rx_frames, tx_frames, rx_errors, tx_errors, tx_full, tx_dropped, notifications;
    cz_waitq_t tx_wq;               /* a TX buffer came free                   */
} ecm_t;

static ecm_t *slots[ECM_SLOTS];
static cz_usbh_driver_t ecm_driver;

/* ---- data path ------------------------------------------------------------------ */
static void rx_queue_all(ecm_t *e);

static void retry_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    ecm_t *e = arg;
    if (e->bound)
        rx_queue_all(e);
}

static void clear_halt_done(cz_usbh_xfer_t *x)
{
    ecm_t *e = x->ctx;
    e->cx_busy = false;
    if (!e->bound || x->status == -CZ_ESHUTDOWN)
        return;
    e->dev->toggle[1][e->ep_in & 0xFu] = 0;
    rx_queue_all(e);
}

static void rx_complete(cz_usbh_xfer_t *x)
{
    ecm_t *e = x->ctx;
    int i = (int)(x - e->rx);
    e->rx_queued[i] = false;
    if (!e->bound || x->status == -CZ_ESHUTDOWN || x->status == -CZ_ECANCELED)
        return;
    if (x->status == 0) {
        if (x->actual >= 14) {
            e->rx_frames++;
            cz_netdev_rx(&e->nd, x->buf, x->actual);
        }
        if (cz_usbh_submit(x) == 0)
            e->rx_queued[i] = true;
        else
            e->rx_errors++;
        return;
    }
    e->rx_errors++;
    if (x->status == -CZ_EPIPE && !e->cx_busy) {
        /* stalled bulk IN: CLEAR_FEATURE(ENDPOINT_HALT), then queue again */
        memset(&e->cx, 0, sizeof(e->cx));
        e->cx.dev = e->dev;
        e->cx.type = CZ_USB_EP_CONTROL;
        e->cx.setup.bmRequestType = USB_RT_EP_OUT;
        e->cx.setup.bRequest = USB_REQ_CLEAR_FEATURE;
        e->cx.setup.wIndex = e->ep_in;
        e->cx.complete = clear_halt_done;
        e->cx.ctx = e;
        e->cx_busy = cz_usbh_submit(&e->cx) == 0;
        return;
    }
    cz_timer_start(&e->retry_timer, RETRY_MS, 0, retry_cb, e);  /* no tight loop */
}

static void rx_queue_all(ecm_t *e)
{
    for (int i = 0; i < ECM_RX_XFERS; i++) {
        cz_usbh_xfer_t *x = &e->rx[i];
        if (e->rx_queued[i])
            continue;
        x->dev = e->dev;
        x->ep = e->ep_in;
        x->type = CZ_USB_EP_BULK;
        x->mps = e->mps_in;
        x->buf = e->rxbuf[i];
        x->length = ECM_RX_SIZE;
        x->complete = rx_complete;
        x->ctx = e;
        e->rx_queued[i] = cz_usbh_submit(x) == 0;
    }
}

static void tx_complete(cz_usbh_xfer_t *x)
{
    ecm_t *e = x->ctx;
    e->tx_busy[x - e->tx] = false;
    cz_waitq_wake_all(&e->tx_wq);
    if (x->status == 0)
        e->tx_frames++;
    else if (x->status != -CZ_ESHUTDOWN && x->status != -CZ_ECANCELED)
        e->tx_errors++;
}

static int tx_slot(const ecm_t *e)
{
    for (int i = 0; i < ECM_TX_XFERS; i++)
        if (!e->tx_busy[i])
            return i;
    return -1;
}

static int ecm_tx(cz_netdev_t *nd, const void *frame, size_t len)
{
    ecm_t *e = nd->priv;
    if (!e->bound || e->dev->gone)
        return -CZ_ENOTCONN;
    if (len < 14 || len > ECM_TX_SIZE || len > (size_t)e->max_seg + 4u)
        return -CZ_EINVAL;
    int i = tx_slot(e);
    if (i < 0) {
        /* all in flight: wait for a completion (see the top of the file) */
        e->tx_full++;
        cz_wait_event(&e->tx_wq, !e->bound || tx_slot(e) >= 0, TX_WAIT_MS);
        if (!e->bound || e->dev->gone)
            return -CZ_ENOTCONN;
        if ((i = tx_slot(e)) < 0) {
            e->tx_dropped++;
            return -CZ_EBUSY;
        }
    }
    cz_usbh_xfer_t *x = &e->tx[i];
    memcpy(e->txbuf[i], frame, len);
    size_t n = len;
    if (n < 60) {                               /* pad runt frames */
        memset(e->txbuf[i] + n, 0, 60 - n);
        n = 60;
    }
    memset(x, 0, sizeof(*x));
    x->dev = e->dev;
    x->ep = e->ep_out;
    x->type = CZ_USB_EP_BULK;
    x->mps = e->mps_out;
    x->buf = e->txbuf[i];
    x->length = (u32)n;
    x->zero = true;
    x->complete = tx_complete;
    x->ctx = e;
    e->tx_busy[i] = true;
    int r = cz_usbh_submit(x);
    if (r) {
        e->tx_busy[i] = false;
        e->tx_errors++;
    }
    return r;
}

/* ---- link state -------------------------------------------------------------- */
static void set_link(ecm_t *e, bool up)
{
    e->link_known = true;
    if (e->link == up)
        return;
    e->link = up;
    CZ_LOGI(TAG, "%s: link %s", e->name, up ? "up" : "down");
    cz_netdev_link(&e->nd, up);
}

static void link_guess_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    ecm_t *e = arg;
    if (e->bound && !e->link_known) {
        CZ_LOGI(TAG, "%s: no link notification, assuming link up", e->name);
        set_link(e, true);
    }
}

static void notify_submit(ecm_t *e)
{
    e->nx_submit_us = cz_time_us();
    e->nx_queued = cz_usbh_submit(&e->nx) == 0;
}

static void notify_requeue(cz_timer_t *t, void *arg)
{
    (void)t;
    ecm_t *e = arg;
    if (e->bound && !e->nx_queued)
        notify_submit(e);
}

static void notify_complete(cz_usbh_xfer_t *x)
{
    ecm_t *e = x->ctx;
    e->nx_queued = false;
    if (!e->bound || x->status == -CZ_ESHUTDOWN || x->status == -CZ_ECANCELED)
        return;
    if (x->status) {                            /* broken: keep the last state */
        if (!e->link_known)
            set_link(e, true);
        return;
    }
    u32 n = CZ_MIN(x->actual, (u32)sizeof(e->nbuf));
    if ((e->last_n_len != n || memcmp(e->last_n, e->nbuf, n)) && e->n_logged < NOTIFY_LOG_MAX) {
        e->n_logged++;
        char hex[3 * sizeof(e->nbuf) + 1];
        for (u32 i = 0; i < n; i++)
            snprintf(hex + 3 * i, 4, " %02x", e->nbuf[i]);
        hex[3 * n] = 0;
        CZ_LOGD(TAG, "%s: notification%s", e->name, hex);
    }
    memcpy(e->last_n, e->nbuf, n);
    e->last_n_len = n;
    if (x->actual >= 8 && e->nbuf[0] == 0xA1) {
        e->notifications++;
        u16 value = (u16)(e->nbuf[2] | e->nbuf[3] << 8);
        if (e->nbuf[1] == CDC_NOTIFY_NETWORK_CONNECTION) {
            set_link(e, value != 0);
        } else if (e->nbuf[1] == CDC_NOTIFY_SPEED_CHANGE && x->actual >= 16) {
            e->down_bps = e->nbuf[8] | e->nbuf[9] << 8 | e->nbuf[10] << 16 | (u32)e->nbuf[11] << 24;
            e->up_bps = e->nbuf[12] | e->nbuf[13] << 8 | e->nbuf[14] << 16 | (u32)e->nbuf[15] << 24;
        }
    }
    /* pace a device that answers every poll (see the top of the file) */
    if (cz_time_us() - e->nx_submit_us < NOTIFY_FAST_US) {
        if (e->eager < 255)
            e->eager++;
    } else {
        e->eager = 0;
        e->poll_ms = 0;
    }
    if (e->eager >= NOTIFY_EAGER) {
        e->poll_ms = e->poll_ms ? (u16)CZ_MIN(2u * e->poll_ms, NOTIFY_SLOW_MS) : NOTIFY_FIRST_MS;
        cz_timer_start(&e->notify_timer, e->poll_ms, 0, notify_requeue, e);
        return;
    }
    notify_submit(e);
}

/* ---- binding ------------------------------------------------------------------- */
static bool ecm_match(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf)
{
    (void)dev;
    return intf->bInterfaceClass == 0x02 && intf->bInterfaceSubClass == 0x06;
}

static ecm_t *slot_for(const u8 mac[6])
{
    for (int i = 0; i < ECM_SLOTS; i++)
        if (slots[i] && !slots[i]->bound && !memcmp(slots[i]->nd.mac, mac, 6))
            return slots[i];
    for (int i = 0; i < ECM_SLOTS; i++)
        if (!slots[i]) {
            ecm_t *e = cz_calloc(1, sizeof(*e));
            if (!e)
                return NULL;
            snprintf(e->name, sizeof(e->name), "eth%u", (unsigned)(i & 0xF));
            memcpy(e->nd.mac, mac, 6);
            slots[i] = e;
            return e;
        }
    return NULL;
}

static void free_buffers(ecm_t *e)
{
    for (int i = 0; i < ECM_RX_XFERS; i++) {
        cz_free(e->rxbuf[i]);
        e->rxbuf[i] = NULL;
    }
    for (int i = 0; i < ECM_TX_XFERS; i++) {
        cz_free(e->txbuf[i]);
        e->txbuf[i] = NULL;
        e->tx_busy[i] = false;
    }
}

/* A MAC from the device's serial number / address when iMACAddress is bad:
 * locally administered, stable for the same adapter. */
static void fallback_mac(const cz_usbh_dev_t *dev, u8 mac[6])
{
    u32 h = 2166136261u;
    const char *s = dev->serial[0] ? dev->serial : dev->product;
    for (; *s; s++)
        h = (h ^ (u8)*s) * 16777619u;
    h ^= (u32)dev->desc.idVendor << 16 | dev->desc.idProduct;
    mac[0] = 0x02;
    mac[1] = 0xCE;
    mac[2] = (u8)(h >> 24);
    mac[3] = (u8)(h >> 16);
    mac[4] = (u8)(h >> 8);
    mac[5] = (u8)h;
}

static int ecm_probe(cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf, void **priv)
{
    u8 data_if = 0xFF, imac = 0;
    u16 max_seg = 1514;
    for (const u8 *d = cz_usbh_next_desc(dev, intf, CZ_USB_DT_CS_INTERFACE); d;
         d = cz_usbh_next_desc(dev, d, CZ_USB_DT_CS_INTERFACE)) {
        if (d[0] >= 5 && d[2] == CDC_SUBTYPE_UNION)
            data_if = d[4];
        if (d[0] >= 13 && d[2] == CDC_SUBTYPE_ETHERNET) {
            imac = d[3];
            max_seg = (u16)(d[8] | d[9] << 8);
        }
    }
    if (data_if == 0xFF || data_if >= CZ_USBH_MAX_INTF)
        return -CZ_ENODEV;
    const cz_usb_intf_desc_t *di = NULL;
    const cz_usb_ep_desc_t *in = NULL, *out = NULL;
    for (int alt = 0; alt < 4 && !(in && out); alt++) {
        di = cz_usbh_find_intf(dev, data_if, alt);
        in = cz_usbh_find_ep(dev, di, CZ_USB_EP_BULK, true);
        out = cz_usbh_find_ep(dev, di, CZ_USB_EP_BULK, false);
    }
    if (!di || !in || !out)
        return -CZ_ENODEV;
    const cz_usb_ep_desc_t *intr = cz_usbh_find_ep(dev, intf, CZ_USB_EP_INTR, true);

    u8 mac[6];
    char ms[16];
    if (cz_usbh_get_string(dev, imac, ms, sizeof(ms)) < 0 || usbh_parse_mac(ms, mac)) {
        fallback_mac(dev, mac);
        CZ_LOGW(TAG, "usb %u: no usable MAC address string, using %02x:%02x:%02x:%02x:%02x:%02x",
                dev->addr, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    ecm_t *e = slot_for(mac);
    if (!e)
        return -CZ_ENOSPC;
    e->dev = dev;
    e->ctrl_if = intf->bInterfaceNumber;
    e->data_if = data_if;
    e->data_alt = di->bAlternateSetting;
    e->ep_in = in->bEndpointAddress;
    e->ep_out = out->bEndpointAddress;
    e->mps_in = in->wMaxPacketSize & 0x7FFu;
    e->mps_out = out->wMaxPacketSize & 0x7FFu;
    e->ep_int = intr ? intr->bEndpointAddress : 0;
    e->mps_int = intr ? (intr->wMaxPacketSize & 0x7FFu) : 0;
    e->max_seg = max_seg >= 1514 ? max_seg : 1514;
    e->link = e->link_known = false;
    e->nx_queued = e->cx_busy = false;
    e->eager = e->n_logged = 0;
    e->poll_ms = 0;
    e->last_n_len = 0;
    for (int i = 0; i < ECM_RX_XFERS; i++)
        e->rxbuf[i] = cz_malloc(ECM_RX_SIZE);
    for (int i = 0; i < ECM_TX_XFERS; i++)
        e->txbuf[i] = cz_malloc(ECM_TX_SIZE);
    for (int i = 0; i < ECM_RX_XFERS; i++)
        if (!e->rxbuf[i])
            goto nomem;
    for (int i = 0; i < ECM_TX_XFERS; i++)
        if (!e->txbuf[i])
            goto nomem;
    memset(e->rx, 0, sizeof(e->rx));
    memset(e->rx_queued, 0, sizeof(e->rx_queued));
    cz_usbh_claim_intf(dev, data_if, &ecm_driver);

    /* data interface: alternate 0 (no endpoints) resets it, then the one with
     * the bulk endpoints starts the data path */
    if (e->data_alt)
        cz_usbh_set_interface(dev, data_if, 0);
    int r = cz_usbh_set_interface(dev, data_if, e->data_alt);
    if (r < 0 && e->data_alt) {
        CZ_LOGW(TAG, "usb %u: SET_INTERFACE %u/%u failed: %d", dev->addr, data_if, e->data_alt, r);
        free_buffers(e);
        return r;
    }
    /* directed + broadcast + all multicast: no per-group filter (the port
     * is powered anyway, and net/core drops what nobody joined) */
    cz_usbh_control(dev, USB_RT_CLASS_INTF_OUT, CDC_SET_ETH_PACKET_FILTER,
                    CDC_FILTER_DIRECTED | CDC_FILTER_BROADCAST | CDC_FILTER_ALL_MULTICAST, e->ctrl_if,
                    NULL, 0, 0);

    e->nd.name = e->name;
    e->nd.mtu = 1500;
    e->nd.tx = ecm_tx;
    e->nd.priv = e;
    cz_waitq_init(&e->tx_wq);
    e->nd.wired = true;
    if (!e->registered) {
        r = cz_netdev_register(&e->nd);
        if (r) {
            free_buffers(e);
            return r;
        }
        e->registered = true;
    }
    e->bound = true;
    *priv = e;
    rx_queue_all(e);
    if (e->ep_int) {
        memset(&e->nx, 0, sizeof(e->nx));
        e->nx.dev = dev;
        e->nx.ep = e->ep_int;
        e->nx.type = CZ_USB_EP_INTR;
        e->nx.mps = e->mps_int;
        e->nx.buf = e->nbuf;
        e->nx.length = sizeof(e->nbuf);
        e->nx.complete = notify_complete;
        e->nx.ctx = e;
        notify_submit(e);
    }
    cz_timer_start(&e->link_timer, e->ep_int ? LINK_GUESS_MS : 1, 0, link_guess_cb, e);
    CZ_LOGI(TAG, "%s: %s %s, mac %02x:%02x:%02x:%02x:%02x:%02x (usb %u, ECM)", e->name,
            dev->manufacturer, dev->product, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
            dev->addr);
    return 0;

nomem:
    free_buffers(e);
    return -CZ_ENOMEM;
}

static void ecm_disconnect(cz_usbh_dev_t *dev, void *priv)
{
    (void)dev;
    ecm_t *e = priv;
    cz_timer_stop(&e->link_timer);
    cz_timer_stop(&e->retry_timer);
    cz_timer_stop(&e->notify_timer);
    e->bound = false;
    cz_waitq_wake_all(&e->tx_wq);              /* a TX waiting for a buffer gives up */
    if (e->link) {
        e->link = false;
        cz_netdev_link(&e->nd, false);
    }
    CZ_LOGI(TAG, "%s: adapter removed (rx %u, tx %u frames, rx errors %u, tx errors %u)", e->name,
            e->rx_frames, e->tx_frames, e->rx_errors, e->tx_errors);
    free_buffers(e);
    e->dev = NULL;
}

static cz_usbh_driver_t ecm_driver = {
    .name = "cdc-ecm",
    .match = ecm_match,
    .probe = ecm_probe,
    .disconnect = ecm_disconnect,
};

static int ecm_init(void)
{
    return cz_usbh_register_driver(&ecm_driver);
}
CZ_INIT(ecm_init, CZ_INIT_DRIVER);

/* ---- status for `usbhost` / `lsusb -v` ----------------------------------------- */
void usbh_ecm_status(cz_tty_t *t)
{
    for (int i = 0; i < ECM_SLOTS; i++) {
        ecm_t *e = slots[i];
        if (!e)
            continue;
        cz_tty_printf(t, "%s: %s, link %s", e->name, e->bound ? "attached" : "not attached",
                      e->link ? "up" : "down");
        if (e->down_bps)
            cz_tty_printf(t, " (%u Mbit/s)", e->down_bps / 1000000u);
        cz_tty_printf(t, ", rx %u, tx %u, rx errors %u, tx errors %u, tx full %u (dropped %u), "
                      "notifications %u\n",
                      e->rx_frames, e->tx_frames, e->rx_errors, e->tx_errors, e->tx_full, e->tx_dropped,
                      e->notifications);
    }
}
