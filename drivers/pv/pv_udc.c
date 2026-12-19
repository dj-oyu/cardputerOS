/* Paravirtual USB device controller ("pv") for the emulator (CZPV_F_USB).
 *
 * The guest is the USB device, tools/emu/usbhost.py on the host is the PC.
 * Messages travel over two byte rings (struct czpv_usb, include/cz/pv.h):
 * transfer-level data with USB short-packet rules, credit-based bulk OUT and
 * token-based bulk IN, so the gadget sees the same request semantics as on
 * the DWC2.  Protocol: docs/modules/usb.md.
 *
 * Threading (cz/usb_udc.h): a worker thread exists only while started.  It
 * reads host messages, moves data between the rings and the requests and
 * calls every gadget callback.  cz_udc_* calls from any thread only queue
 * work and wake it.  Polling: a 10 ms timer wakes the worker when the host
 * wrote something; after activity the worker polls every 100 us for 50 ms
 * (no doorbell interrupt in the PV window).  Nothing runs while stopped.  */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mmio.h>
#include <cz/pv_guest.h>
#include <cz/usb_udc.h>
#include <string.h>

#define TAG        "pv-udc"
#define NEP        16
#define HOT_US     50000           /* fast polling after activity          */
#define HOT_SLEEP  100             /* us between polls while hot            */
#define CTRL_MAX   4096            /* control OUT data stage                */
#define PV_USB     ((volatile struct czpv_usb *)cz_pv(CZPV_OFF_USB))

#define RQ_TAG(r)      ((r)->udc_priv[0])   /* OUT credit tag, 0 = not announced */
#define RQ_FLAGS(r)    ((r)->udc_priv[1])
#define RQF_ZLP_OWED   1u
#define RQF_EP0_OUT    2u

typedef struct {
    bool enabled, halted;
    int  type;
    u16  mps;
    cz_usb_req_t *head, *tail;
    bool tok;                      /* IN: host transfer outstanding          */
    u32  tok_tag, tok_left;
    bool note_halt;                /* G_HALT to send                         */
    bool note_flush;               /* OUT: G_OUT_FLUSH to send               */
} ep_t;

enum { C_IDLE, C_DATA, C_STATUS_WAIT, C_ACK, C_STALL };

static struct {
    bool started;
    volatile bool stop_req;
    const cz_usb_gadget_ops_t *ops;
    void *ctx;
    cz_thread_t *thr;
    cz_waitq_t wq;
    cz_timer_t timer;
    bool connected, configured, suspended, tx_blocked;
    int  speed;
    u8   address;
    u32  next_tag;
    ep_t ep[2][NEP];               /* [0] OUT, [1] IN by endpoint number    */
    /* ep0 */
    int  cstate;
    u32  ctag;
    cz_usb_setup_t setup;
    u8   cout[CTRL_MAX];
    u32  cout_len;
    cz_usb_req_t *ep0_req;
    cz_usb_req_t *done_head, *done_tail;
    u32  resets, setups, polls, errors;
    u64  in_bytes, out_bytes;
} u;

static ep_t *EP(u8 addr) { return &u.ep[(addr & 0x80) ? 1 : 0][addr & 0x0F]; }
static u32 align16(u32 n) { return (n + 15u) & ~15u; }

/* ------------------------------------------------------------- rings */
static u32 ring_used(volatile struct czpv_byte_ring *r)
{
    u32 used = r->head - r->tail;
    return used <= r->size ? used : 0;
}

static void ring_get(volatile struct czpv_byte_ring *r, u32 data_off, u32 pos, void *dst, u32 n)
{
    u32 size = r->size, off = pos % size, first = CZ_MIN(n, size - off);
    const u8 *base = (const u8 *)(uintptr_t)cz_pv(data_off);
    memcpy(dst, base + off, first);
    if (n > first)
        memcpy((u8 *)dst + first, base, n - first);
}

