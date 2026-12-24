/* USB serial console: CDC ACM function with a shell session (cz/usb_console.h).
 *
 * Interfaces: 0 = communication (CDC ACM, one interrupt IN endpoint for
 * SERIAL_STATE notifications), 1 = data (bulk IN 0x81 / bulk OUT 0x01).
 * Device class 0x02 so that macOS, Linux and Windows 10+ bind their own
 * drivers without an INF / IAD.
 *
 * Data path: one OUT request (4 KiB) is kept queued while the RX ring has
 * room (flow control = NAK until the shell reads); output goes through a TX
 * ring drained by one IN request of up to 4 KiB (+ ZLP on exact multiples of
 * maxpacket so the host read returns).  Writers block up to 2 s when the
 * ring is full, then drop: a host that stops reading cannot wedge the shell.
 *
 * Sessions: DTR on (or the first byte received) starts "usbsh", a shell on a
 * per-session tty; DTR off / reset / unplug closes it (its reads return
 * -CZ_ECLOSED, output is dropped).  A session whose command never returns
 * is left behind; the next open gets a new one.  DTR on also throws away
 * output the last session left unread and cancels its IN request, so every
 * session starts with a fresh one: once (2026-12-20, run 22) the console's
 * output stopped for good while commands still ran - an IN request that
 * never completed would do exactly that, and a re-open now recovers.
 *
 * Threading: gadget callbacks and request completions run on the UDC worker
 * thread; the tty functions on shell threads.  Single core, cooperative
 * scheduling: the ring indices are only touched with IRQs masked; requests
 * may be queued from either thread (the UDC defers completions to its
 * worker, see cz/usb_udc.h). */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/usb_udc.h>
#include <cz/usb_console.h>
#include <string.h>
#include <stdio.h>
#include "usb_priv.h"

extern int cz_mbox_get_board_serial(u64 *serial) CZ_WEAK;

#define TAG      "usbcon"
#define RX_RING  16384u           /* powers of two */
#define TX_RING  16384u
#define RX_REQ   4096u
#define TX_REQ   4096u
#define TX_BLOCK_MS 2000
#define NOTIFY_MPS 16

/* CDC class requests / notifications */
#define CDC_SET_LINE_CODING        0x20
#define CDC_GET_LINE_CODING        0x21
#define CDC_SET_CONTROL_LINE_STATE 0x22
#define CDC_SEND_BREAK             0x23
#define CDC_NOTIFY_SERIAL_STATE    0x20
#define CTL_DTR 1u

typedef struct sess {
    cz_tty_t tty;                 /* first: tests cast the thread argument to it */
    volatile bool closed;
    bool warned;                  /* "host not reading" logged */
} sess_t;

static struct {
    cz_mutex_t lock;              /* start / stop / pause / resume (zero = valid) */
    bool running, wanted, paused;
    volatile bool enabled;        /* endpoints up (configured) */
    volatile bool open;           /* host program has the port */
    int  speed;
    u16  ctl;                     /* SET_CONTROL_LINE_STATE bits */
    u8   line[7];                 /* line coding */
    /* rings */
    u8  *rx_ring, *tx_ring;
    volatile u32 rx_head, rx_tail, tx_head, tx_tail;
    /* requests */
    cz_usb_req_t rx_req, tx_req, ep0_req, ntf_req;
    u8  *rx_buf, *tx_buf, *ep0_buf, *ntf_buf;
    volatile bool rx_busy, tx_busy, ntf_busy;
    u32  tx_gen;                  /* bumped when queued output is thrown away */
    u32  tx_req_gen;              /* tx_gen of the IN request in flight */
    u64  tx_since_ms;             /* when it was queued */
    cz_waitq_t rx_wq, tx_wq;
    /* sessions */
    sess_t *cur;
    cz_usb_console_info_t info;
} a = {
    .line = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 },   /* 115200 8N1 */
};

static inline u32 rx_used(void) { return a.rx_head - a.rx_tail; }
static inline u32 tx_used(void) { return a.tx_head - a.tx_tail; }

