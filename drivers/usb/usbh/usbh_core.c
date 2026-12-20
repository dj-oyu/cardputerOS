/* USB host stack core: enumeration thread, device list, class driver binding,
 * synchronous transfer helpers (include/cz/usb_host.h).
 *
 * Every device change runs on one thread ("usbh"): root port connect /
 * disconnect from the controller, port changes from hub drivers, host stop.
 * So enumeration, probe() and disconnect() never race each other.         */
#include <string.h>
#include <stdio.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include "usbh_priv.h"

#define TAG USBH_TAG
#define EVQ_LEN 32

typedef struct {
    int type;
    cz_usbh_dev_t *dev;
    u32 gen;
} usbh_ev_t;

static struct {
    cz_usbh_dev_t *devs;            /* every attached device                    */
    cz_usbh_driver_t *drivers;
    u8   addr_used[128 / 8];
    u32  gen;                       /* device generation counter                */
    usbh_ev_t evq[EVQ_LEN];
    u32  ev_head, ev_tail, ev_drops;
    cz_thread_t *thread;
    cz_sem_t sem, stop_done;
    bool inited;
} u;

static void ensure_thread(void);

/* ======================================================================
 * events
 * ====================================================================== */
void usbh_post(int type, cz_usbh_dev_t *dev)
{
    ensure_thread();
    cz_irqflags_t f = cz_irq_save();
    if (u.ev_head - u.ev_tail >= EVQ_LEN) {
        u.ev_drops++;
        cz_irq_restore(f);
        return;
    }
    usbh_ev_t *e = &u.evq[u.ev_head % EVQ_LEN];
    e->type = type;
    e->dev = dev;
    e->gen = dev ? dev->gen : 0;
    u.ev_head++;
    cz_irq_restore(f);
    cz_sem_post(&u.sem);
}

bool usbh_dev_valid(const cz_usbh_dev_t *dev, u32 gen)
{
    for (cz_usbh_dev_t *d = u.devs; d; d = d->next)
        if (d == dev && d->gen == gen && !d->gone)
            return true;
    return false;
}

void cz_usbh_root_event(bool connected)
{
    usbh_post(connected ? USBH_EV_ROOT_CONN : USBH_EV_ROOT_GONE, NULL);
}

/* ======================================================================
 * synchronous helpers
 * ====================================================================== */
typedef struct {
    cz_usbh_xfer_t x;
    cz_sem_t done;
} sync_t;

static void sync_complete(cz_usbh_xfer_t *x)
{
    cz_sem_post(&((sync_t *)x->ctx)->done);
}

static int run_sync(sync_t *s, int timeout_ms)
{
    cz_sem_init(&s->done, 0);
    s->x.complete = sync_complete;
    s->x.ctx = s;
    int r = cz_usbh_submit(&s->x);
    if (r)
        return r;
    if (cz_sem_wait(&s->done, timeout_ms) != 0) {
        cz_usbh_cancel(&s->x);
        cz_sem_wait(&s->done, -1);              /* cancel always completes it */
        if (s->x.status == -CZ_ECANCELED)
            return -CZ_ETIMEDOUT;
    }
    return s->x.status ? s->x.status : (int)s->x.actual;
}

int cz_usbh_control(cz_usbh_dev_t *dev, u8 rt, u8 req, u16 value, u16 index, void *data, u16 len,
                    int timeout_ms)
{
    if (!dev)
        return -CZ_EINVAL;
    sync_t s;
    memset(&s, 0, sizeof(s));
    s.x.dev = dev;
    s.x.type = CZ_USB_EP_CONTROL;
    s.x.setup.bmRequestType = rt;
    s.x.setup.bRequest = req;
    s.x.setup.wValue = value;
    s.x.setup.wIndex = index;
    s.x.setup.wLength = len;
    s.x.buf = data;
    s.x.length = len;
    return run_sync(&s, timeout_ms > 0 ? timeout_ms : USB_CTRL_TIMEOUT_MS);
}

int cz_usbh_bulk(cz_usbh_dev_t *dev, u8 ep, void *buf, u32 len, int timeout_ms)
{
    const cz_usb_ep_desc_t *e =
        dev && dev->config ? usbh_cfg_find_ep_addr(dev->config, dev->config_len, ep) : NULL;
    if (!e)
        return -CZ_EINVAL;
    sync_t s;
    memset(&s, 0, sizeof(s));
    s.x.dev = dev;
    s.x.ep = ep;
    s.x.type = (u8)(e->bmAttributes & 3u);
    s.x.mps = e->wMaxPacketSize & 0x7FFu;
    s.x.buf = buf;
    s.x.length = len;
    return run_sync(&s, timeout_ms);
}