static void ring_put(volatile struct czpv_byte_ring *r, u32 data_off, u32 pos, const void *src, u32 n)
{
    u32 size = r->size, off = pos % size, first = CZ_MIN(n, size - off);
    u8 *base = (u8 *)(uintptr_t)cz_pv(data_off);
    memcpy(base + off, src, first);
    if (n > first)
        memcpy(base, (const u8 *)src + first, n - first);
}

static bool g2h_space(u32 payload)
{
    volatile struct czpv_byte_ring *r = &PV_USB->g2h;
    u32 used = r->head - r->tail;
    if (used > r->size)
        return false;
    if (r->size - used >= CZPV_USB_MSG_ALIGN + align16(payload))
        return true;
    u.tx_blocked = true;
    return false;
}

/* Send one message (caller checked g2h_space). */
static void send(u8 type, u8 ep, u16 flags, u32 tag, u32 arg, const void *data, u32 len)
{
    volatile struct czpv_byte_ring *r = &PV_USB->g2h;
    struct czpv_usb_msg h = { .type = type, .ep = ep, .flags = flags, .len = len, .tag = tag, .arg = arg };
    u32 head = r->head;
    ring_put(r, CZPV_OFF_USB_G2H, head, &h, sizeof(h));
    if (len)
        ring_put(r, CZPV_OFF_USB_G2H, head + sizeof(h), data, len);
    CZ_DMB();
    r->head = head + CZPV_USB_MSG_ALIGN + align16(len);
}

/* --------------------------------------------------------- requests */
static void done(cz_usb_req_t *r, int status)
{
    r->status = status;
    r->udc_next = NULL;
    if (u.done_tail)
        u.done_tail->udc_next = r;
    else
        u.done_head = r;
    u.done_tail = r;
}

static cz_usb_req_t *pop(ep_t *e)
{
    cz_usb_req_t *r = e->head;
    if (r) {
        e->head = r->udc_next;
        if (!e->head)
            e->tail = NULL;
    }
    return r;
}

static void flush_ep(ep_t *e, int status)
{
    cz_usb_req_t *r;
    while ((r = pop(e)))
        done(r, status);
}

static bool deliver_done(void)
{
    bool did = false;
    cz_usb_req_t *r;
    while ((r = u.done_head)) {
        u.done_head = r->udc_next;
        if (!u.done_head)
            u.done_tail = NULL;
        r->udc_next = NULL;
        bool ep0_out = RQ_FLAGS(r) & RQF_EP0_OUT;
        if (r->complete)
            r->complete(r);
        if (ep0_out && u.cstate == C_STATUS_WAIT)
            u.cstate = C_ACK;      /* status stage after the gadget saw the data */
        did = true;
    }
    return did;
}

/* Abort the control transfer and every endpoint (bus reset / disconnect /
 * stop).  The host side drops its state on its own. */
static void abort_all(void)
{
    if (u.ep0_req) {
        done(u.ep0_req, -CZ_ESHUTDOWN);
        u.ep0_req = NULL;
    }
    u.cstate = C_IDLE;
    for (int d = 0; d < 2; d++) {
        for (int n = 1; n < NEP; n++) {
            ep_t *e = &u.ep[d][n];
            flush_ep(e, -CZ_ESHUTDOWN);
            memset(e, 0, sizeof(*e));
        }
    }
    u.address = 0;
    u.configured = false;
    u.suspended = false;
    PV_USB->address = 0;
    PV_USB->configured = 0;
}