/* --------------------------------------------------------------- descriptors */
static void put16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

static int acm_ifdesc(u8 *b, int max, int speed)
{
    static const int len = 9 + 5 + 5 + 4 + 5 + 7 + 9 + 7 + 7;
    if (max < len)
        return -1;
    u16 mps = speed == CZ_USB_SPEED_HIGH ? 512 : 64;
    u8 *p = b;
    /* interface 0: communication, ACM, AT commands (common for CDC serial) */
    *p++ = 9; *p++ = USB_DT_INTERFACE; *p++ = 0; *p++ = 0; *p++ = 1;
    *p++ = 0x02; *p++ = 0x02; *p++ = 0x01; *p++ = 0;
    /* functional descriptors: header 1.10, call management (none, data if 1),
     * ACM (line coding + control line state + serial state), union 0 -> 1 */
    *p++ = 5; *p++ = 0x24; *p++ = 0x00; put16(p, 0x0110); p += 2;
    *p++ = 5; *p++ = 0x24; *p++ = 0x01; *p++ = 0x00; *p++ = 1;
    *p++ = 4; *p++ = 0x24; *p++ = 0x02; *p++ = 0x02;
    *p++ = 5; *p++ = 0x24; *p++ = 0x06; *p++ = 0; *p++ = 1;
    /* notification endpoint: interrupt IN, 16 ms */
    *p++ = 7; *p++ = USB_DT_ENDPOINT; *p++ = USBG_EP_NOTIFY; *p++ = CZ_USB_EP_INTR;
    put16(p, NOTIFY_MPS); p += 2;
    *p++ = speed == CZ_USB_SPEED_HIGH ? 8 : 16;    /* HS: 2^(8-1) microframes */
    /* interface 1: data */
    *p++ = 9; *p++ = USB_DT_INTERFACE; *p++ = 1; *p++ = 0; *p++ = 2;
    *p++ = 0x0A; *p++ = 0x00; *p++ = 0x00; *p++ = 0;
    *p++ = 7; *p++ = USB_DT_ENDPOINT; *p++ = USBG_EP_IN; *p++ = CZ_USB_EP_BULK;
    put16(p, mps); p += 2; *p++ = 0;
    *p++ = 7; *p++ = USB_DT_ENDPOINT; *p++ = USBG_EP_OUT; *p++ = CZ_USB_EP_BULK;
    put16(p, mps); p += 2; *p++ = 0;
    return (int)(p - b);
}

/* ------------------------------------------------------------------ data path */
static void rx_complete(cz_usb_req_t *r);
static void tx_complete(cz_usb_req_t *r);

static void rx_kick(void)
{
    cz_irqflags_t f = cz_irq_save();
    bool go = a.enabled && !a.rx_busy && RX_RING - rx_used() >= RX_REQ;
    if (go)
        a.rx_busy = true;
    cz_irq_restore(f);
    if (!go)
        return;
    memset(&a.rx_req, 0, sizeof(a.rx_req));
    a.rx_req.buf = a.rx_buf;
    a.rx_req.length = RX_REQ;
    a.rx_req.complete = rx_complete;
    if (cz_udc_ep_queue(USBG_EP_OUT, &a.rx_req))
        a.rx_busy = false;
}

static void tx_kick(void)
{
    cz_irqflags_t f = cz_irq_save();
    u32 n = tx_used();
    bool go = a.enabled && !a.tx_busy && n;
    if (go) {
        a.tx_busy = true;
        a.tx_req_gen = a.tx_gen;
        a.tx_since_ms = cz_time_ms();
        if (n > TX_REQ)
            n = TX_REQ;
        for (u32 i = 0; i < n; i++)
            a.tx_buf[i] = a.tx_ring[(a.tx_tail + i) & (TX_RING - 1)];
    }
    cz_irq_restore(f);
    if (!go)
        return;
    memset(&a.tx_req, 0, sizeof(a.tx_req));
    a.tx_req.buf = a.tx_buf;
    a.tx_req.length = n;
    a.tx_req.zero = true;
    a.tx_req.complete = tx_complete;
    if (cz_udc_ep_queue(USBG_EP_IN, &a.tx_req))
        a.tx_busy = false;
}