int cz_usbh_clear_halt(cz_usbh_dev_t *dev, u8 ep)
{
    int r = cz_usbh_control(dev, USB_RT_EP_OUT, USB_REQ_CLEAR_FEATURE, 0 /* ENDPOINT_HALT */, ep,
                            NULL, 0, 0);
    if (r >= 0)
        dev->toggle[(ep & 0x80u) ? 1 : 0][ep & 0xFu] = 0;
    return r < 0 ? r : 0;
}

int cz_usbh_set_interface(cz_usbh_dev_t *dev, u8 intf, u8 alt)
{
    int r = cz_usbh_control(dev, USB_RT_INTF_OUT, USB_REQ_SET_INTERFACE, alt, intf, NULL, 0, 0);
    if (r < 0)
        return r;
    /* endpoint toggles restart at DATA0 */
    const cz_usb_intf_desc_t *i = cz_usbh_find_intf(dev, intf, alt);
    for (const u8 *d = i ? cz_usbh_next_desc(dev, i, CZ_USB_DT_ENDPOINT) : NULL; d;
         d = cz_usbh_next_desc(dev, d, CZ_USB_DT_ENDPOINT)) {
        u8 a = ((const cz_usb_ep_desc_t *)d)->bEndpointAddress;
        dev->toggle[(a & 0x80u) ? 1 : 0][a & 0xFu] = 0;
    }
    return 0;
}

static u16 langid_of(cz_usbh_dev_t *dev)
{
    u8 b[8];
    int r = cz_usbh_control(dev, USB_RT_DEV_IN, USB_REQ_GET_DESCRIPTOR, CZ_USB_DT_STRING << 8, 0, b,
                            sizeof(b), 0);
    if (r >= 4 && b[1] == CZ_USB_DT_STRING)
        return (u16)(b[2] | b[3] << 8);
    return 0x0409;
}

int cz_usbh_get_string(cz_usbh_dev_t *dev, u8 index, char *out, size_t n)
{
    if (!out || !n)
        return -CZ_EINVAL;
    out[0] = 0;
    if (!index)
        return -CZ_ENOENT;
    u8 *b = cz_malloc(256);
    if (!b)
        return -CZ_ENOMEM;
    int r = cz_usbh_control(dev, USB_RT_DEV_IN, USB_REQ_GET_DESCRIPTOR,
                            (u16)(CZ_USB_DT_STRING << 8 | index), langid_of(dev), b, 255, 0);
    if (r >= 2)
        r = usbh_string_to_ascii(b, r, out, n);
    else if (r >= 0)
        r = -CZ_EIO;
    cz_free(b);
    return r;
}

/* ======================================================================
 * descriptors
 * ====================================================================== */
const cz_usb_intf_desc_t *cz_usbh_find_intf(const cz_usbh_dev_t *dev, int num, int alt)
{
    return dev && dev->config ? usbh_cfg_find_intf(dev->config, dev->config_len, num, alt) : NULL;
}

const cz_usb_ep_desc_t *cz_usbh_find_ep(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf,
                                        int type, bool in)
{
    return dev && dev->config ? usbh_cfg_find_ep(dev->config, dev->config_len, intf, type, in) : NULL;
}

const u8 *cz_usbh_next_desc(const cz_usbh_dev_t *dev, const void *from, int type)
{
    return dev && dev->config ? usbh_cfg_next_desc(dev->config, dev->config_len, from, type) : NULL;
}

/* ======================================================================
 * drivers
 * ====================================================================== */
int cz_usbh_register_driver(cz_usbh_driver_t *drv)
{
    if (!drv || !drv->match || !drv->probe)
        return -CZ_EINVAL;
    for (cz_usbh_driver_t *d = u.drivers; d; d = d->next)
        if (d == drv)
            return -CZ_EEXIST;
    drv->next = NULL;
    cz_usbh_driver_t **pp = &u.drivers;
    while (*pp)
        pp = &(*pp)->next;
    *pp = drv;
    return 0;
}

void cz_usbh_claim_intf(cz_usbh_dev_t *dev, u8 intf, const cz_usbh_driver_t *drv)
{
    if (dev && intf < CZ_USBH_MAX_INTF && !dev->bound[intf].drv)
        dev->bound[intf].drv = drv;
}