/* ------------------------------------------------------- host messages */
static void h_setup(const struct czpv_usb_msg *h, u32 pos)
{
    volatile struct czpv_byte_ring *r = &PV_USB->h2g;
    if (u.cstate != C_IDLE) {      /* a new SETUP aborts the old transfer */
        if (u.ep0_req) {
            done(u.ep0_req, -CZ_ESHUTDOWN);
            u.ep0_req = NULL;
        }
        u.cstate = C_IDLE;
    }
    if (h->len < 8) {
        u.errors++;
        return;
    }
    ring_get(r, CZPV_OFF_USB_H2G, pos, &u.setup, 8);
    u.cout_len = CZ_MIN(h->len - 8, (u32)CTRL_MAX);
    if (u.cout_len)
        ring_get(r, CZPV_OFF_USB_H2G, pos + 8, u.cout, u.cout_len);
    u.ctag = h->tag;
    u.setups++;
    const cz_usb_setup_t *s = &u.setup;
    if (s->bmRequestType == 0x00 && s->bRequest == 0x05) {         /* SET_ADDRESS */
        u.address = (u8)(s->wValue & 0x7F);
        PV_USB->address = u.address;
        u.cstate = C_ACK;
        return;
    }
    u.cstate = s->wLength ? C_DATA : C_ACK;
    int rc = u.ops->setup(u.ctx, s);
    if (rc < 0) {
        if (u.ep0_req) {
            done(u.ep0_req, -CZ_ESHUTDOWN);
            u.ep0_req = NULL;
        }
        u.cstate = C_STALL;
    }
}

static void h_out(const struct czpv_usb_msg *h, u32 pos)
{
    ep_t *e = EP(h->ep & 0x0F);
    cz_usb_req_t *r = e->head;
    u16 fl = 0;
    u32 accepted = 0;
    if (!(h->ep & 0x0F) || !e->enabled) {
        fl = CZPV_USBF_STALL;
    } else if (e->halted) {
        fl = CZPV_USBF_STALL;
    } else if (!r || RQ_TAG(r) != h->tag) {
        fl = CZPV_USBF_CANCELLED;      /* credit voided (dequeue / flush) */
    } else {
        u32 room = r->length - r->actual;
        u32 n = h->len;
        if (n > room) {                /* host overran the credit: babble */
            n = room;
            fl = CZPV_USBF_BABBLE;
            u.errors++;
        }
        if (n)
            ring_get(&PV_USB->h2g, CZPV_OFF_USB_H2G, pos, (u8 *)r->buf + r->actual, n);
        r->actual += n;
        accepted = n;
        u.out_bytes += n;
        if (fl) {
            pop(e);
            done(r, -CZ_EIO);
        } else if (r->actual == r->length || h->len % e->mps || h->len == 0) {
            pop(e);                    /* full, or ended by a short packet / ZLP */
            done(r, 0);
        }
    }
    send(CZPV_USB_G_OUT_ACK, h->ep, fl, h->tag, accepted, NULL, 0);
}

static void h_in(const struct czpv_usb_msg *h)
{
    ep_t *e = EP(h->ep | 0x80);
    if (!(h->ep & 0x0F) || !e->enabled || e->halted || !h->arg) {
        send(CZPV_USB_G_IN_DATA, h->ep, CZPV_USBF_END | (h->arg ? CZPV_USBF_STALL : 0), h->tag, 0, NULL, 0);
        return;
    }
    if (e->tok)                        /* host replaced its transfer */
        send(CZPV_USB_G_IN_DATA, h->ep, CZPV_USBF_END | CZPV_USBF_CANCELLED, e->tok_tag, 0, NULL, 0);
    e->tok = true;
    e->tok_tag = h->tag;
    e->tok_left = h->arg;
}

static void h_in_cancel(const struct czpv_usb_msg *h)
{
    ep_t *e = EP(h->ep | 0x80);
    if (e->tok && e->tok_tag == h->tag)
        e->tok = false;
    send(CZPV_USB_G_IN_DATA, h->ep, CZPV_USBF_END | CZPV_USBF_CANCELLED, h->tag, 0, NULL, 0);
}

static void bus_down(void)
{
    abort_all();
    deliver_done();                    /* requests complete before the event */
}