static void ntf_done(cz_usb_req_t *r) { (void)r; a.ntf_busy = false; }

static void notify_serial_state(void)
{
    if (!a.enabled || a.ntf_busy)
        return;
    u8 *p = a.ntf_buf;
    p[0] = 0xA1; p[1] = CDC_NOTIFY_SERIAL_STATE;
    put16(p + 2, 0); put16(p + 4, 0); put16(p + 6, 2);
    put16(p + 8, 0x0003);                 /* DCD + DSR */
    memset(&a.ntf_req, 0, sizeof(a.ntf_req));
    a.ntf_req.buf = p;
    a.ntf_req.length = 10;
    a.ntf_req.complete = ntf_done;
    a.ntf_busy = true;
    if (cz_udc_ep_queue(USBG_EP_NOTIFY, &a.ntf_req))
        a.ntf_busy = false;
}

/* DTR on: drop what the last session left unread and cancel its IN request
 * (its completion then leaves the ring alone: tx_gen moved on). */
static void tx_flush_stale(void)
{
    cz_irqflags_t f = cz_irq_save();
    u32 stale = a.tx_head - a.tx_tail;
    a.tx_tail = a.tx_head;
    a.tx_gen++;
    bool busy = a.tx_busy;
    cz_irq_restore(f);
    a.info.tx_dropped += stale;
    if (!busy)
        return;
    CZ_LOGD(TAG, "port open: dropped %u bytes of unread output (IN request pending %llu ms)", (unsigned)stale,
            (unsigned long long)(cz_time_ms() - a.tx_since_ms));
    cz_udc_ep_dequeue(USBG_EP_IN, &a.tx_req);
}

/* ------------------------------------------------------------------ sessions */
static int  stty_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms);
static int  stty_write(cz_tty_t *t, const void *buf, size_t n);
static void stty_size(cz_tty_t *t, int *cols, int *rows) { (void)t; *cols = 100; *rows = 30; }

static void session_thread(void *arg)
{
    sess_t *s = arg;
    cz_shell_run(&s->tty);        /* until exit / closed (releases the tty) */
    cz_irqflags_t f = cz_irq_save();
    if (a.cur == s)
        a.cur = NULL;             /* `exit`: the next byte / DTR opens a new one */
    cz_irq_restore(f);
    if (!s->closed)
        CZ_LOGI(TAG, "shell session ended (exit)");
    cz_free(s);
}

/* Close the running session (its shell thread ends on its next read). */
static void session_close(const char *why)
{
    cz_irqflags_t f = cz_irq_save();
    sess_t *s = a.cur;
    a.cur = NULL;
    bool was_open = a.open;
    a.open = false;
    if (s) {
        s->closed = true;
        cz_tty_signal_input(&s->tty);
    }
    cz_irq_restore(f);
    if (s || was_open)
        CZ_LOGI(TAG, "port closed (%s)", why);
    cz_waitq_wake_all(&a.rx_wq);
    cz_waitq_wake_all(&a.tx_wq);
}

static void session_open(void)
{
    cz_irqflags_t f = cz_irq_save();
    bool have = a.cur != NULL;
    a.open = true;
    cz_irq_restore(f);
    if (have)
        return;
    sess_t *s = cz_calloc(1, sizeof(*s));
    if (!s)
        return;
    s->tty = (cz_tty_t){ .read = stty_read, .write = stty_write, .get_size = stty_size, .priv = s };
    f = cz_irq_save();
    a.cur = s;
    cz_irq_restore(f);
    a.info.sessions++;
    CZ_LOGI(TAG, "port open: shell session %u", (unsigned)a.info.sessions);
    if (!cz_thread_create("usbsh", session_thread, s, 64 * 1024, CZ_PRIO_NORMAL)) {
        CZ_LOGE(TAG, "no memory for a shell session");
        f = cz_irq_save();
        a.cur = NULL;
        cz_irq_restore(f);
        cz_free(s);
    }
}