static bool any_driver_matches(const cz_usbh_dev_t *dev, const u8 *cfg, u16 len)
{
    for (const u8 *d = usbh_cfg_next_desc(cfg, len, NULL, CZ_USB_DT_INTERFACE); d;
         d = usbh_cfg_next_desc(cfg, len, d, CZ_USB_DT_INTERFACE)) {
        const cz_usb_intf_desc_t *i = (const cz_usb_intf_desc_t *)d;
        if (i->bAlternateSetting)
            continue;
        for (cz_usbh_driver_t *drv = u.drivers; drv; drv = drv->next)
            if (drv->match(dev, i))
                return true;
    }
    return false;
}

static void bind_drivers(cz_usbh_dev_t *dev)
{
    for (const u8 *d = cz_usbh_next_desc(dev, NULL, CZ_USB_DT_INTERFACE); d;
         d = cz_usbh_next_desc(dev, d, CZ_USB_DT_INTERFACE)) {
        const cz_usb_intf_desc_t *i = (const cz_usb_intf_desc_t *)d;
        if (i->bAlternateSetting || i->bInterfaceNumber >= CZ_USBH_MAX_INTF ||
            dev->bound[i->bInterfaceNumber].drv)
            continue;
        for (cz_usbh_driver_t *drv = u.drivers; drv && !dev->gone; drv = drv->next) {
            if (!drv->match(dev, i))
                continue;
            void *priv = NULL;
            int r = drv->probe(dev, i, &priv);
            if (r == 0) {
                dev->bound[i->bInterfaceNumber].drv = drv;
                dev->bound[i->bInterfaceNumber].priv = priv;
                CZ_LOGI(TAG, "usb %u: interface %u -> %s", dev->addr, i->bInterfaceNumber, drv->name);
                break;
            }
            CZ_LOGW(TAG, "usb %u: interface %u: %s probe failed: %d", dev->addr, i->bInterfaceNumber,
                    drv->name, r);
        }
    }
}

/* ======================================================================
 * device list / enumeration
 * ====================================================================== */
static int addr_alloc(void)
{
    for (int a = 1; a < 128; a++)
        if (!(u.addr_used[a / 8] & (1u << (a % 8)))) {
            u.addr_used[a / 8] |= (u8)(1u << (a % 8));
            return a;
        }
    return -CZ_ENOSPC;
}

static void addr_free(int a)
{
    if (a > 0 && a < 128)
        u.addr_used[a / 8] &= (u8)~(1u << (a % 8));
}

cz_usbh_dev_t *usbh_child(const cz_usbh_dev_t *hub, u8 port)
{
    for (cz_usbh_dev_t *d = u.devs; d; d = d->next)
        if (d->parent == hub && d->port == port)
            return d;
    return NULL;
}

cz_usbh_dev_t *cz_usbh_next_dev(cz_usbh_dev_t *prev)
{
    return prev ? prev->next : u.devs;
}

static void list_add(cz_usbh_dev_t *dev)
{
    cz_usbh_dev_t **pp = &u.devs;
    while (*pp)
        pp = &(*pp)->next;
    dev->next = NULL;
    *pp = dev;
}

static void list_del(cz_usbh_dev_t *dev)
{
    for (cz_usbh_dev_t **pp = &u.devs; *pp; pp = &(*pp)->next)
        if (*pp == dev) {
            *pp = dev->next;
            dev->next = NULL;
            return;
        }
}

static void dev_free(cz_usbh_dev_t *dev)
{
    addr_free(dev->addr);
    cz_free(dev->config);
    cz_free(dev);
}

void usbh_remove(cz_usbh_dev_t *dev)
{
    if (!dev)
        return;
    for (cz_usbh_dev_t *c = u.devs, *nx; c; c = nx) {     /* children first */
        nx = c->next;
        if (c->parent == dev) {
            usbh_remove(c);
            nx = u.devs;                                  /* the list changed */
        }
    }
    dev->gone = true;
    cz_hcd_abort_dev(dev);
    for (int i = 0; i < CZ_USBH_MAX_INTF; i++) {
        const cz_usbh_driver_t *drv = dev->bound[i].drv;
        if (drv && dev->bound[i].priv && drv->disconnect)
            drv->disconnect(dev, dev->bound[i].priv);
        dev->bound[i].drv = NULL;
        dev->bound[i].priv = NULL;
    }
    CZ_LOGI(TAG, "usb %u: %04x:%04x %s removed", dev->addr, dev->desc.idVendor, dev->desc.idProduct,
            dev->product[0] ? dev->product : "");
    list_del(dev);
    dev_free(dev);
}

