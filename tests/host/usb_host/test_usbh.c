/* Host tests for the USB host stack's portable parts (usbh_util.c) and the
 * CDC ECM driver (usbh_ecm.c) on the descriptors of the Cardputer Zero's
 * wired LAN chip, a CoreChips SR9900A (0fe6:9900), configuration 2.
 *
 * The controller is scripted: cz_usbh_submit() records the transfer and the
 * test completes it; timers fire when the test advances the clock. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/net.h>
#include <cz/tty.h>
#include "usbh_priv.h"

static int n_checks, n_fail;
static bool verbose;
#define CHECK(c, ...)                                                       \
    do {                                                                    \
        n_checks++;                                                         \
        if (!(c)) {                                                         \
            n_fail++;                                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                     \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
        }                                                                   \
    } while (0)

/* ---- the SR9900A's configuration 2 (CDC ECM), as the chip reports it ---- */
static const u8 sr9900_cfg2[] = {
    0x09, 0x02, 0x50, 0x00, 0x02, 0x02, 0x00, 0xA0, 0x32,     /* config 2, 80 bytes, 2 interfaces */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x06, 0x00, 0x05,     /* IF0: CDC ECM control, 1 EP */
    0x05, 0x24, 0x00, 0x10, 0x01,                             /* CDC header 1.10 */
    0x05, 0x24, 0x06, 0x00, 0x01,                             /* union: master 0, slave 1 */
    0x0D, 0x24, 0x0F, 0x03, 0x00, 0x00, 0x00, 0x00, 0xEA, 0x05, 0x00, 0x00, 0x00, /* Ethernet: iMAC 3, 1514 */
    0x07, 0x05, 0x83, 0x03, 0x10, 0x00, 0x08,                 /* EP 0x83 interrupt 16 bytes */
    0x09, 0x04, 0x01, 0x00, 0x00, 0x0A, 0x00, 0x00, 0x00,     /* IF1 alt 0: no endpoints */
    0x09, 0x04, 0x01, 0x01, 0x02, 0x0A, 0x00, 0x00, 0x00,     /* IF1 alt 1: data */
    0x07, 0x05, 0x81, 0x02, 0x00, 0x02, 0x00,                 /* EP 0x81 bulk IN 512 */
    0x07, 0x05, 0x02, 0x02, 0x00, 0x02, 0x00,                 /* EP 0x02 bulk OUT 512 */
};
/* ... and its vendor configuration 1 (RTL8152 protocol): no driver here */
static const u8 sr9900_cfg1_if0[] = { 0x09, 0x04, 0x00, 0x00, 0x03, 0xFF, 0xFF, 0x00, 0x00 };

/* ---- kernel stubs ------------------------------------------------------------ */
static u64 now_us = 1000000;
u64 cz_time_us(void) { return now_us; }

void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (!verbose)
        return;
    va_list ap;
    va_start(ap, fmt);
    printf("  [%s] ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static int allocs;
void *cz_malloc(size_t n) { allocs++; return malloc(n); }
void *cz_calloc(size_t n, size_t s) { allocs++; return calloc(n, s); }
void cz_free(void *p)
{
    if (p)
        allocs--;
    free(p);
}

#define MAX_TIMERS 16
static cz_timer_t *timers[MAX_TIMERS];
void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg)
{
    t->deadline_us = now_us + (u64)delay_ms * 1000u;
    t->period_ms = period_ms;
    t->fn = fn;
    t->arg = arg;
    t->active = true;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (timers[i] == t)
            return;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (!timers[i]) {
            timers[i] = t;
            return;
        }
    CHECK(0, "too many timers");
}
void cz_timer_stop(cz_timer_t *t) { t->active = false; }
static int active_timers(void)
{
    int n = 0;
    for (int i = 0; i < MAX_TIMERS; i++)
        n += timers[i] && timers[i]->active;
    return n;
}
static void advance_ms(u32 ms)
{
    u64 end = now_us + (u64)ms * 1000u;
    for (;;) {
        cz_timer_t *next = NULL;
        for (int i = 0; i < MAX_TIMERS; i++)
            if (timers[i] && timers[i]->active && timers[i]->deadline_us <= end &&
                (!next || timers[i]->deadline_us < next->deadline_us))
                next = timers[i];
        if (!next)
            break;
        if (next->deadline_us > now_us)
            now_us = next->deadline_us;
        next->active = false;
        next->fn(next, next->arg);
    }
    now_us = end;
}

/* Wait queues: the scripted "worker" runs wait_hook while ecm_tx blocks for
 * a TX buffer (as the usbh-hc thread would), else the wait times out. */
static void (*wait_hook)(void);
static int waits, wakes;
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { (void)f; }
void cz_waitq_init(cz_waitq_t *wq) { (void)wq; }
void cz_waitq_wake_all(cz_waitq_t *wq) { (void)wq; wakes++; }
int cz_waitq_wait_until(cz_waitq_t *wq, u64 deadline_us)
{
    (void)wq;
    waits++;
    if (wait_hook) {
        void (*fn)(void) = wait_hook;
        wait_hook = NULL;
        now_us += 300;
        fn();
        return 0;
    }
    if (deadline_us > now_us)
        now_us = deadline_us;
    return -CZ_ETIMEDOUT;
}