static int stty_read(cz_tty_t *t, void *buf, size_t n, int timeout_ms)
{
    sess_t *s = t->priv;
    for (;;) {
        if (s->closed)
            return -CZ_ECLOSED;
        cz_irqflags_t f = cz_irq_save();
        u32 avail = rx_used();
        u32 k = avail < n ? avail : (u32)n;
        for (u32 i = 0; i < k; i++)
            ((u8 *)buf)[i] = a.rx_ring[(a.rx_tail + i) & (RX_RING - 1)];
        a.rx_tail += k;
        cz_irq_restore(f);
        if (k) {
            rx_kick();            /* room again: accept more from the host */
            return (int)k;
        }
        if (timeout_ms == 0)
            return 0;
        if (cz_wait_event(&a.rx_wq, rx_used() || s->closed, timeout_ms) == -CZ_ETIMEDOUT)
            return 0;
    }
}

static int stty_write(cz_tty_t *t, const void *buf, size_t n)
{
    sess_t *s = t->priv;
    const u8 *p = buf;
    size_t left = n;
    bool retried = false;
    while (left) {
        if (s->closed || !a.enabled) {
            a.info.tx_dropped += (u32)left;
            break;
        }
        cz_irqflags_t f = cz_irq_save();
        u32 room = TX_RING - tx_used();
        u32 k = room < left ? room : (u32)left;
        for (u32 i = 0; i < k; i++)
            a.tx_ring[(a.tx_head + i) & (TX_RING - 1)] = p[i];
        a.tx_head += k;
        cz_irq_restore(f);
        p += k;
        left -= k;
        tx_kick();
        if (left && cz_wait_event(&a.tx_wq, TX_RING - tx_used() > 0 || s->closed || !a.enabled,
                                  TX_BLOCK_MS) == -CZ_ETIMEDOUT) {
            /* An IN transfer can get lost in the controller (seen when the
             * firmware leaves its boot turbo, ~10 s after power-on: the ARM,
             * SDRAM and voltage change under a running transfer), and then
             * nothing would complete again.  Cancel it once and send the
             * rest again; only if that does not move either, the host is
             * not reading and the output is dropped. */
            if (!retried && a.tx_busy) {
                retried = true;
                a.info.tx_restarts++;
                CZ_LOGW(TAG, "tx stalled %u ms: restarting the IN transfer (queued %u)",
                        (unsigned)TX_BLOCK_MS, (unsigned)tx_used());
                cz_udc_ep_dequeue(USBG_EP_IN, &a.tx_req);
                tx_kick();
                continue;
            }
            a.info.tx_dropped += (u32)left;       /* host not reading */
            if (!s->warned && !s->closed) {
                s->warned = true;
                CZ_LOGW(TAG, "output dropped: the host has not read for %llu ms (IN request %s)",
                        (unsigned long long)(cz_time_ms() - a.tx_since_ms), a.tx_busy ? "pending" : "idle");
            }
            break;
        }
        retried = false;
    }
    return (int)n;
}

/* ------------------------------------------------------------ completions */
static void rx_complete(cz_usb_req_t *r)
{
    a.rx_busy = false;
    if (r->status) {
        if (r->status != -CZ_ESHUTDOWN)
            CZ_LOGW(TAG, "rx error %d", r->status);
        if (r->status == -CZ_ESHUTDOWN || !a.enabled)
            return;
    } else if (r->actual) {
        cz_irqflags_t f = cz_irq_save();
        u32 room = RX_RING - rx_used(), k = r->actual < room ? r->actual : room;
        for (u32 i = 0; i < k; i++)
            a.rx_ring[(a.rx_head + i) & (RX_RING - 1)] = a.rx_buf[i];
        a.rx_head += k;
        cz_irq_restore(f);
        a.info.rx_bytes += k;
        if (!a.cur)
            session_open();       /* a host that never raises DTR */
        if (a.cur) cz_tty_signal_input(&a.cur->tty);
        cz_waitq_wake_all(&a.rx_wq);
    }
    rx_kick();
}