/* Read configuration `index` into a fresh buffer (wTotalLength, max 4 KiB). */
static u8 *read_config(cz_usbh_dev_t *dev, u8 index, u16 *len_out)
{
    cz_usb_config_desc_t c;
    int r = cz_usbh_control(dev, USB_RT_DEV_IN, USB_REQ_GET_DESCRIPTOR,
                            (u16)(CZ_USB_DT_CONFIG << 8 | index), 0, &c, sizeof(c), 0);
    if (r < (int)sizeof(c) || c.bDescriptorType != CZ_USB_DT_CONFIG)
        return NULL;
    u16 total = CZ_MIN(c.wTotalLength, (u16)4096);
    if (total < sizeof(c))
        return NULL;
    u8 *buf = cz_malloc(total);
    if (!buf)
        return NULL;
    r = cz_usbh_control(dev, USB_RT_DEV_IN, USB_REQ_GET_DESCRIPTOR,
                        (u16)(CZ_USB_DT_CONFIG << 8 | index), 0, buf, total, 0);
    if (r < (int)sizeof(c) || !usbh_cfg_valid(buf, (u16)r)) {
        cz_free(buf);
        return NULL;
    }
    *len_out = (u16)r;
    return buf;
}

cz_usbh_dev_t *usbh_enumerate(cz_usbh_dev_t *parent, u8 port, int speed)
{
    cz_usbh_dev_t *dev = cz_calloc(1, sizeof(*dev));
    if (!dev)
        return NULL;
    dev->parent = parent;
    dev->port = port;
    dev->speed = (u8)speed;
    dev->depth = parent ? (u8)(parent->depth + 1u) : 0;
    dev->gen = ++u.gen;
    dev->ep_mps0 = speed == CZ_USB_SPEED_HIGH ? 64 : 8;
    const char *where = parent ? "hub port" : "root port";

    if (cz_hcd_needs_split(dev)) {
        CZ_LOGW(TAG, "%s %u: %s-speed device behind a high-speed hub: not supported yet "
                     "(needs split transactions)", where, port, usbh_speed_name(speed));
        snprintf(dev->product, sizeof(dev->product), "(%s speed: not supported yet)",
                 usbh_speed_name(speed));
        list_add(dev);                          /* shown by lsusb, address 0 */
        return dev;
    }

    /* 1. first 8 bytes of the device descriptor at address 0: ep0 size */
    int r = -CZ_EIO;
    for (int tries = 0; tries < 3; tries++) {
        r = cz_usbh_control(dev, USB_RT_DEV_IN, USB_REQ_GET_DESCRIPTOR, CZ_USB_DT_DEVICE << 8, 0,
                            &dev->desc, 8, 500);
        if (r >= 8)
            break;
        cz_sleep_ms(100);
    }
    if (r < 8 || dev->desc.bDescriptorType != CZ_USB_DT_DEVICE) {
        CZ_LOGW(TAG, "%s %u: no device descriptor (%d)", where, port, r);
        goto fail;
    }
    u8 m0 = dev->desc.bMaxPacketSize0;
    if (m0 == 8 || m0 == 16 || m0 == 32 || m0 == 64)
        dev->ep_mps0 = m0;

    /* 2. address */
    int a = addr_alloc();
    if (a < 0)
        goto fail;
    r = cz_usbh_control(dev, USB_RT_DEV_OUT, USB_REQ_SET_ADDRESS, (u16)a, 0, NULL, 0, 0);
    if (r < 0) {
        addr_free(a);
        CZ_LOGW(TAG, "%s %u: SET_ADDRESS failed (%d)", where, port, r);
        goto fail;
    }
    dev->addr = (u8)a;
    cz_sleep_ms(10);                            /* SET_ADDRESS recovery */

    /* 3. full device descriptor */
    r = cz_usbh_control(dev, USB_RT_DEV_IN, USB_REQ_GET_DESCRIPTOR, CZ_USB_DT_DEVICE << 8, 0,
                        &dev->desc, sizeof(dev->desc), 0);
    if (r < (int)sizeof(dev->desc)) {
        CZ_LOGW(TAG, "usb %u: device descriptor (%d)", dev->addr, r);
        goto fail;
    }

    /* 4. configuration: the first one a driver wants (e.g. the SR9900's CDC
     *    ECM configuration 2 rather than its vendor configuration 1) */
    unsigned nconf = CZ_MIN(dev->desc.bNumConfigurations, (u8)4);
    u8 *pick = NULL;
    u16 pick_len = 0;
    for (unsigned i = 0; i < CZ_MAX(nconf, 1u); i++) {
        u16 len = 0;
        u8 *c = read_config(dev, (u8)i, &len);
        if (!c)
            continue;
        bool wanted = any_driver_matches(dev, c, len);
        if (!wanted && pick) {
            cz_free(c);
            continue;
        }
        cz_free(pick);
        pick = c;
        pick_len = len;
        if (wanted)
            break;
    }
    if (!pick) {
        CZ_LOGW(TAG, "usb %u: no configuration descriptor", dev->addr);
        goto fail;
    }
    dev->config = pick;
    dev->config_len = pick_len;
    dev->config_value = ((cz_usb_config_desc_t *)pick)->bConfigurationValue;

    /* 5. strings */
    cz_usbh_get_string(dev, dev->desc.iManufacturer, dev->manufacturer, sizeof(dev->manufacturer));
    cz_usbh_get_string(dev, dev->desc.iProduct, dev->product, sizeof(dev->product));
    cz_usbh_get_string(dev, dev->desc.iSerialNumber, dev->serial, sizeof(dev->serial));

    /* 6. configure */
    r = cz_usbh_control(dev, USB_RT_DEV_OUT, USB_REQ_SET_CONFIGURATION, dev->config_value, 0, NULL,
                        0, 0);
    if (r < 0) {
        CZ_LOGW(TAG, "usb %u: SET_CONFIGURATION %u failed (%d)", dev->addr, dev->config_value, r);
        goto fail;
    }
    memset(dev->toggle, 0, sizeof(dev->toggle));
    list_add(dev);
    CZ_LOGI(TAG, "usb %u: %04x:%04x %s %s (%s speed, %s %u, config %u)", dev->addr,
            dev->desc.idVendor, dev->desc.idProduct, dev->manufacturer, dev->product,
            usbh_speed_name(speed), where, port, dev->config_value);
    bind_drivers(dev);
    return dev;

fail:
    dev->gone = true;
    cz_hcd_abort_dev(dev);
    dev_free(dev);
    return NULL;
}