static char tty_out[1024];
int cz_tty_printf(cz_tty_t *t, const char *fmt, ...)
{
    size_t l = strlen(tty_out);
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(tty_out + l, sizeof(tty_out) - l, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- network stack ------------------------------------------------------------ */
static cz_netdev_t *netdev;
static int nd_registers, nd_rx, nd_rx_len, link_calls;
static bool link_up;
int cz_netdev_register(cz_netdev_t *dev)
{
    netdev = dev;
    nd_registers++;
    return 0;
}
void cz_netdev_rx(cz_netdev_t *dev, const void *frame, size_t len)
{
    CHECK(dev == netdev, "rx on an unknown netdev");
    nd_rx++;
    nd_rx_len = (int)len;
}
void cz_netdev_link(cz_netdev_t *dev, bool up)
{
    link_calls++;
    link_up = up;
}

/* ---- the stack around the class driver (usbh_core.c) ---------------------------- */
static cz_usbh_driver_t *driver;
int cz_usbh_register_driver(cz_usbh_driver_t *drv)
{
    driver = drv;
    return 0;
}
const cz_usb_intf_desc_t *cz_usbh_find_intf(const cz_usbh_dev_t *dev, int num, int alt)
{
    return usbh_cfg_find_intf(dev->config, dev->config_len, num, alt);
}
const cz_usb_ep_desc_t *cz_usbh_find_ep(const cz_usbh_dev_t *dev, const cz_usb_intf_desc_t *intf, int type,
                                        bool in)
{
    return usbh_cfg_find_ep(dev->config, dev->config_len, intf, type, in);
}
const u8 *cz_usbh_next_desc(const cz_usbh_dev_t *dev, const void *from, int type)
{
    return usbh_cfg_next_desc(dev->config, dev->config_len, from, type);
}

static const char *mac_string = "000EC6A1B2C3";
int cz_usbh_get_string(cz_usbh_dev_t *dev, u8 index, char *out, size_t n)
{
    if (index != 3 || !mac_string)
        return -CZ_EPIPE;
    snprintf(out, n, "%s", mac_string);
    return (int)strlen(out);
}

static int claimed_if = -1;
void cz_usbh_claim_intf(cz_usbh_dev_t *dev, u8 intf, const cz_usbh_driver_t *drv)
{
    claimed_if = intf;
    CHECK(drv == driver, "claimed for another driver");
}

static int set_if_calls, set_if_last[2][2];
int cz_usbh_set_interface(cz_usbh_dev_t *dev, u8 intf, u8 alt)
{
    if (set_if_calls < 2) {
        set_if_last[set_if_calls][0] = intf;
        set_if_last[set_if_calls][1] = alt;
    }
    set_if_calls++;
    return 0;
}

static int ctrl_calls;
static u8 ctrl_rt, ctrl_req;
static u16 ctrl_value, ctrl_index;
int cz_usbh_control(cz_usbh_dev_t *dev, u8 rt, u8 req, u16 value, u16 index, void *data, u16 len,
                    int timeout_ms)
{
    ctrl_calls++;
    ctrl_rt = rt;
    ctrl_req = req;
    ctrl_value = value;
    ctrl_index = index;
    return 0;
}

/* scripted controller: queued transfers, completed by the test */
#define MAXQ 32
static cz_usbh_xfer_t *q[MAXQ];
static int submit_err, submits;
int cz_usbh_submit(cz_usbh_xfer_t *x)
{
    if (submit_err)
        return submit_err;
    for (int i = 0; i < MAXQ; i++)
        CHECK(q[i] != x, "transfer submitted twice (ep %02x)", x->ep);
    CHECK(!x->dev->gone, "submit to a gone device");
    for (int i = 0; i < MAXQ; i++)
        if (!q[i]) {
            q[i] = x;
            submits++;
            return 0;
        }
    CHECK(0, "queue full");
    return -CZ_ENOMEM;
}
static int queued(u8 ep)
{
    int n = 0;
    for (int i = 0; i < MAXQ; i++)
        n += q[i] && q[i]->ep == ep;
    return n;
}
static cz_usbh_xfer_t *take(u8 ep)
{
    for (int i = 0; i < MAXQ; i++)
        if (q[i] && q[i]->ep == ep) {
            cz_usbh_xfer_t *x = q[i];
            memmove(&q[i], &q[i + 1], (MAXQ - 1 - i) * sizeof(q[0]));
            q[MAXQ - 1] = NULL;
            return x;
        }
    return NULL;
}
/* complete the oldest transfer on `ep`: IN gets `data`, OUT reports `len` */
static cz_usbh_xfer_t *complete(u8 ep, int status, const void *data, u32 len)
{
    cz_usbh_xfer_t *x = take(ep);
    CHECK(x, "nothing queued on ep %02x", ep);
    if (!x)
        return NULL;
    if (data && (ep & 0x80))
        memcpy(x->buf, data, len);
    x->actual = status ? 0 : len;
    x->status = status;
    x->complete(x);
    return x;
}
/* what the stack does at unplug: every transfer ends -ESHUTDOWN, then disconnect */
static void unplug(cz_usbh_dev_t *dev, void *priv)
{
    dev->gone = true;
    cz_usbh_xfer_t *x;
    while ((x = q[0])) {
        take(x->ep);
        x->status = -CZ_ESHUTDOWN;
        x->actual = 0;
        x->complete(x);
    }
    driver->disconnect(dev, priv);
}

extern int (*const ecm_init_hook)(void);

/* ---- usbh_util.c ---------------------------------------------------------------- */
static void t_descriptors(void)
{
    const u8 *c = sr9900_cfg2;
    u16 l = sizeof(sr9900_cfg2);
    CHECK(l == 80 && (c[2] | c[3] << 8) == l, "wTotalLength");
    CHECK(usbh_cfg_valid(c, l), "SR9900 configuration valid");
    CHECK(!usbh_cfg_valid(c, 8), "too short");
    CHECK(!usbh_cfg_valid(c, l - 3), "last descriptor cut");
    u8 bad[sizeof(sr9900_cfg2)];
    memcpy(bad, c, l);
    bad[9 + 9] = 0;                              /* zero-length descriptor */
    CHECK(!usbh_cfg_valid(bad, l), "zero length descriptor");
    memcpy(bad, c, l);
    bad[1] = CZ_USB_DT_DEVICE;
    CHECK(!usbh_cfg_valid(bad, l), "not a configuration");
    CHECK(!usbh_cfg_valid(NULL, 9), "NULL");

    const cz_usb_intf_desc_t *i0 = usbh_cfg_find_intf(c, l, 0, 0);
    const cz_usb_intf_desc_t *i1a0 = usbh_cfg_find_intf(c, l, 1, 0);
    const cz_usb_intf_desc_t *i1a1 = usbh_cfg_find_intf(c, l, 1, 1);
    CHECK(i0 && i0->bInterfaceClass == 2 && i0->bInterfaceSubClass == 6, "IF0");
    CHECK(i1a0 && i1a0->bNumEndpoints == 0, "IF1 alt 0");
    CHECK(i1a1 && i1a1->bNumEndpoints == 2, "IF1 alt 1");
    CHECK(!usbh_cfg_find_intf(c, l, 1, 2) && !usbh_cfg_find_intf(c, l, 2, 0), "no IF1 alt 2 / IF2");

    /* endpoints belong to their own interface only */
    CHECK(!usbh_cfg_find_ep(c, l, i1a0, CZ_USB_EP_BULK, true), "IF1 alt 0 has no endpoints");
    const cz_usb_ep_desc_t *in = usbh_cfg_find_ep(c, l, i1a1, CZ_USB_EP_BULK, true);
    const cz_usb_ep_desc_t *out = usbh_cfg_find_ep(c, l, i1a1, CZ_USB_EP_BULK, false);
    const cz_usb_ep_desc_t *it = usbh_cfg_find_ep(c, l, i0, CZ_USB_EP_INTR, true);
    CHECK(in && in->bEndpointAddress == 0x81 && in->wMaxPacketSize == 512, "bulk IN");
    CHECK(out && out->bEndpointAddress == 0x02 && out->wMaxPacketSize == 512, "bulk OUT");
    CHECK(it && it->bEndpointAddress == 0x83 && it->wMaxPacketSize == 16 && it->bInterval == 8, "interrupt");
    CHECK(!usbh_cfg_find_ep(c, l, i0, CZ_USB_EP_BULK, true), "no bulk on IF0");
    CHECK(!usbh_cfg_find_ep(c, l, NULL, CZ_USB_EP_BULK, true), "NULL interface");

    int cs = 0;
    for (const u8 *d = usbh_cfg_next_desc(c, l, i0, CZ_USB_DT_CS_INTERFACE); d;
         d = usbh_cfg_next_desc(c, l, d, CZ_USB_DT_CS_INTERFACE))
        cs++;
    CHECK(cs == 3, "3 class descriptors on IF0 (%d)", cs);
    int intfs = 0;
    for (const u8 *d = usbh_cfg_next_desc(c, l, NULL, CZ_USB_DT_INTERFACE); d;
         d = usbh_cfg_next_desc(c, l, d, CZ_USB_DT_INTERFACE))
        intfs++;
    CHECK(intfs == 3, "3 interface descriptors (%d)", intfs);
    CHECK(usbh_cfg_find_ep_addr(c, l, 0x02) == out && usbh_cfg_find_ep_addr(c, l, 0x83) == it &&
              !usbh_cfg_find_ep_addr(c, l, 0x01),
          "endpoint by address");
    /* a walk never leaves the buffer, even when the last length lies */
    memcpy(bad, c, l);
    bad[l - 7] = 0x40;
    CHECK(!usbh_cfg_find_ep_addr(bad, l, 0x02), "walk stops at a descriptor past the end");
}

static void t_strings(void)
{
    char s[16];
    const u8 ok[] = { 10, 3, 'S', 0, 'R', 0, '9', 0, ' ', 0 };
    CHECK(usbh_string_to_ascii(ok, sizeof(ok), s, sizeof(s)) == 3 && !strcmp(s, "SR9"), "string '%s'", s);
    const u8 uni[] = { 6, 3, 0xE9, 0x00, 'x', 0x30 };
    CHECK(usbh_string_to_ascii(uni, sizeof(uni), s, sizeof(s)) == 2 && !strcmp(s, "??"), "non-ASCII '%s'", s);
    const u8 cut[] = { 40, 3, 'a', 0, 'b', 0 };
    CHECK(usbh_string_to_ascii(cut, sizeof(cut), s, sizeof(s)) == 2 && !strcmp(s, "ab"), "bLength > data");
    const u8 lng[] = { 12, 3, '1', 0, '2', 0, '3', 0, '4', 0, '5', 0 };
    CHECK(usbh_string_to_ascii(lng, sizeof(lng), s, 4) == 3 && !strcmp(s, "123"), "small buffer '%s'", s);
    const u8 odd[] = { 5, 3, 'a', 0, 'b' };
    CHECK(usbh_string_to_ascii(odd, sizeof(odd), s, sizeof(s)) == 1, "odd length");
    const u8 typ[] = { 4, 2, 'a', 0 };
    CHECK(usbh_string_to_ascii(typ, sizeof(typ), s, sizeof(s)) < 0 && !s[0], "wrong type");

    u8 m[6] = { 0 };
    CHECK(usbh_parse_mac("000EC6A1B2C3", m) == 0 && m[0] == 0x00 && m[2] == 0xC6 && m[5] == 0xC3, "MAC");
    CHECK(usbh_parse_mac("020ec6a1b2c3", m) == 0 && m[0] == 0x02 && m[1] == 0x0E, "lower case");
    CHECK(usbh_parse_mac("000000000000", m) < 0, "zero MAC");
    CHECK(usbh_parse_mac("010203040506", m) < 0, "multicast MAC");
    CHECK(usbh_parse_mac("000EC6A1B2C", m) < 0 && usbh_parse_mac("000EC6A1B2C30", m) < 0, "length");
    CHECK(usbh_parse_mac("000EC6A1B2G3", m) < 0 && usbh_parse_mac(NULL, m) < 0, "not hex");

    CHECK(usbh_hub_port_speed(0x0303) == CZ_USB_SPEED_LOW, "low speed");
    CHECK(usbh_hub_port_speed(0x0503) == CZ_USB_SPEED_HIGH, "high speed");
    CHECK(usbh_hub_port_speed(0x0103) == CZ_USB_SPEED_FULL, "full speed");
    CHECK(!strcmp(usbh_speed_name(CZ_USB_SPEED_HIGH), "high") && !strcmp(usbh_speed_name(9), "?"), "names");
}

/* ---- usbh_ecm.c on the SR9900A ------------------------------------------------------- */
static cz_usbh_dev_t dev;
static void *priv;

static void reset_world(void)
{
    for (int i = 0; i < MAXQ; i++)
        q[i] = NULL;
    memset(&dev, 0, sizeof(dev));
    dev.addr = 2;
    dev.speed = CZ_USB_SPEED_HIGH;
    dev.desc.idVendor = 0x0fe6;
    dev.desc.idProduct = 0x9900;
    dev.config = (u8 *)sr9900_cfg2;
    dev.config_len = sizeof(sr9900_cfg2);
    dev.config_value = 2;
    strcpy(dev.product, "SR9900");
    strcpy(dev.serial, "0123456789");
    priv = NULL;
    claimed_if = -1;
    set_if_calls = ctrl_calls = submits = submit_err = 0;
    link_calls = nd_rx = 0;
    link_up = false;
    waits = 0;
    wait_hook = NULL;
    mac_string = "000EC6A1B2C3";
}

static int probe(void)
{
    const cz_usb_intf_desc_t *i0 = cz_usbh_find_intf(&dev, 0, 0);
    return driver->probe(&dev, i0, &priv);
}

/* one TX transfer completes (the usbh-hc worker), freeing a buffer */
static void tx_done_one(void) { complete(0x02, 0, NULL, 1514); }

static const u8 n_link_up[8] = { 0xA1, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const u8 n_link_down[8] = { 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const u8 n_speed[16] = { 0xA1, 0x2A, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00,
                                0x00, 0xE1, 0xF5, 0x05, 0x00, 0xE1, 0xF5, 0x05 };   /* 100 Mbit/s */

static void t_ecm_bind(void)
{
    CHECK(ecm_init_hook() == 0 && driver && !strcmp(driver->name, "cdc-ecm"), "driver registered");
    CHECK(driver->match(&dev, cz_usbh_find_intf(&(cz_usbh_dev_t){ .config = (u8 *)sr9900_cfg2,
                                                                     .config_len = sizeof(sr9900_cfg2) },
                                                0, 0)),
          "matches the ECM control interface");
    CHECK(!driver->match(&dev, (const cz_usb_intf_desc_t *)sr9900_cfg1_if0), "not the vendor configuration");
    CHECK(!driver->match(&dev, (const cz_usb_intf_desc_t *)(sr9900_cfg2 + 48)), "not the data interface");

    reset_world();
    int a0 = allocs;
    CHECK(probe() == 0 && priv, "probe");
    CHECK(claimed_if == 1, "data interface claimed (%d)", claimed_if);
    CHECK(set_if_calls == 2 && set_if_last[0][0] == 1 && set_if_last[0][1] == 0 && set_if_last[1][0] == 1 &&
              set_if_last[1][1] == 1,
          "SET_INTERFACE 1/0 then 1/1");
    CHECK(ctrl_calls == 1 && ctrl_rt == 0x21 && ctrl_req == 0x43 && ctrl_value == 0x0E && ctrl_index == 0,
          "SET_ETHERNET_PACKET_FILTER %02x %02x %04x %u", ctrl_rt, ctrl_req, ctrl_value, ctrl_index);
    CHECK(nd_registers == 1 && netdev && !strcmp(netdev->name, "eth0") && netdev->wired && netdev->mtu == 1500,
          "netdev eth0");
    static const u8 mac[6] = { 0x00, 0x0E, 0xC6, 0xA1, 0xB2, 0xC3 };
    CHECK(!memcmp(netdev->mac, mac, 6), "MAC from string 3");
    CHECK(queued(0x81) == 2 && queued(0x83) == 1 && queued(0x02) == 0, "2 RX + notification queued");
    cz_usbh_xfer_t *rx = take(0x81);
    CHECK(rx && rx->type == CZ_USB_EP_BULK && rx->mps == 512 && rx->length == 2048, "RX transfer");
    submit_err = 0;
    CHECK(cz_usbh_submit(rx) == 0, "put back");
    cz_usbh_xfer_t *nx = take(0x83);
    CHECK(nx && nx->type == CZ_USB_EP_INTR && nx->mps == 16 && nx->length == 16, "notification transfer");
    cz_usbh_submit(nx);
    CHECK(!link_up && active_timers() == 1, "link unknown, guess timer");

    /* link up + speed: processed and polled again */
    complete(0x83, 0, n_link_up, 8);
    CHECK(link_up && link_calls == 1 && queued(0x83) == 1, "link up");
    complete(0x83, 0, n_speed, 16);
    CHECK(queued(0x83) == 1, "polled after the speed change");
    tty_out[0] = 0;
    usbh_ecm_status(NULL);
    CHECK(strstr(tty_out, "eth0: attached, link up (100 Mbit/s)") != NULL, "status: %s", tty_out);
    advance_ms(5000);
    CHECK(link_up && link_calls == 1, "no guess after a real notification");

    /* data path */
    u8 frame[1514];
    for (unsigned i = 0; i < sizeof(frame); i++)
        frame[i] = (u8)i;
    complete(0x81, 0, frame, 60);
    CHECK(nd_rx == 1 && nd_rx_len == 60 && queued(0x81) == 2, "RX frame, queued again");
    complete(0x81, 0, frame, 10);
    CHECK(nd_rx == 1 && queued(0x81) == 2, "runt ignored");
    CHECK(netdev->tx(netdev, frame, 42) == 0, "TX");
    cz_usbh_xfer_t *tx = q[0] && q[0]->ep == 0x02 ? q[0] : NULL;
    for (int i = 0; i < MAXQ && !tx; i++)
        if (q[i] && q[i]->ep == 0x02)
            tx = q[i];
    CHECK(tx && tx->length == 60 && tx->zero && tx->mps == 512 && !((u8 *)tx->buf)[59] &&
              ((u8 *)tx->buf)[41] == 41,
          "TX padded to 60 with ZLP flag");
    complete(0x02, 0, NULL, 60);
    int ok = 0;
    for (int i = 0; i < 8; i++)
        ok += netdev->tx(netdev, frame, 1514) == 0;
    CHECK(ok == 8 && queued(0x02) == 8 && waits == 0, "8 TX buffers in flight (%d)", ok);
    /* the 9th waits for a buffer: freed while it waits -> sent, not dropped */
    wait_hook = tx_done_one;
    CHECK(netdev->tx(netdev, frame, 1514) == 0 && waits == 1 && queued(0x02) == 8,
          "9th frame waited for a buffer (waits %d, queued %d)", waits, queued(0x02));
    /* nothing completes within TX_WAIT_MS: dropped with -EBUSY */
    u64 t_wait = now_us;
    CHECK(netdev->tx(netdev, frame, 1514) == -CZ_EBUSY && waits == 2, "dropped after the wait");
    CHECK(now_us - t_wait >= 50000 && now_us - t_wait < 60000, "waited %llu us",
          (unsigned long long)(now_us - t_wait));
    tty_out[0] = 0;
    usbh_ecm_status(NULL);
    CHECK(strstr(tty_out, "tx full 2 (dropped 1)") != NULL, "status: %s", tty_out);
    CHECK(netdev->tx(netdev, frame, 1600) < 0, "oversized frame");
    for (int i = 0; i < 8; i++)
        complete(0x02, 0, NULL, 1514);
    CHECK(netdev->tx(netdev, frame, 1514) == 0, "TX after completions");
    complete(0x02, 0, NULL, 1514);

    /* stalled bulk IN: CLEAR_FEATURE(HALT) on ep0, toggle reset, queued again */
    dev.toggle[1][1] = 1;
    complete(0x81, -CZ_EPIPE, NULL, 0);
    CHECK(queued(0x00) == 1 && queued(0x81) == 1, "clear halt queued");
    cz_usbh_xfer_t *cx = q[0];
    for (int i = 0; i < MAXQ; i++)
        if (q[i] && q[i]->ep == 0)
            cx = q[i];
    CHECK(cx->type == CZ_USB_EP_CONTROL && cx->setup.bmRequestType == 0x02 && cx->setup.bRequest == 1 &&
              cx->setup.wValue == 0 && cx->setup.wIndex == 0x81,
          "CLEAR_FEATURE(ENDPOINT_HALT) 0x81");
    complete(0x00, 0, NULL, 0);
    CHECK(dev.toggle[1][1] == 0 && queued(0x81) == 2, "toggle reset, RX queued again");

    /* other errors: retried later by a timer, not in a loop */
    complete(0x81, -CZ_EIO, NULL, 0);
    CHECK(queued(0x81) == 1, "not resubmitted at once");
    advance_ms(150);
    CHECK(queued(0x81) == 2, "resubmitted by the retry timer");

    /* link down */
    complete(0x83, 0, n_link_down, 8);
    CHECK(!link_up && link_calls == 2, "link down");

    /* unplug: everything completes -ESHUTDOWN, buffers freed */
    unplug(&dev, priv);
    CHECK(!link_up && link_calls == 2, "no extra link event");
    CHECK(allocs == a0 + 1, "buffers freed (%d allocations left, the slot stays)", allocs - a0);
    CHECK(netdev->tx(netdev, frame, 60) == -CZ_ENOTCONN, "TX after unplug");
    tty_out[0] = 0;
    usbh_ecm_status(NULL);
    CHECK(strstr(tty_out, "eth0: not attached, link down") != NULL, "status: %s", tty_out);
    advance_ms(5000);
    CHECK(active_timers() == 0, "no timers after unplug");

    /* the same adapter again: same slot, same netdev, registered once */
    reset_world();
    CHECK(probe() == 0 && nd_registers == 1 && !strcmp(netdev->name, "eth0"), "replug keeps eth0");
    unplug(&dev, priv);

    /* another adapter: eth1 */
    reset_world();
    mac_string = "000EC6000001";
    CHECK(probe() == 0 && nd_registers == 2 && !strcmp(netdev->name, "eth1"), "second adapter is eth1");
    unplug(&dev, priv);
}

static void t_ecm_notifications(void)
{
    /* no notification at all: link assumed up after 1 s */
    reset_world();
    CHECK(probe() == 0, "probe");
    advance_ms(999);
    CHECK(!link_up, "not yet");
    advance_ms(2);
    CHECK(link_up, "link assumed up after 1 s");
    unplug(&dev, priv);

    /* a status endpoint that answers every poll at once (QEMU's usb-net, the
     * SR9900A): every answer applied; after 4 in a row polled 50 ms later,
     * doubling to once a second; never a tight loop, never given up */
    reset_world();
    CHECK(probe() == 0, "probe");
    int subs = submits;
    for (int i = 0; i < 4; i++) {
        complete(0x83, 0, n_link_down, 8);            /* PHY still negotiating */
        CHECK(i == 3 ? queued(0x83) == 0 : queued(0x83) == 1, "eager answer %d: queued %d", i,
              queued(0x83));
    }
    CHECK(!link_up && active_timers() >= 1, "link down, next poll on a timer");
    u32 t_ms = 0;
    int polls = 0;
    while (t_ms < 10000) {                            /* 10 s of "link down" */
        advance_ms(10);
        t_ms += 10;
        if (queued(0x83)) {
            polls++;
            complete(0x83, 0, n_link_down, 8);
        }
    }
    CHECK(polls >= 8 && polls <= 16, "paced polls in 10 s: %d", polls);
    CHECK(!link_up, "still down");
    for (t_ms = 0; t_ms <= 1000 && !link_up; t_ms += 10) {
        advance_ms(10);
        if (queued(0x83))
            complete(0x83, 0, n_link_up, 8);          /* cable negotiated */
    }
    CHECK(link_up && t_ms <= 1000, "link up seen within 1 s (%u ms)", t_ms);
    for (t_ms = 0; t_ms <= 1000 && link_up; t_ms += 10) {
        advance_ms(10);
        if (queued(0x83))
            complete(0x83, 0, n_link_down, 8);        /* cable out */
    }
    CHECK(!link_up && t_ms <= 1000, "link down seen within 1 s (%u ms)", t_ms);
    CHECK(submits - subs < 40, "%d polls in all", submits - subs);
    /* junk: not applied, same pacing */
    static const u8 junk[8] = { 0x01, 0, 0, 0, 0, 0, 0, 0 };
    advance_ms(1000);
    if (queued(0x83))
        complete(0x83, 0, junk, 8);
    CHECK(!link_up && queued(0x83) == 0, "junk ignored, paced");
    /* an answer that took its time: back to polling at once */
    advance_ms(1000);
    CHECK(queued(0x83) == 1, "polled");
    advance_ms(5000);
    complete(0x83, 0, n_link_up, 8);
    CHECK(link_up && queued(0x83) == 1, "slow answer: polled again at once");
    unplug(&dev, priv);

    /* two notifications alternating on every poll: paced the same way */
    reset_world();
    CHECK(probe() == 0, "probe");
    polls = 0;
    for (t_ms = 0; t_ms < 10000; t_ms += 10) {
        if (queued(0x83)) {
            complete(0x83, 0, (polls & 1) ? (const u8 *)n_speed : n_link_up, (polls & 1) ? 16 : 8);
            polls++;
        }
        advance_ms(10);
    }
    CHECK(polls >= 8 && polls <= 20, "alternating notifications paced (%d polls in 10 s)", polls);
    CHECK(link_up, "link up from them");
    unplug(&dev, priv);

    /* a real adapter: a pair at each cable change, quiet in between */
    reset_world();
    CHECK(probe() == 0, "probe");
    for (int k = 0; k < 6; k++) {
        complete(0x83, 0, (k & 1) ? n_link_down : n_link_up, 8);
        if (!(k & 1))
            complete(0x83, 0, n_speed, 16);
        CHECK(queued(0x83) == 1 && link_up == !(k & 1), "cable change %d", k);
        advance_ms(30000);
    }
    unplug(&dev, priv);

    /* bad MAC string: a stable locally administered one */
    reset_world();
    mac_string = "000000000000";
    CHECK(probe() == 0, "probe with a zero MAC");
    u8 m1[6];
    memcpy(m1, netdev->mac, 6);
    CHECK((m1[0] & 3) == 2, "locally administered unicast %02x", m1[0]);
    unplug(&dev, priv);
    reset_world();
    mac_string = NULL;
    CHECK(probe() == 0 && !memcmp(netdev->mac, m1, 6), "same fallback MAC for the same adapter");
    unplug(&dev, priv);

    /* no union descriptor: not ours */
    reset_world();
    u8 nounion[sizeof(sr9900_cfg2)];
    memcpy(nounion, sr9900_cfg2, sizeof(nounion));
    nounion[18 + 5 + 2] = 0x07;                       /* union subtype -> something else */
    dev.config = nounion;
    CHECK(probe() == -CZ_ENODEV && queued(0x81) == 0, "no union: -ENODEV");
}

/* ---- HID report descriptors (usbh_hidparse.c) ------------------------------- */
static void put_bits(u8 *r, int bit, int size, u32 v)
{
    for (int b = 0; b < size; b++)
        if (v & (1u << b))
            r[(bit + b) >> 3] |= (u8)(1u << ((bit + b) & 7));
}

static void t_hid(void)
{
    /* QEMU's usb-mouse: 5 buttons, 3 pad bits, X Y wheel as 8-bit relative */
    static const u8 mouse[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
        0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x03,
        0x81, 0x06, 0xc0, 0xc0,
    };
    usbh_hid_ptr_t m;
    cz_pointer_report_t r;
    CHECK(usbh_hid_parse_pointer(mouse, sizeof(mouse), &m) == 0, "mouse parses");
    CHECK(!m.absolute && !m.uses_ids && m.x.bit == 8 && m.y.bit == 16 && m.wheel.bit == 24 && m.x.sign,
          "mouse layout x %u y %u wheel %u", m.x.bit, m.y.bit, m.wheel.bit);
    CHECK(m.btn[0].valid && m.btn[4].valid && !m.btn[5].valid && m.btn[1].bit == 1, "mouse buttons");
    CHECK(m.report_bits == 32 && m.max_report_bits == 32, "mouse report bits %u", m.report_bits);
    const u8 rep1[] = { 0x05, 0xFE, 0x03, 0xFF };     /* left + middle, dx -2, dy 3, wheel -1 */
    CHECK(usbh_hid_decode_pointer(&m, rep1, sizeof(rep1), &r), "mouse report");
    CHECK(r.buttons == (CZ_PTR_LEFT | CZ_PTR_MIDDLE) && r.dx == -2 && r.dy == 3 && r.wheel == -1 && !r.absolute,
          "mouse decode b %x dx %d dy %d w %d", r.buttons, r.dx, r.dy, r.wheel);
    const u8 rep_short[] = { 0x02, 0x01, 0x01 };      /* no wheel byte: wheel 0 */
    CHECK(usbh_hid_decode_pointer(&m, rep_short, sizeof(rep_short), &r) && r.buttons == CZ_PTR_RIGHT &&
          r.dx == 1 && r.wheel == 0, "short report");

    /* QEMU's usb-tablet: 3 buttons, X Y 16-bit absolute 0..32767, wheel */
    static const u8 tablet[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
        0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x35, 0x00, 0x46, 0xff, 0x7f,
        0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0x05, 0x01, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x35, 0x00,
        0x45, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0,
    };
    CHECK(usbh_hid_parse_pointer(tablet, sizeof(tablet), &m) == 0 && m.absolute && m.x.size == 16 &&
          m.x.lmax == 32767 && !m.x.sign && m.wheel.bit == 40, "tablet layout");
    const u8 rep2[] = { 0x01, 0xFF, 0x3F, 0x00, 0x40, 0x01 };   /* x 16383, y 16384, wheel 1 */
    CHECK(usbh_hid_decode_pointer(&m, rep2, sizeof(rep2), &r) && r.absolute && r.x == 16383 && r.y == 16384 &&
          r.buttons == CZ_PTR_LEFT && r.wheel == 1, "tablet decode x %u y %u", r.x, r.y);

    /* a combo receiver: keyboard (report 1), then a mouse (report 2) with 16
     * buttons, 12-bit X / Y, wheel and AC Pan */
    static const u8 combo[] = {
        0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xFF,
        0x00, 0x05, 0x07, 0x19, 0x00, 0x2A, 0xFF, 0x00, 0x81, 0x00, 0xC0,
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01,
        0x29, 0x10, 0x15, 0x00, 0x25, 0x01, 0x95, 0x10, 0x75, 0x01, 0x81, 0x02, 0x05, 0x01, 0x16, 0x01,
        0xF8, 0x26, 0xFF, 0x07, 0x75, 0x0C, 0x95, 0x02, 0x09, 0x30, 0x09, 0x31, 0x81, 0x06, 0x15, 0x81,
        0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06, 0x05, 0x0C, 0x0A, 0x38, 0x02, 0x95,
        0x01, 0x81, 0x06, 0xC0, 0xC0,
    };
    CHECK(usbh_hid_parse_pointer(combo, sizeof(combo), &m) == 0, "combo parses");
    CHECK(m.uses_ids && m.report_id == 2 && m.x.bit == 16 && m.x.size == 12 && m.y.bit == 28 && m.x.sign &&
              m.wheel.bit == 40 && m.pan.valid && m.pan.bit == 48 && m.report_bits == 56 &&
              m.max_report_bits == 56,                 /* the keyboard's: modifiers + 6 keys */
          "combo layout id %u x %u/%u y %u wheel %u pan %u bits %u", m.report_id, m.x.bit, m.x.size, m.y.bit,
          m.wheel.bit, m.pan.bit, m.report_bits);
    u8 rep3[8] = { 2 };
    put_bits(rep3 + 1, 1, 1, 1);                       /* button 2 (right) */
    put_bits(rep3 + 1, 16, 12, (u32)-5 & 0xFFF);
    put_bits(rep3 + 1, 28, 12, 300);
    put_bits(rep3 + 1, 40, 8, 2);
    put_bits(rep3 + 1, 48, 8, (u32)-1 & 0xFF);
    CHECK(usbh_hid_decode_pointer(&m, rep3, sizeof(rep3), &r) && r.buttons == CZ_PTR_RIGHT && r.dx == -5 &&
          r.dy == 300 && r.wheel == 2 && r.pan == -1, "combo decode b %x dx %d dy %d w %d p %d", r.buttons, r.dx,
          r.dy, r.wheel, r.pan);
    static const u8 vendor[] = { 0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, 0x75, 0x08, 0x95, 0x13,
                                 0x15, 0x00, 0x26, 0xFF, 0x00, 0x09, 0x01, 0x81, 0x02, 0xC0 };
    u8 combo2[sizeof(combo) + sizeof(vendor)];
    memcpy(combo2, combo, sizeof(combo));
    memcpy(combo2 + sizeof(combo), vendor, sizeof(vendor));
    usbh_hid_ptr_t m2;
    CHECK(usbh_hid_parse_pointer(combo2, sizeof(combo2), &m2) == 0 && m2.report_id == 2 && m2.report_bits == 56 &&
              m2.max_report_bits == 19 * 8, "a 19-byte vendor report: max %u bits", m2.max_report_bits);
    const u8 keys[9] = { 1, 0, 0, 4 };                 /* the keyboard's report: not ours */
    CHECK(!usbh_hid_decode_pointer(&m, keys, sizeof(keys), &r), "other report ignored");

    /* no pointer: a plain keyboard; broken descriptors */
    CHECK(usbh_hid_parse_pointer(combo, 43, &m) == -CZ_ENOENT, "keyboard only");
    CHECK(usbh_hid_parse_pointer(mouse, 7, &m) != 0, "cut in the middle of an item");
    CHECK(usbh_hid_parse_pointer(combo2, sizeof(combo2) - 2, &m) == 0 && m.report_id == 2,
          "a cut item after a complete pointer is ignored");

    /* boot protocol */
    usbh_hid_boot_mouse(&m);
    const u8 boot[] = { 0x02, 0x80, 0x7F };
    CHECK(usbh_hid_decode_pointer(&m, boot, sizeof(boot), &r) && r.buttons == CZ_PTR_RIGHT && r.dx == -128 &&
          r.dy == 127 && r.wheel == 0, "boot decode dx %d dy %d", r.dx, r.dy);
}

/* ---- HID keyboards (usbh_hidparse.c) ------------------------------------------ */
#define KU(id) (0x070000u | (id))
#define CU(id) (0x0C0000u | (id))
static struct { u32 usage; bool pressed; } kev[64];
static int nkev;
static void key_cb(u32 usage, bool pressed, void *arg)
{
    (void)arg;
    if (nkev < 64) {
        kev[nkev].usage = usage;
        kev[nkev].pressed = pressed;
        nkev++;
    }
}

static void t_hid_keys(void)
{
    /* the boot keyboard descriptor (HID 1.11 appendix B.1), as QEMU's usb-kbd
     * sends it: modifiers, a reserved byte, LEDs (5 + 3 padding), 6 keys */
    static const u8 bootkbd[] = {
        0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x75, 0x01, 0x95, 0x08, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7,
        0x15, 0x00, 0x25, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01,
        0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06,
        0x75, 0x08, 0x15, 0x00, 0x25, 0xff, 0x05, 0x07, 0x19, 0x00, 0x29, 0xff, 0x81, 0x00, 0xc0,
    };
    usbh_hid_keys_t k;
    usbh_hid_keystate_t st;
    usbh_hid_ptr_t m;
    CHECK(usbh_hid_parse_keys(bootkbd, sizeof(bootkbd), &k) == 0, "boot keyboard parses");
    CHECK(usbh_hid_parse_pointer(bootkbd, sizeof(bootkbd), &m) == -CZ_ENOENT, "no pointer in a keyboard");
    CHECK(k.n == 2 && k.keyboard && !k.uses_ids && !k.f[0].array && k.f[0].bit == 0 && k.f[0].count == 8 &&
              k.f[0].usage == KU(0xE0) && k.f[1].array && k.f[1].bit == 16 && k.f[1].count == 6 &&
              k.f[1].size == 8 && k.f[1].lmax == 255 && k.f[1].usage == KU(0),
          "boot layout: %u fields, f1 bit %u count %u lmax %d", k.n, k.f[1].bit, k.f[1].count, k.f[1].lmax);
    CHECK(k.max_report_bits == 64 && k.leds && k.led_bit[0] == 0 && k.led_bit[1] == 1 && k.led_bit[2] == 2 &&
              k.led_report_bits == 8, "boot LEDs: bits %u %u %u, report %u", k.led_bit[0], k.led_bit[1],
          k.led_bit[2], k.led_report_bits);
    usbh_hid_keys_t kb;
    usbh_hid_boot_keyboard(&kb);
    CHECK(kb.n == 2 && kb.f[0].bit == k.f[0].bit && kb.f[1].bit == k.f[1].bit && kb.f[1].count == 6 &&
              kb.max_report_bits == 64 && kb.leds && kb.led_report_bits == 8, "boot protocol layout = descriptor");

    memset(&st, 0, sizeof(st));
    nkev = 0;
    const u8 r1[8] = { 0x02, 0, 0x04 };                 /* left shift + a */
    CHECK(usbh_hid_keys_report(&k, &st, r1, 8, key_cb, NULL) && nkev == 2 && kev[0].usage == KU(0xE1) &&
              kev[0].pressed && kev[1].usage == KU(0x04) && kev[1].pressed, "shift first, then a (%d)", nkev);
    nkev = 0;
    const u8 r2[8] = { 0x00, 0, 0x04, 0x05 };           /* shift up, a held, b down */
    CHECK(usbh_hid_keys_report(&k, &st, r2, 8, key_cb, NULL) && nkev == 2 && kev[0].usage == KU(0xE1) &&
              !kev[0].pressed && kev[1].usage == KU(0x05) && kev[1].pressed, "shift released, b pressed");
    nkev = 0;
    const u8 roll[8] = { 0x00, 0, 1, 1, 1, 1, 1, 1 };   /* ErrorRollOver */
    CHECK(usbh_hid_keys_report(&k, &st, roll, 8, key_cb, NULL) && nkev == 0 && st.n == 2, "rollover: no change");
    const u8 r3[8] = { 0x10, 0, 0x05 };                 /* right ctrl down, a up */
    CHECK(usbh_hid_keys_report(&k, &st, r3, 8, key_cb, NULL) && nkev == 2 && kev[0].usage == KU(0x04) &&
              !kev[0].pressed && kev[1].usage == KU(0xE4) && kev[1].pressed, "a up, right ctrl down");
    nkev = 0;
    const u8 r4[8] = { 0x10, 0, 0x05, 0x05 };           /* the same key twice: once */
    CHECK(usbh_hid_keys_report(&k, &st, r4, 8, key_cb, NULL) && nkev == 0, "duplicate entry");
    const u8 r5[3] = { 0x10, 0, 0x05 };                 /* a short report: the rest is empty */
    CHECK(usbh_hid_keys_report(&k, &st, r5, 3, key_cb, NULL) && nkev == 0, "short report");
    usbh_hid_keys_release_all(&st, key_cb, NULL);
    CHECK(nkev == 2 && kev[0].usage == KU(0x05) && !kev[0].pressed && kev[1].usage == KU(0xE4) &&
              !kev[1].pressed && st.n == 0, "unplug: keys, then modifiers");
    u8 led[8];
    CHECK(usbh_hid_led_report(&k, 3, led, sizeof(led)) == 1 && led[0] == 3, "LED report: num + caps");
    CHECK(usbh_hid_led_report(&k, 4, led, sizeof(led)) == 1 && led[0] == 4, "LED report: scroll");

    /* the combo receiver above: its keyboard (report 1, no reserved byte) */
    static const u8 combo_kbd[] = {
        0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xFF,
        0x00, 0x05, 0x07, 0x19, 0x00, 0x2A, 0xFF, 0x00, 0x81, 0x00, 0xC0,
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01,
        0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x05, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
        0xC0, 0xC0,
    };
    CHECK(usbh_hid_parse_keys(combo_kbd, sizeof(combo_kbd), &k) == 0 && k.uses_ids && k.n == 2 &&
              k.f[0].report_id == 1 && k.f[1].bit == 8 && k.f[1].report_id == 1 && !k.leds &&
              k.max_report_bits == 56, "combo keyboard: bits %u", k.max_report_bits);
    CHECK(usbh_hid_parse_pointer(combo_kbd, sizeof(combo_kbd), &m) == 0 && m.report_id == 2, "and its mouse");
    memset(&st, 0, sizeof(st));
    nkev = 0;
    const u8 c1[8] = { 1, 0x01, 0x06 };                 /* ctrl + c */
    CHECK(usbh_hid_keys_report(&k, &st, c1, 8, key_cb, NULL) && nkev == 2 && kev[1].usage == KU(0x06),
          "combo: ctrl+c");
    nkev = 0;
    const u8 c2[4] = { 2, 0x01, 0x05, 0xFB };           /* the mouse's report */
    CHECK(!usbh_hid_keys_report(&k, &st, c2, 4, key_cb, NULL) && nkev == 0 && st.n == 2, "mouse report: not keys");
    CHECK(usbh_hid_led_report(&k, 3, led, sizeof(led)) == 0, "no LEDs: no report");

    /* an n-key rollover keyboard (report 1: modifiers + a 120-key bitmap,
     * LEDs), consumer keys as an array (report 3) and as bits (report 4) */
    static const u8 nkro[] = {
        0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x19, 0x00, 0x29, 0x77, 0x95, 0x78, 0x81, 0x02,
        0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x95, 0x05, 0x91, 0x02, 0x95, 0x03, 0x91, 0x01, 0xC0,
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, 0x15, 0x00, 0x26, 0x9C, 0x02, 0x19, 0x00, 0x2A,
        0x9C, 0x02, 0x75, 0x10, 0x95, 0x02, 0x81, 0x00, 0xC0,
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x04, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04,
        0x09, 0xE9, 0x09, 0xEA, 0x09, 0xE2, 0x09, 0xCD, 0x81, 0x02, 0x95, 0x04, 0x81, 0x01, 0xC0,
    };
    CHECK(usbh_hid_parse_keys(nkro, sizeof(nkro), &k) == 0, "nkro parses");
    /* the consumer bits: Vol+ Vol- (consecutive usages: one field), Mute, Play/Pause */
    CHECK(k.uses_ids && k.keyboard && k.n == 6 && k.f[1].bit == 8 && k.f[1].count == 120 && !k.f[1].array &&
              k.f[2].report_id == 3 && k.f[2].array && k.f[2].size == 16 && k.f[2].lmax == 0x29C &&
              k.f[3].report_id == 4 && k.f[3].usage == CU(0xE9) && k.f[3].count == 2 &&
              k.f[4].usage == CU(0xE2) && k.f[4].bit == 2 && k.f[5].usage == CU(0xCD) && k.f[5].bit == 3,
          "nkro fields: n %u f1 %u/%u f2 id %u", k.n, k.f[1].bit, k.f[1].count, k.f[2].report_id);
    CHECK(k.max_report_bits == 128 && k.leds && k.led_id == 1 && k.led_bit[1] == 1 && k.led_report_bits == 8,
          "nkro: report bits %u, LEDs id %u", k.max_report_bits, k.led_id);
    memset(&st, 0, sizeof(st));
    nkev = 0;
    u8 n1[17] = { 1 };
    put_bits(n1 + 1, 8 + 0x04, 1, 1);                   /* a */
    put_bits(n1 + 1, 8 + 0x2C, 1, 1);                   /* space */
    put_bits(n1 + 1, 8 + 0x50, 1, 1);                   /* left */
    put_bits(n1 + 1, 1, 1, 1);                          /* left shift */
    CHECK(usbh_hid_keys_report(&k, &st, n1, 17, key_cb, NULL) && nkev == 4 && kev[0].usage == KU(0xE1) &&
              kev[1].usage == KU(0x04) && kev[2].usage == KU(0x2C) && kev[3].usage == KU(0x50),
          "nkro bitmap: %d keys", nkev);
    nkev = 0;
    const u8 v1[5] = { 3, 0xE9, 0x00, 0xCD, 0x00 };     /* volume up + play/pause */
    CHECK(usbh_hid_keys_report(&k, &st, v1, 5, key_cb, NULL) && nkev == 2 && kev[0].usage == CU(0xE9) &&
              kev[1].usage == CU(0xCD) && st.n == 6, "consumer array");
    nkev = 0;
    const u8 v2[5] = { 3, 0, 0, 0, 0 };
    CHECK(usbh_hid_keys_report(&k, &st, v2, 5, key_cb, NULL) && nkev == 2 && !kev[0].pressed && st.n == 4,
          "consumer array released; the keyboard's keys stay");
    nkev = 0;
    const u8 b1[2] = { 4, 0x04 };                       /* mute bit */
    CHECK(usbh_hid_keys_report(&k, &st, b1, 2, key_cb, NULL) && nkev == 1 && kev[0].usage == CU(0xE2) &&
              kev[0].pressed, "consumer bits: mute");
    CHECK(usbh_hid_led_report(&k, 2, led, sizeof(led)) == 2 && led[0] == 1 && led[1] == 2, "LED report with an ID");

    /* nothing to type: a mouse, a vendor page; a cut descriptor */
    static const u8 mouse_only[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
        0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
        0x05, 0x0C, 0x0A, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0,
    };
    CHECK(usbh_hid_parse_keys(mouse_only, sizeof(mouse_only), &k) == -CZ_ENOENT, "a mouse has no keys (AC Pan)");
    CHECK(usbh_hid_parse_keys(bootkbd, 15, &k) == -CZ_EINVAL, "cut before any key");
    CHECK(usbh_hid_parse_keys(nkro, sizeof(nkro) - 3, &k) == 0 && k.n >= 3, "a cut tail after keys");
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    t_descriptors();
    t_strings();
    t_ecm_bind();
    t_ecm_notifications();
    t_hid();
    t_hid_keys();
    printf("usb_host: %d checks, %d failed\n", n_checks, n_fail);
    return n_fail ? 1 : 0;
}