static void tx_complete(cz_usb_req_t *r)
{
    cz_irqflags_t f = cz_irq_save();
    a.tx_busy = false;
    const bool resend = r->status == -CZ_ECANCELED;   /* stalled transfer cancelled */
    bool current = a.tx_req_gen == a.tx_gen;      /* not thrown away by tx_flush_stale */
    if (current && (r->status == 0 || resend))
        a.tx_tail += r->actual;
    else if (current)
        a.tx_tail = a.tx_head;    /* endpoint went away: drop what was queued */
    cz_irq_restore(f);
    if (r->status == 0 || resend)
        a.info.tx_bytes += r->actual;
    cz_waitq_wake_all(&a.tx_wq);
    if (r->status == 0 || r->status == -CZ_ECANCELED)
        tx_kick();
}

static void ep0_out_done(cz_usb_req_t *r)
{
    if (r->status == 0 && r->actual >= 7) {
        memcpy(a.line, a.ep0_buf, 7);
        a.info.baud = (u32)a.line[0] | (u32)a.line[1] << 8 | (u32)a.line[2] << 16 | (u32)a.line[3] << 24;
    }
}

/* ------------------------------------------------------------ function ops */
static void f_enable(int speed, u16 maxpacket)
{
    (void)maxpacket;
    cz_irqflags_t f = cz_irq_save();
    a.rx_head = a.rx_tail = 0;
    a.tx_head = a.tx_tail = 0;
    a.rx_busy = a.tx_busy = a.ntf_busy = false;
    a.speed = speed;
    a.enabled = true;
    cz_irq_restore(f);
    a.info.configured = true;
    a.info.speed = speed;
    CZ_LOGI(TAG, "configured (%s speed)", speed == CZ_USB_SPEED_HIGH ? "high" : "full");
    rx_kick();
}

static void f_disable(bool host_released)
{
    (void)host_released;
    a.enabled = false;
    a.info.configured = false;
    session_close("deconfigured");
}

static int f_setup(const cz_usb_setup_t *s)
{
    if ((s->wIndex & 0xFF) != 0)
        return -1;                        /* class requests go to interface 0 */
    switch (s->bRequest) {
    case CDC_SET_LINE_CODING:
        if (s->bmRequestType != 0x21 || s->wLength != 7)
            return -1;
        memset(&a.ep0_req, 0, sizeof(a.ep0_req));
        a.ep0_req.buf = a.ep0_buf;
        a.ep0_req.length = 7;
        a.ep0_req.complete = ep0_out_done;
        return cz_udc_ep_queue(0x00, &a.ep0_req) ? -1 : 0;
    case CDC_GET_LINE_CODING:
        if (s->bmRequestType != 0xA1 || s->wLength < 1)
            return -1;
        return usbg_ep0_reply(a.line, 7, s->wLength) ? -1 : 0;
    case CDC_SET_CONTROL_LINE_STATE: {
        if (s->bmRequestType != 0x21 || s->wLength)
            return -1;
        bool was = a.ctl & CTL_DTR, now = s->wValue & CTL_DTR;
        a.ctl = s->wValue;
        if (now && !was) {
            tx_flush_stale();
            session_open();
            notify_serial_state();
        } else if (!now && was) {
            session_close("DTR off");
        }
        return 0;
    }
    case CDC_SEND_BREAK:
        return s->bmRequestType == 0x21 && !s->wLength ? 0 : -1;
    default:
        return -1;
    }
}

static bool f_may_clear_halt(u8 ep) { (void)ep; return true; }

static void f_event(int ev, int speed)
{
    (void)speed;
    if (ev == USBG_EV_RESET || ev == USBG_EV_DISCONNECT) {
        a.ctl = 0;
        a.enabled = false;
        a.info.configured = false;
        session_close(ev == USBG_EV_RESET ? "bus reset" : "unplugged");
    }
}