/* Process one host message.  Returns true if one was consumed. */
static bool process_one(void)
{
    volatile struct czpv_byte_ring *r = &PV_USB->h2g;
    u32 used = ring_used(r);
    if (used < sizeof(struct czpv_usb_msg))
        return false;
    /* every message may need a reply: keep room for it */
    if (!g2h_space(0))
        return false;
    CZ_DMB();
    u32 tail = r->tail;
    struct czpv_usb_msg h;
    ring_get(r, CZPV_OFF_USB_H2G, tail, &h, sizeof(h));
    u32 total = CZPV_USB_MSG_ALIGN + align16(h.len);
    if (h.len > CZPV_USB_MAX_PAYLOAD + 8 || total > used) {
        CZ_LOGE(TAG, "bad host message type %02x len %u: ring reset", h.type, h.len);
        r->tail = r->head;
        u.errors++;
        return true;
    }
    u32 pos = tail + CZPV_USB_MSG_ALIGN;
    switch (h.type) {
    case CZPV_USB_H_RESET:
        bus_down();
        u.connected = true;
        u.speed = h.arg == CZ_USB_SPEED_FULL ? CZ_USB_SPEED_FULL : CZ_USB_SPEED_HIGH;
        u.resets++;
        u.ops->reset(u.ctx, u.speed);
        break;
    case CZPV_USB_H_DISCONNECT:
        if (u.connected) {
            bus_down();
            u.connected = false;
            u.speed = CZ_USB_SPEED_UNKNOWN;
            u.ops->disconnect(u.ctx);
        }
        break;
    case CZPV_USB_H_SUSPEND:
        if (u.connected && !u.suspended) {
            u.suspended = true;
            if (u.ops->suspend)
                u.ops->suspend(u.ctx);
        }
        break;
    case CZPV_USB_H_RESUME:
        if (u.suspended) {
            u.suspended = false;
            if (u.ops->resume)
                u.ops->resume(u.ctx);
        }
        break;
    case CZPV_USB_H_SETUP:
        if (u.connected)
            h_setup(&h, pos);
        break;
    case CZPV_USB_H_OUT:
        h_out(&h, pos);
        break;
    case CZPV_USB_H_IN:
        h_in(&h);
        break;
    case CZPV_USB_H_IN_CANCEL:
        h_in_cancel(&h);
        break;
    default:
        u.errors++;
        break;
    }
    CZ_DMB();
    r->tail = tail + total;
    return true;
}

/* ------------------------------------------------------ guest -> host */
static bool pump_ep0(void)
{
    switch (u.cstate) {
    case C_ACK:
    case C_STALL:
        if (!g2h_space(0))
            return false;
        send(CZPV_USB_G_CTRL_DONE, 0, 0, u.ctag, u.cstate == C_STALL ? 1 : 0, NULL, 0);
        u.cstate = C_IDLE;
        return true;
    case C_DATA: {
        cz_usb_req_t *r = u.ep0_req;
        if (!r)
            return false;
        if (u.setup.bmRequestType & 0x80) {
            u32 n = CZ_MIN(r->length, (u32)u.setup.wLength);
            if (!g2h_space(n))
                return false;
            send(CZPV_USB_G_CTRL_DONE, 0, 0, u.ctag, 0, r->buf, n);
            r->actual = n;
            u.in_bytes += n;
            u.cstate = C_IDLE;
        } else {
            u32 n = CZ_MIN(r->length, u.cout_len);
            memcpy(r->buf, u.cout, n);
            r->actual = n;
            RQ_FLAGS(r) |= RQF_EP0_OUT;
            u.out_bytes += n;
            u.cstate = C_STATUS_WAIT;
        }
        u.ep0_req = NULL;
        done(r, 0);
        return true;
    }
    default:
        return false;
    }
}