/* ======================================================================
 * the enumeration thread
 * ====================================================================== */
static void root_connected(void)
{
    cz_sleep_ms(100);                           /* connect debounce (TATTDB) */
    if (!cz_hcd_port_connected() || usbh_child(NULL, 0))
        return;
    int speed = CZ_USB_SPEED_UNKNOWN;
    int r = cz_hcd_port_reset(&speed);
    if (r) {
        CZ_LOGW(TAG, "root port reset failed: %d", r);
        return;
    }
    usbh_enumerate(NULL, 0, speed);
}

static void remove_all(void)
{
    while (u.devs) {
        cz_usbh_dev_t *d = u.devs;
        while (d->parent)                       /* start at a root of the tree */
            d = d->parent;
        usbh_remove(d);
    }
}

static void thread_main(void *arg)
{
    (void)arg;
    for (;;) {
        cz_sem_wait(&u.sem, -1);
        while (u.ev_tail != u.ev_head) {
            usbh_ev_t e = u.evq[u.ev_tail % EVQ_LEN];
            u.ev_tail++;
            switch (e.type) {
            case USBH_EV_ROOT_CONN:
                if (cz_hcd_running())
                    root_connected();
                break;
            case USBH_EV_ROOT_GONE:
                remove_all();
                break;
            case USBH_EV_HUB:
                if (usbh_dev_valid(e.dev, e.gen))
                    usbh_hub_event(e.dev);
                break;
            case USBH_EV_STOP:
                remove_all();
                cz_sem_post(&u.stop_done);
                break;
            }
        }
    }
}

static void ensure_thread(void)
{
    if (u.inited)
        return;
    u.inited = true;
    cz_sem_init(&u.sem, 0);
    cz_sem_init(&u.stop_done, 0);
    u.thread = cz_thread_create("usbh", thread_main, NULL, 16 * 1024, CZ_PRIO_NORMAL);
}

/* The controller stopped (every transfer already failed): drop all devices on
 * the enumeration thread and wait for it. */
void cz_usbh_host_stopped(void)
{
    if (!u.devs)
        return;
    if (cz_thread_self() == u.thread) {
        remove_all();
        return;
    }
    while (cz_sem_wait(&u.stop_done, 0) == 0) {}
    usbh_post(USBH_EV_STOP, NULL);
    if (cz_sem_wait(&u.stop_done, 5000) != 0)
        CZ_LOGE(TAG, "enumeration thread did not drop the devices");
}

int cz_usbh_info(cz_usbh_info_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    out->switch_pos = -1;
    cz_usbh_hc_info(out);
    for (cz_usbh_dev_t *d = u.devs; d; d = d->next)
        out->devices++;
    return 0;
}

static int usbh_core_init(void)
{
    ensure_thread();
    cz_usbh_register_driver(&usbh_hub_driver);
    return 0;
}
CZ_INIT(usbh_core_init, CZ_INIT_DRIVER);