const usbg_func_t usb_acm_func = {
    .cls = 0x0A, .subcls = 0, .proto = 0,         /* unused: ifdesc() */
    .enable = f_enable,
    .disable = f_disable,
    .setup = f_setup,
    .may_clear_halt = f_may_clear_halt,
    .event = f_event,
    .dev_cls = 0x02, .dev_subcls = 0, .dev_proto = 0,
    .n_ifaces = 2,
    .ifdesc = acm_ifdesc,
    .intr_ep = USBG_EP_NOTIFY,
    .intr_mps = NOTIFY_MPS,
};

/* --------------------------------------------------------------- public API */
static void lock(void) { cz_mutex_lock(&a.lock); }
static void unlock(void) { cz_mutex_unlock(&a.lock); }

static bool alloc_bufs(void)
{
    if (!a.rx_ring) {
        a.rx_ring = cz_malloc(RX_RING);
        a.tx_ring = cz_malloc(TX_RING);
        a.rx_buf = cz_memalign(64, RX_REQ);
        a.tx_buf = cz_memalign(64, TX_REQ);
        a.ep0_buf = cz_memalign(64, 64);
        a.ntf_buf = cz_memalign(64, 64);
    }
    return a.rx_ring && a.tx_ring && a.rx_buf && a.tx_buf && a.ep0_buf && a.ntf_buf;
}

static int start_locked(void)
{
    if (!cz_udc_present())
        return -CZ_ENODEV;
    if (!alloc_bufs())
        return -CZ_ENOMEM;
    char serial[24] = "CZ0000000001";
    u64 sn = 0;
    if (cz_mbox_get_board_serial && cz_mbox_get_board_serial(&sn) == 0 && sn)
        snprintf(serial, sizeof(serial), "CZ%010llX", (unsigned long long)(sn & 0xFFFFFFFFFFull));
    a.ctl = 0;
    int r = usbg_start(&usb_acm_func, serial);
    if (r)
        return r;
    a.running = true;
    a.info.running = true;
    CZ_LOGI(TAG, "USB serial console on (serial %s)", serial);
    return 0;
}

static void stop_locked(const char *why)
{
    if (!a.running)
        return;
    usbg_stop();                  /* completes every request, no more callbacks */
    a.enabled = false;
    a.running = false;
    a.info.running = false;
    a.info.configured = false;
    session_close(why);
}

static void console_pause(void);
static void console_resume(void);
static void port_hook(bool taken);

int cz_usb_console_start(void)
{
    lock();
    usbg_port_hook = port_hook;
    a.wanted = true;
    int r = 0;
    if (!a.running && !a.paused)
        r = start_locked();
    unlock();
    if (r)
        CZ_LOGW(TAG, "cannot start the USB serial console: %d", r);
    return r;
}

void cz_usb_console_stop(void)
{
    lock();
    a.wanted = false;
    a.paused = false;
    a.info.paused = false;
    stop_locked("console off");
    unlock();
}

int cz_usb_console_info(cz_usb_console_info_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    *out = a.info;
    out->open = a.open;
    return 0;
}

/* The USB drive (msc.c) takes the port over and gives it back. */
static void console_pause(void)
{
    lock();
    if (a.running) {
        stop_locked("USB drive");
        a.paused = true;
        a.info.paused = true;
    }
    unlock();
}

static void console_resume(void)
{
    lock();
    if (a.paused) {
        a.paused = false;
        a.info.paused = false;
        if (a.wanted && !a.running)
            start_locked();
    }
    unlock();
}

static void port_hook(bool taken)
{
    if (taken)
        console_pause();
    else
        console_resume();
}

/* usb.console=1: start after boot (the controller power-up takes ~50 ms:
 * not on the boot path). */
static void autostart_thread(void *arg)
{
    (void)arg;
    cz_usb_console_start();
}

static int usbcon_boot(void)
{
    if (cz_setting_get_int("usb.console", 0) && cz_udc_present())
        cz_thread_create("usbcon", autostart_thread, NULL, 8192, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(usbcon_boot, CZ_INIT_APP);