static bool pump_in(ep_t *e, u8 addr)
{
    bool did = false;
    if (e->tok && (e->halted || !e->enabled)) {
        if (!g2h_space(0))
            return false;
        send(CZPV_USB_G_IN_DATA, addr, CZPV_USBF_END | CZPV_USBF_STALL, e->tok_tag, 0, NULL, 0);
        e->tok = false;
        return true;
    }
    while (e->enabled && !e->halted && e->tok && e->head) {
        cz_usb_req_t *r = e->head;
        u32 left = r->length - r->actual;
        if (left == 0) {               /* zero-length request or owed ZLP */
            if (!g2h_space(0))
                return did;
            send(CZPV_USB_G_IN_DATA, addr, CZPV_USBF_END, e->tok_tag, 0, NULL, 0);
            e->tok = false;
            pop(e);
            done(r, 0);
            did = true;
            continue;
        }
        u32 n = CZ_MIN(left, CZ_MIN(e->tok_left, (u32)CZPV_USB_MAX_PAYLOAD));
        u32 used = n;
        u16 fl = 0;
        if (n < left) {
            u32 a = n - n % e->mps;
            if (a == 0) {              /* host wants less than one packet */
                n = e->tok_left;
                used = CZ_MIN((u32)e->mps, left);
                fl = CZPV_USBF_END | CZPV_USBF_BABBLE;
            } else {
                n = used = a;
            }
        } else if (n % e->mps) {
            fl = CZPV_USBF_END;        /* short packet ends the transfer */
        }
        if (e->tok_left == n)
            fl |= CZPV_USBF_END;
        if (!g2h_space(n))
            return did;
        send(CZPV_USB_G_IN_DATA, addr, fl, e->tok_tag, 0, (const u8 *)r->buf + r->actual, n);
        r->actual += used;
        e->tok_left -= n;
        u.in_bytes += n;
        if (fl & CZPV_USBF_END)
            e->tok = false;
        if (r->actual == r->length) {
            bool zlp = r->zero && r->length % e->mps == 0 && !(fl & CZPV_USBF_BABBLE);
            if (zlp && !(RQ_FLAGS(r) & RQF_ZLP_OWED)) {
                RQ_FLAGS(r) |= RQF_ZLP_OWED;   /* goes out with the next IN token */
            } else {
                pop(e);
                done(r, 0);
            }
        }
        did = true;
    }
    return did;
}

static bool pump(void)
{
    bool did = pump_ep0();
    for (int n = 1; n < NEP; n++) {
        ep_t *o = &u.ep[0][n], *i = &u.ep[1][n];
        if (o->note_flush && g2h_space(0)) {
            send(CZPV_USB_G_OUT_FLUSH, (u8)n, 0, 0, 0, NULL, 0);
            o->note_flush = false;
            did = true;
        }
        for (int d = 0; d < 2; d++) {
            ep_t *e = d ? i : o;
            if (e->note_halt && g2h_space(0)) {
                send(CZPV_USB_G_HALT, (u8)(n | (d ? 0x80 : 0)), 0, 0, e->halted, NULL, 0);
                e->note_halt = false;
                did = true;
            }
        }
        if (o->enabled && !o->note_flush) {
            for (cz_usb_req_t *r = o->head; r; r = r->udc_next) {
                if (RQ_TAG(r))
                    continue;
                if (!g2h_space(0))
                    break;
                if (!++u.next_tag)
                    u.next_tag = 1;
                RQ_TAG(r) = u.next_tag;
                send(CZPV_USB_G_OUT_READY, (u8)n, 0, u.next_tag, r->length - r->actual, NULL, 0);
                did = true;
            }
        }
        if (i->enabled || i->tok)
            did |= pump_in(i, (u8)(n | 0x80));
    }
    return did;
}

/* ----------------------------------------------------------- worker */
static void worker(void *arg)
{
    (void)arg;
    u64 hot_until = 0;
    while (!u.stop_req) {
        u.tx_blocked = false;
        bool did = deliver_done();
        did |= process_one();
        did |= deliver_done();
        did |= pump();
        if (did) {
            hot_until = cz_time_us() + HOT_US;
            cz_yield();
            continue;
        }
        if (cz_time_us() < hot_until) {
            cz_sleep_us(HOT_SLEEP);
            continue;
        }
        cz_waitq_wait(&u.wq, -1);
    }
    /* stop: soft-disconnect, every request completes with -CZ_ESHUTDOWN */
    PV_USB->pullup = 0;
    CZ_DMB();
    bool was = u.connected;
    for (int n = 1; n < NEP; n++) {
        u.ep[0][n].enabled = u.ep[1][n].enabled = false;
    }
    abort_all();
    deliver_done();
    u.connected = false;
    if (was)
        u.ops->disconnect(u.ctx);
    deliver_done();
}

static void timer_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    (void)arg;
    u.polls++;
    if (ring_used(&PV_USB->h2g) || u.tx_blocked || u.done_head)
        cz_waitq_wake_all(&u.wq);
}

static void kick(void) { cz_waitq_wake_all(&u.wq); }

/* ------------------------------------------------------- driver ops */
static int pv_start(const cz_usb_gadget_ops_t *ops, void *ctx)
{
    if (u.started)
        return -CZ_EBUSY;
    memset(&u, 0, sizeof(u));
    cz_waitq_init(&u.wq);
    u.ops = ops;
    u.ctx = ctx;
    u.speed = CZ_USB_SPEED_UNKNOWN;
    volatile struct czpv_usb *p = PV_USB;
    if (!p->h2g.size)
        p->h2g.size = CZPV_USB_RING_BYTES;
    if (!p->g2h.size)
        p->g2h.size = CZPV_USB_RING_BYTES;
    if (p->h2g.size > CZPV_USB_RING_BYTES || p->g2h.size > CZPV_USB_RING_BYTES ||
        (p->h2g.size % CZPV_USB_MSG_ALIGN) || (p->g2h.size % CZPV_USB_MSG_ALIGN))
        return -CZ_EINVAL;
    p->h2g.tail = p->h2g.head;         /* drop anything stale */
    p->address = 0;
    p->configured = 0;
    CZ_DMB();
    p->session = p->session + 1;
    p->pullup = 1;                     /* soft-connect */
    u.thr = cz_thread_create("usb-pv", worker, NULL, 16 * 1024, CZ_PRIO_NORMAL);
    if (!u.thr) {
        p->pullup = 0;
        return -CZ_ENOMEM;
    }
    cz_timer_start(&u.timer, 10, 10, timer_cb, NULL);
    u.started = true;
    CZ_LOGI(TAG, "soft-connect (session %u)", p->session);
    return 0;
}

static void pv_stop(void)
{
    if (!u.started)
        return;
    if (cz_thread_self() == u.thr) {
        CZ_LOGE(TAG, "stop() from a UDC callback is not supported");
        u.stop_req = true;
        return;
    }
    u.stop_req = true;
    kick();
    cz_thread_join(u.thr);
    cz_timer_stop(&u.timer);
    u.thr = NULL;
    u.started = false;
    CZ_LOGI(TAG, "soft-disconnect");
}

static int pv_ep_enable(u8 addr, int type, u16 mps)
{
    if (!(addr & 0x0F) || !mps)
        return -CZ_EINVAL;
    ep_t *e = EP(addr);
    if (e->enabled)
        return -CZ_EBUSY;
    e->enabled = true;
    e->type = type;
    e->mps = mps;
    if (e->halted) {
        e->halted = false;
        e->note_halt = true;
    }
    kick();
    return 0;
}

static int pv_ep_disable(u8 addr)
{
    if (!(addr & 0x0F))
        return -CZ_EINVAL;
    ep_t *e = EP(addr);
    if (!e->enabled)
        return -CZ_EINVAL;
    bool had = e->head != NULL;
    flush_ep(e, -CZ_ESHUTDOWN);
    e->enabled = false;
    if (!(addr & 0x80) && had)
        e->note_flush = true;
    kick();
    return 0;
}

static int pv_ep_queue(u8 addr, cz_usb_req_t *r)
{
    r->actual = 0;
    r->status = 0;
    r->udc_next = NULL;
    RQ_TAG(r) = 0;
    RQ_FLAGS(r) = 0;
    if (!(addr & 0x0F)) {
        if (u.cstate != C_DATA || u.ep0_req)
            return -CZ_EBUSY;
        if (((u.setup.bmRequestType & 0x80) != 0) != ((addr & 0x80) != 0) && addr != 0x00)
            return -CZ_EINVAL;
        u.ep0_req = r;
        kick();
        return 0;
    }
    ep_t *e = EP(addr);
    if (!e->enabled)
        return -CZ_ESHUTDOWN;
    if (e->tail)
        e->tail->udc_next = r;
    else
        e->head = r;
    e->tail = r;
    kick();
    return 0;
}

static int pv_ep_dequeue(u8 addr, cz_usb_req_t *r)
{
    if (!(addr & 0x0F)) {
        if (u.ep0_req != r)
            return -CZ_EINVAL;
        u.ep0_req = NULL;
        done(r, -CZ_ECANCELED);
        kick();
        return 0;
    }
    ep_t *e = EP(addr);
    cz_usb_req_t *p = NULL, *q = e->head;
    while (q && q != r) {
        p = q;
        q = q->udc_next;
    }
    if (!q)
        return -CZ_EINVAL;
    if (p)
        p->udc_next = q->udc_next;
    else
        e->head = q->udc_next;
    if (e->tail == q)
        e->tail = p;
    if (!(addr & 0x80) && RQ_TAG(q)) {
        /* void every credit, re-announce the requests that stay */
        e->note_flush = true;
        for (cz_usb_req_t *x = e->head; x; x = x->udc_next)
            RQ_TAG(x) = 0;
    }
    done(q, -CZ_ECANCELED);
    kick();
    return 0;
}

static int pv_ep_set_halt(u8 addr, bool halt)
{
    if (!(addr & 0x0F)) {
        if (halt && u.cstate != C_IDLE) {
            if (u.ep0_req) {
                done(u.ep0_req, -CZ_ESHUTDOWN);
                u.ep0_req = NULL;
            }
            u.cstate = C_STALL;
            kick();
        }
        return 0;
    }
    ep_t *e = EP(addr);
    if (!e->enabled)
        return -CZ_EINVAL;
    if (halt && (addr & 0x80) && e->head)
        return -CZ_EAGAIN;             /* as Linux: IN data still queued */
    if (e->halted != halt) {
        e->halted = halt;
        e->note_halt = true;
    } else if (!halt) {
        e->note_halt = true;           /* CLEAR_FEATURE: toggle reset, tell the host */
    }
    kick();
    return 0;
}

static bool pv_ep_is_halted(u8 addr)
{
    return (addr & 0x0F) && EP(addr)->halted;
}

static void pv_set_configured(bool c)
{
    u.configured = c;
    PV_USB->configured = c ? 1 : 0;
}

static void pv_info(cz_udc_info_t *o)
{
    o->connected = u.connected;
    o->configured = u.configured;
    o->suspended = u.suspended;
    o->speed = u.speed;
    o->address = u.address;
    o->resets = u.resets;
    o->setups = u.setups;
    o->irqs = u.polls;
    o->errors = u.errors;
    o->in_bytes = u.in_bytes;
    o->out_bytes = u.out_bytes;
}

static const cz_udc_driver_t pv_udc = {
    .name = "pv",
    .start = pv_start,
    .stop = pv_stop,
    .ep_enable = pv_ep_enable,
    .ep_disable = pv_ep_disable,
    .ep_queue = pv_ep_queue,
    .ep_dequeue = pv_ep_dequeue,
    .ep_set_halt = pv_ep_set_halt,
    .ep_is_halted = pv_ep_is_halted,
    .set_configured = pv_set_configured,
    .info = pv_info,
};

/* services/usb is optional (e.g. minimal kernel test builds) */
extern int cz_udc_register_driver(const cz_udc_driver_t *drv) CZ_WEAK;

static int pv_udc_init(void)
{
    if (cz_platform() != CZ_PLATFORM_EMU || !(CZ_PV_HDR->host_features & CZPV_F_USB) ||
        !cz_udc_register_driver)
        return 0;
    volatile struct czpv_usb *p = PV_USB;
    p->pullup = 0;
    if (cz_udc_register_driver(&pv_udc) == 0)
        cz_pv_set_feature(CZPV_F_USB);
    return 0;
}
CZ_INIT(pv_udc_init, CZ_INIT_DRIVER);
