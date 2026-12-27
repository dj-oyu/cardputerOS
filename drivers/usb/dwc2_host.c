/* DWC2 host mode (include/cz/usb_host.h, controller side) and the Host/Slave
 * role manager.
 *
 * Controller:
 *   - Buffer DMA mode: every channel owns a 16 KiB bounce buffer from the
 *     non-cacheable DMA pool (no cache maintenance, any caller alignment).
 *     The hardware retries NAKed non-periodic transactions by itself, so a
 *     bulk IN that waits for data costs no CPU wakeups.
 *   - Interrupt endpoints of devices that need no split transactions are run
 *     as bulk-type channels: same tokens on the wire, but polled by the
 *     hardware's NAK retry instead of a software reschedule every bInterval
 *     (which would mean 60+ wakeups/s for the hub and the Ethernet status
 *     endpoint).
 *   - Split transactions: a full/low-speed device behind the high-speed hub
 *     (a mouse, a keyboard on the Cardputer's USB-A port) talks through the
 *     hub's transaction translator.  Every transfer, interrupt ones too, runs
 *     as a NON-periodic split, one packet at a time: start split (SSPLIT),
 *     the TT ACKs, then complete splits (CSPLIT) until it has the device's
 *     answer.  Non-periodic splits have no microframe deadlines (the TT
 *     keeps the answer until the CSPLIT), which a cooperative worker could
 *     not meet.  The core halts the channel after each split, so the worker
 *     drives the sequence: ACK -> CSPLIT, NYET -> CSPLIT again (after
 *     NYET_FAST of them, 1 ms later), NAK -> SSPLIT again (an interrupt or
 *     bulk IN: after the transfer's interval_ms, growing to interval_max_ms
 *     while the device keeps NAKing; see usb_host.h), errors -> SSPLIT after
 *     1 ms, up to MAX_XACT_ERRS.  Delays use a one-shot timer per channel.
 *     Between two polls a split IN holds no channel (chan_park): it waits in
 *     the queue, one timer for all; an idle one costs one poll every
 *     interval_max_ms.  Interrupt
 *     endpoints say "bulk" to the TT (full speed) or "control" (low speed:
 *     bulk does not exist there); the tokens on the device's bus are the
 *     same.
 *   - IRQ: the handler only masks the line and posts the worker ("usbh-hc"),
 *     which services the core, runs completions and unmasks it.
 *     SOF and other periodic interrupts stay masked.
 *
 * Role manager: the board's Host/Slave switch pulls the OTG ID pin low in
 * Host.  At boot (and whenever the device or host side sees the ID pin
 * change) the role thread picks the side: host stack, or the device stack
 * (services/usb console) when usb.console=1.  See docs/modules/usb-host.md.
 *
 * Register semantics: Synopsys databook naming; Linux drivers/usb/dwc2 was
 * read to understand the hardware behaviour only.
 */
#include <string.h>
#include <stdio.h>
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/usb_host.h>
#include <cz/usb_console.h>
#include <cz/usb_msc.h>
#include "dwc2_priv.h"

#define TAG "usbh-hc"

/* the stack (drivers/usb/usbh) and the device-side services are linked by
 * name only: a build without them still links (and the host side idles) */
#define HC_WEAK __attribute__((weak))
extern void cz_usbh_root_event(bool connected) HC_WEAK;
extern void cz_usbh_host_stopped(void) HC_WEAK;
extern int  cz_usb_console_start(void) HC_WEAK;
extern void cz_usb_console_stop(void) HC_WEAK;
extern int  cz_usb_console_info(cz_usb_console_info_t *out) HC_WEAK;
extern void cz_usb_msc_stop(void) HC_WEAK;
extern int  cz_usb_msc_info(cz_msc_info_t *out) HC_WEAK;

/* ---- tunables ------------------------------------------------------------------ */
#define RX_FIFO_WORDS     774u      /* host FIFO split as Linux uses on BCM2835     */
#define NP_TX_FIFO_WORDS  256u
#define P_TX_FIFO_WORDS   512u
#define BOUNCE_SIZE       16384u    /* per channel; a multiple of every bulk mps    */
#define SHORT_CH_RESERVE  2u        /* channels never taken by long-pending INs     */
#define SPLIT_CH_RESERVE  1u        /* the same for split INs, which hold one only while they ask */
#define MAX_XACT_ERRS     3u
#define NYET_FAST         4u        /* CSPLITs re-sent at once before waiting 1 ms  */
#define NYET_MAX          200u      /* then the TT is stuck: start over (an error)  */
#define SPLIT_NAK_FAST    3u        /* NAKed non-poll splits retried at once        */
#define SPLIT_POLL_MS     8u        /* default interval_ms of a split IN poll       */
#define ROOT_RESET_MS     50u
#define HALT_WAIT_US      3000u
#define QUEUED_KEY        0x5A17C0DEu
#define ID_TRACE_MS       200u      /* ID pin logged at the switch probe (diagnosis) */
#define HUB_PROBE_MS      300u      /* the hub connects within ms of port power      */
#define HUB_WAIT_MS       3000u     /* host mode without a hub: back to the device side.
                                       At boot the hub connects within ms; after a flip
                                       from Slave it took longer than 500 ms on the device */
#define LOST_WAIT_MS      1000u     /* the device side lost its PC: still idle after this? */

enum { ST_SETUP, ST_DATA, ST_STATUS };

typedef struct {
    cz_usbh_xfer_t *x;
    u8  *bounce;
    u8   stage;
    bool in;                /* direction of the programmed stage              */
    bool long_in;           /* bulk/interrupt IN: may pend as long as it likes */
    bool zlp_done;          /* OUT: the trailing ZLP was sent                  */
    u32  chunk;             /* bytes programmed (IN: whole packets)            */
    u32  want;              /* bytes of the chunk that belong to the caller    */
    u32  pkts;
    u16  mps;
    u8   errs;
    u8   ctl_pid;           /* control data stage: PID of the next chunk       */
    /* split transactions */
    bool split;             /* through a transaction translator                */
    bool csplit;            /* the next token is a complete split              */
    volatile bool due;      /* the timer fired: program the channel            */
    u16  nyets, naks;
    u32  hcsplt;            /* hub address + port                              */
    u64  since_ms;          /* the transfer started (poll back-off)            */
    cz_timer_t timer;
} hc_chan_t;

/* hc_priv[] of a transfer */
#define XP_KEY   0          /* (uintptr_t)x ^ QUEUED_KEY while owned           */
#define XP_CHAN  1          /* channel + 1, 0 = waiting for a channel          */
#define XP_OFF   2          /* data bytes done                                 */

static struct {
    /* controller */
    bool started, powered, irq_on;
    bool port_conn, port_ena;
    int  root_speed;
    u32  snpsid, hwcfg2, hwcfg3, hwcfg4;
    unsigned n_ch;
    u32  max_pkts;          /* PktCnt limit (GHWCFG3)                          */
    u32  gahbcfg, gintmsk;
    hc_chan_t ch[DWC2_MAX_HOST_CH];
    cz_usbh_xfer_t *q_head, *q_tail;        /* waiting for a channel, or for the next poll */
    cz_timer_t poll_timer;                  /* the earliest hc_due_ms in the queue */
    volatile u64 poll_at;                   /* what it is set to, 0 = off      */
    cz_usbh_xfer_t *done_head, *done_tail;  /* completions for the worker      */
    cz_thread_t *worker;
    cz_sem_t sem, port_sem;
    /* statistics */
    u32  irqs, xfers, errors, stalls, retries;
    const char *last_error;
    /* role manager */
    int  role;              /* CZ_USBH_ROLE_*                                  */
    int  switch_pos;        /* 1 Host, 0 Slave, -1 unknown                     */
    bool console_was_on;
    cz_thread_t *role_thread;
    cz_sem_t role_sem;
    volatile u32 role_ev;
} h = { .switch_pos = -1 };

enum { EV_BOOT = 1u, EV_TO_HOST = 2u, EV_TO_DEVICE = 4u, EV_HOST_LOST = 8u };

static inline void wr_mask(u32 off, u32 clear, u32 set)
{
    dwc2_wr(off, (dwc2_rd(off) & ~clear) | set);
}

static void kick(void)
{
    if (h.worker)
        cz_sem_post(&h.sem);
}

static int wait_bits(u32 off, u32 mask, bool set, u32 timeout_us)
{
    u64 t0 = cz_time_us();
    while (((dwc2_rd(off) & mask) != 0) != set) {
        if (cz_time_us() - t0 > timeout_us)
            return -CZ_ETIMEDOUT;
    }
    return 0;
}

/* ======================================================================
 * transfer bookkeeping
 * ====================================================================== */
static bool owned(const cz_usbh_xfer_t *x)
{
    return x->hc_priv[XP_KEY] == ((uintptr_t)x ^ QUEUED_KEY);
}

static void q_unlink(cz_usbh_xfer_t *x)
{
    cz_usbh_xfer_t **pp = &h.q_head, *prev = NULL;
    while (*pp && *pp != x) {
        prev = *pp;
        pp = &(*pp)->hc_next;
    }
    if (!*pp)
        return;
    *pp = x->hc_next;
    if (h.q_tail == x)
        h.q_tail = prev;
    x->hc_next = NULL;
}

/* Hand a transfer back: the worker runs complete() at its top level. */
static void finish(cz_usbh_xfer_t *x, int status)
{
    x->status = status;
    x->hc_priv[XP_KEY] = 0;
    x->hc_priv[XP_CHAN] = 0;
    x->hc_since_ms = x->hc_due_ms = 0;
    x->hc_next = NULL;
    if (h.done_tail)
        h.done_tail->hc_next = x;
    else
        h.done_head = x;
    h.done_tail = x;
    if (status && status != -CZ_ECANCELED && status != -CZ_ESHUTDOWN)
        h.errors++;
    kick();
}

static void flush_done(void)
{
    while (h.done_head) {
        cz_usbh_xfer_t *x = h.done_head;
        h.done_head = x->hc_next;
        if (!h.done_head)
            h.done_tail = NULL;
        x->hc_next = NULL;
        if (x->complete)
            x->complete(x);
    }
}

/* ======================================================================
 * channels
 * ====================================================================== */
static void chan_release(unsigned n)
{
    hc_chan_t *c = &h.ch[n];
    if (c->split)
        cz_timer_stop(&c->timer);
    c->due = false;
    c->split = c->csplit = false;
    c->x = NULL;
    dwc2_wr(DWC2_HCINTMSK(n), 0);
    dwc2_wr(DWC2_HCINT(n), HCINT_ALL);
}

/* Disable a channel that may be running and wait (bounded) until the core
 * reports it halted.  Used by cancel / device abort / stop, not on the hot path. */
static void chan_halt_sync(unsigned n)
{
    u32 cc = dwc2_rd(DWC2_HCCHAR(n));
    if (cc & HCCHAR_CHENA) {
        dwc2_wr(DWC2_HCINTMSK(n), 0);
        dwc2_wr(DWC2_HCCHAR(n), (cc & ~HCCHAR_EPDIR_IN) | HCCHAR_CHENA | HCCHAR_CHDIS);
        if (wait_bits(DWC2_HCCHAR(n), HCCHAR_CHENA, false, HALT_WAIT_US))
            CZ_LOGW(TAG, "channel %u did not halt (HCCHAR %08x)", n, dwc2_rd(DWC2_HCCHAR(n)));
    }
    chan_release(n);
}

static bool dev_alive(const cz_usbh_dev_t *dev)
{
    return dev && !dev->gone && h.started;
}

/* Program the current stage / chunk of channel n and enable it. */
static void chan_program(unsigned n)
{
    hc_chan_t *c = &h.ch[n];
    cz_usbh_xfer_t *x = c->x;
    cz_usbh_dev_t *dev = x->dev;
    u32 off = (u32)x->hc_priv[XP_OFF];
    u32 pid, len, epnum = x->ep & 0xFu;
    int type = x->type;
    bool ctl = type == CZ_USB_EP_CONTROL;
    bool data_in = ctl ? (x->setup.bmRequestType & 0x80u) != 0 : (x->ep & 0x80u) != 0;
    u32 total = ctl ? CZ_MIN((u32)x->setup.wLength, x->length) : x->length;

    switch (c->stage) {
    case ST_SETUP:
        c->in = false;
        len = 8;
        pid = HC_PID_SETUP;
        memcpy(c->bounce, &x->setup, 8);
        break;
    case ST_STATUS:
        c->in = !(total && data_in);
        len = 0;
        pid = HC_PID_DATA1;
        epnum = 0;
        break;
    default:
        c->in = data_in;
        len = total - off;
        {
            /* whole packets per chunk (but the last), within the bounce
             * buffer and the packet counter; a split moves one packet */
            u32 cap = c->split ? c->mps : CZ_MIN(BOUNCE_SIZE / c->mps, h.max_pkts) * c->mps;
            if (len > cap)
                len = cap;
        }
        if (ctl)
            pid = c->ctl_pid;
        else
            pid = dev->toggle[c->in][epnum] ? HC_PID_DATA1 : HC_PID_DATA0;
        if (!c->in && len)
            memcpy(c->bounce, (const u8 *)x->buf + off, len);
        break;
    }
    c->want = len;
    c->pkts = len ? (len + c->mps - 1u) / c->mps : 1u;
    c->chunk = c->in ? c->pkts * c->mps : len;

    /* interrupt endpoints run as bulk: hardware NAK retry, no wakeups (a
     * low-speed one behind a TT says "control": no bulk at low speed) */
    int hwtype = type == CZ_USB_EP_INTR
                     ? (c->split && dev->speed == CZ_USB_SPEED_LOW ? CZ_USB_EP_CONTROL : CZ_USB_EP_BULK)
                     : type;
    u32 hcchar = HCCHAR_MPS(c->mps) | HCCHAR_EPNUM(epnum) | (c->in ? HCCHAR_EPDIR_IN : 0) |
                 (dev->speed == CZ_USB_SPEED_LOW ? HCCHAR_LSPDDEV : 0) | HCCHAR_EPTYPE(hwtype) |
                 HCCHAR_MC(1) | HCCHAR_DEVADDR(dev->addr);
    /* a complete split OUT carries no data (the start split did) */
    u32 xfer = c->split && c->csplit && !c->in ? 0 : c->chunk;
    CZ_DSB();                                   /* bounce data before the enable */
    dwc2_wr(DWC2_HCSPLT(n), c->split ? c->hcsplt | (c->csplit ? HCSPLT_COMPSPLT : 0) : 0);
    dwc2_wr(DWC2_HCINT(n), HCINT_ALL);
    dwc2_wr(DWC2_HCINTMSK(n), HCINT_CHHLTD | HCINT_AHBERR);
    dwc2_wr(DWC2_HCTSIZ(n), HCTSIZ_XFERSIZE(xfer) | HCTSIZ_PKTCNT(c->pkts) | HCTSIZ_PID(pid));
    dwc2_wr(DWC2_HCDMA(n), CZ_PHYS_TO_BUS(c->bounce));
    dwc2_wr(DWC2_HCCHAR(n), hcchar);
    dwc2_wr(DWC2_HCCHAR(n), hcchar | HCCHAR_CHENA);
}

/* The transaction translator for dev: HCSPLT hub address + port, or 0 when
 * the device needs none (high speed, or no high-speed hub above it). */
static u32 tt_of(const cz_usbh_dev_t *dev)
{
    if (dev->speed == CZ_USB_SPEED_HIGH)
        return 0;
    const cz_usbh_dev_t *child = dev;
    for (const cz_usbh_dev_t *p = dev->parent; p; child = p, p = p->parent)
        if (p->speed == CZ_USB_SPEED_HIGH)
            return HCSPLT_SPLTENA | HCSPLT_XACTPOS_ALL | HCSPLT_HUBADDR(p->addr) | HCSPLT_PRTADDR(child->port);
    return 0;
}

static void chan_start(unsigned n, cz_usbh_xfer_t *x)
{
    hc_chan_t *c = &h.ch[n];
    c->x = x;
    c->errs = 0;
    cz_timer_stop(&c->timer);                   /* nothing left from the channel's last split */
    c->hcsplt = tt_of(x->dev);
    c->split = c->hcsplt != 0;
    c->csplit = c->due = false;
    c->nyets = c->naks = 0;
    c->since_ms = x->hc_since_ms ? x->hc_since_ms : cz_time_ms();
    x->hc_due_ms = 0;
    c->zlp_done = false;
    c->mps = x->mps ? x->mps : 64;
    c->long_in = x->type != CZ_USB_EP_CONTROL && (x->ep & 0x80u);
    c->ctl_pid = HC_PID_DATA1;
    x->hc_priv[XP_CHAN] = n + 1u;
    x->hc_priv[XP_OFF] = 0;
    if (x->type == CZ_USB_EP_CONTROL)
        c->stage = ST_SETUP;
    else
        c->stage = ST_DATA;
    chan_program(n);
}

/* One transfer per endpoint at a time: the data toggle of the next one is
 * only known when the previous one has finished.  One between two polls is
 * in the queue, ahead of x. */
static bool ep_busy(const cz_usbh_xfer_t *x)
{
    for (const cz_usbh_xfer_t *o = h.q_head; o && o != x; o = o->hc_next)
        if (o->dev == x->dev && o->ep == x->ep)
            return true;
    for (unsigned n = 0; n < h.n_ch; n++) {
        const cz_usbh_xfer_t *o = h.ch[n].x;
        if (o && o->dev == x->dev && o->ep == x->ep)
            return true;
    }
    return false;
}

static void poll_timer_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    (void)arg;
    h.poll_at = 0;
    kick();                                     /* the worker calls schedule() */
}

/* One timer for all split INs that wait for their next poll. */
static void poll_timer_set(void)
{
    u64 at = 0;
    for (const cz_usbh_xfer_t *x = h.q_head; x; x = x->hc_next)
        if (x->hc_due_ms && (!at || x->hc_due_ms < at))
            at = x->hc_due_ms;
    u64 now = cz_time_ms();
    if (at && at <= now)
        at = now + 1;                           /* due just now, or no channel was free */
    if (at == h.poll_at)
        return;
    cz_timer_stop(&h.poll_timer);
    h.poll_at = at;
    if (at)
        cz_timer_start(&h.poll_timer, (u32)(at - now), 0, poll_timer_cb, NULL);
}

/* A split IN got NAK: give the channel back until the next poll.  There are
 * only 8, and a hub with a keyboard and a mouse has more endpoints to ask.
 * To the head of the queue: it stays ahead of later ones for its endpoint. */
static void chan_park(unsigned n, u32 delay_ms)
{
    hc_chan_t *c = &h.ch[n];
    cz_usbh_xfer_t *x = c->x;
    x->hc_since_ms = c->since_ms;
    x->hc_due_ms = cz_time_ms() + delay_ms;
    chan_release(n);
    x->hc_priv[XP_CHAN] = 0;
    x->hc_next = h.q_head;
    h.q_head = x;
    if (!h.q_tail)
        h.q_tail = x;
}

/* Give free channels to waiting transfers (in queue order).  Long-pending IN
 * transfers never take the last SHORT_CH_RESERVE channels, so control and OUT
 * transfers always get through. */
static void schedule(void)
{
    if (!h.started)
        return;
    cz_usbh_xfer_t *x = h.q_head;
    while (x) {
        cz_usbh_xfer_t *next = x->hc_next;
        if ((x->hc_due_ms && x->hc_due_ms > cz_time_ms()) || ep_busy(x)) {
            x = next;
            continue;
        }
        unsigned free = 0, pick = h.n_ch;
        for (unsigned n = 0; n < h.n_ch; n++)
            if (!h.ch[n].x) {
                if (pick == h.n_ch)
                    pick = n;
                free++;
            }
        if (!free)
            break;
        bool long_in = x->type != CZ_USB_EP_CONTROL && (x->ep & 0x80u);
        if (!long_in || free > (tt_of(x->dev) ? SPLIT_CH_RESERVE : SHORT_CH_RESERVE)) {
            q_unlink(x);
            chan_start(pick, x);
        }
        x = next;
    }
    poll_timer_set();
}

/* One stage / chunk of channel n halted without error. */
static void chan_done(unsigned n, u32 tsiz)
{
    hc_chan_t *c = &h.ch[n];
    cz_usbh_xfer_t *x = c->x;
    cz_usbh_dev_t *dev = x->dev;
    bool ctl = x->type == CZ_USB_EP_CONTROL;
    u32 epnum = x->ep & 0xFu;

    c->csplit = false;                          /* the next packet starts with a start split */
    c->nyets = c->naks = 0;
    if (c->stage == ST_SETUP) {
        x->hc_priv[XP_OFF] = 0;
        c->stage = (x->setup.wLength && x->length) ? ST_DATA : ST_STATUS;
        c->errs = 0;
        chan_program(n);
        return;
    }
    if (c->stage == ST_STATUS) {
        chan_release(n);
        finish(x, 0);
        return;
    }
    /* data stage */
    u32 got;
    bool shrt;
    if (c->in) {
        got = c->chunk - HCTSIZ_GET_XFERSIZE(tsiz);
        shrt = got < c->chunk;
        u32 take = CZ_MIN(got, c->want);
        if (take)
            memcpy((u8 *)x->buf + x->hc_priv[XP_OFF], c->bounce, take);
        got = take;
    } else {
        got = c->want;
        shrt = got < c->mps || got % c->mps;
    }
    x->hc_priv[XP_OFF] += got;
    x->actual = (u32)x->hc_priv[XP_OFF];
    u32 pid = HCTSIZ_GET_PID(tsiz);
    if (ctl)
        c->ctl_pid = (u8)pid;
    else
        dev->toggle[c->in][epnum] = pid == HC_PID_DATA1;
    c->errs = 0;

    u32 total = ctl ? CZ_MIN((u32)x->setup.wLength, x->length) : x->length;
    bool more = x->actual < total && !(c->in && shrt);
    if (!more && !c->in && !ctl && x->zero && total && total % c->mps == 0 && !c->zlp_done &&
        c->want) {
        c->zlp_done = true;                     /* trailing ZLP: one more round of 0 */
        more = true;
    }
    if (more) {
        chan_program(n);
        return;
    }
    if (ctl) {
        c->stage = ST_STATUS;
        chan_program(n);
        return;
    }
    chan_release(n);
    finish(x, 0);
}

/* ---- split transactions ----------------------------------------------------- */
static void split_timer_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    hc_chan_t *c = &h.ch[(uintptr_t)arg];
    c->due = true;
    kick();
}

/* Program the next split now or after delay_ms (the worker does it). */
static void split_next(unsigned n, bool csplit, u32 delay_ms)
{
    hc_chan_t *c = &h.ch[n];
    c->csplit = csplit;
    if (!delay_ms) {
        chan_program(n);
        return;
    }
    c->due = false;
    cz_timer_start(&c->timer, delay_ms, 0, split_timer_cb, (void *)(uintptr_t)n);
}

/* The wait before polling a NAKing split IN again: interval_ms, doubled for
 * every second it has been NAKing, up to interval_max_ms. */
static u32 poll_delay(const hc_chan_t *c)
{
    const cz_usbh_xfer_t *x = c->x;
    u32 d = x->interval_ms ? x->interval_ms : SPLIT_POLL_MS;
    u32 mx = CZ_MAX(d, (u32)x->interval_max_ms);
    u64 idle = cz_time_ms() - c->since_ms;
    for (u64 t = 1000; idle >= t && d < mx; t += 1000)
        d *= 2;
    return CZ_MIN(d, mx);
}

static void split_fail(unsigned n, int status, const char *why, u32 hcint)
{
    hc_chan_t *c = &h.ch[n];
    cz_usbh_xfer_t *x = c->x;
    if (why) {
        h.last_error = why;
        CZ_LOGW(TAG, "dev %u ep %02x: %s (split, HCINT %03x)", x->dev->addr, x->ep, why, hcint);
    }
    chan_release(n);
    finish(x, status);
}

static void split_irq(unsigned n, u32 hcint, u32 tsiz)
{
    hc_chan_t *c = &h.ch[n];
    cz_usbh_xfer_t *x = c->x;
    if (hcint & HCINT_XFERCOMPL) {             /* CSPLIT: data or handshake back */
        chan_done(n, tsiz);
        return;
    }
    if (hcint & HCINT_STALL) {
        h.stalls++;
        if (x->type != CZ_USB_EP_CONTROL)
            x->dev->toggle[c->in][x->ep & 0xFu] = 0;
        split_fail(n, -CZ_EPIPE, NULL, hcint);
        return;
    }
    if (hcint & HCINT_BBLERR) {
        split_fail(n, -CZ_EOVERFLOW, "babble", hcint);
        return;
    }
    if (hcint & (HCINT_XACTERR | HCINT_DATATGLERR | HCINT_FRMOVRUN | HCINT_AHBERR)) {
        h.retries++;
        if ((hcint & HCINT_AHBERR) || ++c->errs > MAX_XACT_ERRS) {
            split_fail(n, -CZ_EIO, (hcint & HCINT_AHBERR) ? "AHB error" : "split transaction errors", hcint);
            return;
        }
        c->nyets = 0;
        split_next(n, false, 1);                /* start over */
        return;
    }
    if (hcint & HCINT_NYET) {                   /* the TT has no answer yet */
        if (++c->nyets > NYET_MAX) {
            c->nyets = 0;
            if (++c->errs > MAX_XACT_ERRS) {
                split_fail(n, -CZ_EIO, "TT never answered", hcint);
                return;
            }
            split_next(n, false, 1);
            return;
        }
        split_next(n, true, c->nyets > NYET_FAST ? 1 : 0);
        return;
    }
    if (hcint & HCINT_NAK) {                    /* the device said NAK: ask again later */
        if (c->csplit)
            c->errs = 0;
        c->nyets = 0;
        u32 delay;
        if (c->long_in) {
            delay = poll_delay(c);
            if (!x->hc_priv[XP_OFF]) {          /* (not in the middle of a bulk IN) */
                chan_park(n, delay);
                return;
            }
        }
        else if (c->x->type == CZ_USB_EP_CONTROL && c->in)
            delay = 0;
        else
            delay = ++c->naks > SPLIT_NAK_FAST ? 1 : 0;
        split_next(n, false, delay);
        return;
    }
    if (hcint & HCINT_ACK) {                    /* the TT took the start split */
        c->nyets = 0;
        split_next(n, true, 0);
        return;
    }
    split_fail(n, -CZ_EIO, "split halted", hcint);
}

/* Channels whose split timer fired (worker). */
static void split_run_due(void)
{
    for (unsigned n = 0; n < h.n_ch; n++) {
        hc_chan_t *c = &h.ch[n];
        if (!c->due || !c->x)
            continue;
        c->due = false;
        cz_usbh_xfer_t *x = c->x;
        if (!dev_alive(x->dev)) {
            chan_release(n);
            finish(x, -CZ_ESHUTDOWN);
            continue;
        }
        chan_program(n);
    }
}

/* `usbhost trace [ADDR]`: the first TRACE_N channel interrupts of one
 * device (or all), with what the channel was programmed with, for finding
 * out how real devices and hubs answer.  Off unless asked for. */
#define TRACE_N 96
typedef struct {
    u32 t_us, hcint, tsiz, hcchar, hcsplt;
    u8  ch, dev, ep;
} trace_ent_t;
static trace_ent_t trace_buf[TRACE_N];
static u32 trace_n;
static bool trace_on;
static u8 trace_dev;

static void trace_rec(unsigned n, const cz_usbh_xfer_t *x, u32 hcint)
{
    if (!trace_on || trace_n >= TRACE_N || (trace_dev && (!x->dev || x->dev->addr != trace_dev)))
        return;
    trace_ent_t *e = &trace_buf[trace_n++];
    e->t_us = (u32)cz_time_us();
    e->hcint = hcint;
    e->tsiz = dwc2_rd(DWC2_HCTSIZ(n));
    e->hcchar = dwc2_rd(DWC2_HCCHAR(n));
    e->hcsplt = dwc2_rd(DWC2_HCSPLT(n));
    e->ch = (u8)n;
    e->dev = x->dev ? x->dev->addr : 0;
    e->ep = x->ep;
}

void cz_usbh_trace(int dev)
{
    trace_on = false;
    trace_n = 0;
    trace_dev = (u8)(dev > 0 ? dev : 0);
    trace_on = dev >= 0;
}

void cz_usbh_trace_show(cz_tty_t *t)
{
    u32 n = trace_n;
    cz_tty_printf(t, "trace %s, device %u, %u of %u entries\n", trace_on ? "on" : "off", trace_dev, n, TRACE_N);
    u32 t0 = n ? trace_buf[0].t_us : 0;
    for (u32 i = 0; i < n; i++) {
        const trace_ent_t *e = &trace_buf[i];
        cz_tty_printf(t, "%8u us ch%u dev %u ep %02x %s HCINT %03x HCTSIZ %08x (size %u, pkts %u, pid %u) "
                      "HCCHAR %08x\n", e->t_us - t0, e->ch, e->dev, e->ep,
                      !(e->hcsplt & HCSPLT_SPLTENA) ? "     " : (e->hcsplt & HCSPLT_COMPSPLT) ? "CSPLT" : "SSPLT",
                      e->hcint, e->tsiz, HCTSIZ_GET_XFERSIZE(e->tsiz), (e->tsiz >> 19) & 0x3FFu,
                      HCTSIZ_GET_PID(e->tsiz), e->hcchar);
    }
}

static void chan_irq(unsigned n)
{
    hc_chan_t *c = &h.ch[n];
    u32 hcint = dwc2_rd(DWC2_HCINT(n));
    dwc2_wr(DWC2_HCINT(n), hcint);
    cz_usbh_xfer_t *x = c->x;
    if (!x)
        return;
    trace_rec(n, x, hcint);
    if (!(hcint & HCINT_CHHLTD)) {
        if (hcint & HCINT_AHBERR)               /* halt it; handled at ChHltd */
            dwc2_wr(DWC2_HCCHAR(n), dwc2_rd(DWC2_HCCHAR(n)) | HCCHAR_CHENA | HCCHAR_CHDIS);
        return;
    }
    u32 tsiz = dwc2_rd(DWC2_HCTSIZ(n));
    u32 epnum = x->ep & 0xFu;
    if (!dev_alive(x->dev)) {
        chan_release(n);
        finish(x, -CZ_ESHUTDOWN);
        return;
    }
    if (c->split) {
        split_irq(n, hcint, tsiz);
        return;
    }
    if (hcint & HCINT_XFERCOMPL) {
        chan_done(n, tsiz);
        return;
    }
    if (hcint & HCINT_STALL) {
        h.stalls++;
        if (x->type != CZ_USB_EP_CONTROL)
            x->dev->toggle[c->in][epnum] = 0;
        chan_release(n);
        finish(x, -CZ_EPIPE);
        return;
    }
    if (hcint & HCINT_BBLERR) {
        h.last_error = "babble";
        chan_release(n);
        finish(x, -CZ_EOVERFLOW);
        return;
    }
    if (hcint & (HCINT_XACTERR | HCINT_DATATGLERR | HCINT_FRMOVRUN | HCINT_AHBERR | HCINT_NAK |
                 HCINT_NYET)) {
        /* keep the packets that made it (PktCnt), retry the rest */
        if (c->stage == ST_DATA && !(hcint & HCINT_AHBERR)) {
            u32 left = HCTSIZ_GET_PKTCNT(tsiz);
            u32 done_pkts = c->pkts > left ? c->pkts - left : 0;
            u32 got = CZ_MIN(done_pkts * c->mps, c->want);
            if (got && c->in)
                memcpy((u8 *)x->buf + x->hc_priv[XP_OFF], c->bounce, got);
            x->hc_priv[XP_OFF] += got;
            x->actual = (u32)x->hc_priv[XP_OFF];
            if (got) {
                u32 pid = HCTSIZ_GET_PID(tsiz);
                if (x->type == CZ_USB_EP_CONTROL)
                    c->ctl_pid = (u8)pid;
                else
                    x->dev->toggle[c->in][epnum] = pid == HC_PID_DATA1;
            }
        }
        bool hard = (hcint & HCINT_AHBERR) != 0;
        if (hcint & (HCINT_XACTERR | HCINT_DATATGLERR | HCINT_FRMOVRUN | HCINT_AHBERR))
            c->errs++;
        h.retries++;
        if (hard || c->errs > MAX_XACT_ERRS) {
            h.last_error = hard ? "AHB error" : "transaction errors";
            CZ_LOGW(TAG, "dev %u ep %02x: %s (HCINT %03x)", x->dev->addr, x->ep, h.last_error, hcint);
            chan_release(n);
            finish(x, -CZ_EIO);
            return;
        }
        chan_program(n);
        return;
    }
    /* halted for no reason we know (e.g. port disabled) */
    h.last_error = "channel halted";
    CZ_LOGW(TAG, "dev %u ep %02x: halted, HCINT %03x", x->dev->addr, x->ep, hcint);
    chan_release(n);
    finish(x, -CZ_EIO);
}

/* ======================================================================
 * transfer API
 * ====================================================================== */
/* A full/low-speed device behind a high-speed hub talks through the hub's
 * transaction translator (split transactions). */
bool cz_hcd_needs_split(const cz_usbh_dev_t *dev) { return tt_of(dev) != 0; }

int cz_usbh_submit(cz_usbh_xfer_t *x)
{
    if (!x || !x->complete || (x->length && !x->buf))
        return -CZ_EINVAL;
    if (!h.started || !x->dev || x->dev->gone || (!x->dev->addr && x->type != CZ_USB_EP_CONTROL))
        return -CZ_ESHUTDOWN;
    if (owned(x))
        return -CZ_EBUSY;
    if (x->type == CZ_USB_EP_CONTROL) {
        x->ep = 0;
        if (!x->mps)
            x->mps = x->dev->ep_mps0 ? x->dev->ep_mps0 : 8;
    } else if (x->type != CZ_USB_EP_BULK && x->type != CZ_USB_EP_INTR) {
        return -CZ_EINVAL;                      /* isochronous: not supported */
    } else if (!x->mps) {
        return -CZ_EINVAL;
    }
    x->actual = 0;
    x->status = 0;
    x->hc_next = NULL;
    x->hc_priv[XP_KEY] = (uintptr_t)x ^ QUEUED_KEY;
    x->hc_priv[XP_CHAN] = 0;
    x->hc_priv[XP_OFF] = 0;
    x->hc_since_ms = x->hc_due_ms = 0;
    if (h.q_tail)
        h.q_tail->hc_next = x;
    else
        h.q_head = x;
    h.q_tail = x;
    h.xfers++;
    schedule();
    return 0;
}

int cz_usbh_cancel(cz_usbh_xfer_t *x)
{
    if (!x || !owned(x))
        return -CZ_ENOENT;
    unsigned ch = (unsigned)x->hc_priv[XP_CHAN];
    if (!ch) {
        q_unlink(x);
    } else {
        chan_halt_sync(ch - 1u);
    }
    schedule();
    finish(x, -CZ_ECANCELED);
    return 0;
}

void cz_hcd_abort_dev(cz_usbh_dev_t *dev)
{
    for (unsigned n = 0; n < h.n_ch; n++) {
        cz_usbh_xfer_t *x = h.ch[n].x;
        if (x && x->dev == dev) {
            chan_halt_sync(n);
            finish(x, -CZ_ESHUTDOWN);
        }
    }
    for (cz_usbh_xfer_t *x = h.q_head, *nx; x; x = nx) {
        nx = x->hc_next;
        if (x->dev == dev) {
            q_unlink(x);
            finish(x, -CZ_ESHUTDOWN);
        }
    }
    flush_done();               /* the caller frees the device next */
    schedule();
}

static void abort_all(void)
{
    for (unsigned n = 0; n < h.n_ch; n++) {
        cz_usbh_xfer_t *x = h.ch[n].x;
        if (x) {
            if (h.powered)
                chan_halt_sync(n);
            cz_timer_stop(&h.ch[n].timer);
            h.ch[n].due = false;
            h.ch[n].x = NULL;
            finish(x, -CZ_ESHUTDOWN);
        }
    }
    while (h.q_head) {
        cz_usbh_xfer_t *x = h.q_head;
        q_unlink(x);
        finish(x, -CZ_ESHUTDOWN);
    }
    poll_timer_set();                           /* off */
}

/* ======================================================================
 * root port
 * ====================================================================== */
static u32 hprt_rd(void) { return dwc2_rd(DWC2_HPRT0) & ~HPRT_W1C; }

bool cz_hcd_running(void) { return h.started; }
bool cz_hcd_port_connected(void) { return h.started && (dwc2_rd(DWC2_HPRT0) & HPRT_CONNSTS); }

static u32 frame_interval(int speed)
{
    u32 mhz = (dwc2_rd(DWC2_GUSBCFG) & GUSBCFG_PHYIF16) ? 30u : 60u;
    return (speed == CZ_USB_SPEED_HIGH ? 125u : 1000u) * mhz - 1u;
}

int cz_hcd_port_reset(int *speed)
{
    if (!h.started)
        return -CZ_ESHUTDOWN;
    if (!(dwc2_rd(DWC2_HPRT0) & HPRT_CONNSTS))
        return -CZ_ENODEV;
    while (cz_sem_wait(&h.port_sem, 0) == 0) {}
    h.port_ena = false;
    dwc2_wr(DWC2_HPRT0, hprt_rd() | HPRT_RST);
    cz_sleep_ms(ROOT_RESET_MS);
    if (!h.started)
        return -CZ_ESHUTDOWN;
    dwc2_wr(DWC2_HPRT0, hprt_rd() & ~HPRT_RST);
    /* the worker posts port_sem on PrtEnChng with PrtEna set */
    if (cz_sem_wait(&h.port_sem, 200) != 0 && !(dwc2_rd(DWC2_HPRT0) & HPRT_ENA)) {
        h.last_error = "port did not enable after reset";
        CZ_LOGW(TAG, "root port: no enable after reset (HPRT %08x)", dwc2_rd(DWC2_HPRT0));
        return -CZ_EIO;
    }
    u32 p = dwc2_rd(DWC2_HPRT0);
    int sp = HPRT_SPD(p) == 0 ? CZ_USB_SPEED_HIGH : HPRT_SPD(p) == 1 ? CZ_USB_SPEED_FULL
                                                                     : CZ_USB_SPEED_LOW;
    wr_mask(DWC2_HFIR, HFIR_FRINT_MASK, frame_interval(sp));
    h.root_speed = sp;
    h.port_ena = true;
    cz_sleep_ms(10);                            /* reset recovery (TRSTRCY) */
    if (speed)
        *speed = sp;
    return 0;
}

static void port_irq(void)
{
    u32 p = dwc2_rd(DWC2_HPRT0);
    u32 clr = p & HPRT_W1C & ~HPRT_ENA;         /* never write ENA: it disables */
    dwc2_wr(DWC2_HPRT0, (p & ~HPRT_W1C) | clr);
    if (p & HPRT_CONNDET) {
        bool now = (p & HPRT_CONNSTS) != 0;
        if (now && !h.port_conn) {
            h.port_conn = true;
            CZ_LOGI(TAG, "root port: device connected");
            if (cz_usbh_root_event)
                cz_usbh_root_event(true);
        }
    }
    if (p & HPRT_ENCHNG) {
        if (p & HPRT_ENA)
            cz_sem_post(&h.port_sem);
        else if (h.port_ena) {
            h.port_ena = false;
            CZ_LOGW(TAG, "root port disabled (HPRT %08x)", p);
        }
    }
    if (p & HPRT_OVRCURRCHNG)
        CZ_LOGW(TAG, "root port over-current %s", (p & HPRT_OVRCURRACT) ? "on" : "gone");
}

static void role_post(u32 ev);

static void port_gone(void)
{
    if (!h.port_conn)
        return;
    h.port_conn = h.port_ena = false;
    CZ_LOGI(TAG, "root port: device disconnected");
    abort_all();
    if (cz_usbh_root_event)
        cz_usbh_root_event(false);
    /* On the device the hub is built in: it only goes away when the switch
     * moves to Slave.  The device side looks for it again when it starts. */
    if (cz_platform() != CZ_PLATFORM_EMU) {
        CZ_LOGI(TAG, "hub gone: USB switch moved to Slave?");
        h.switch_pos = 0;
        role_post(EV_TO_DEVICE);
    }
}

/* ======================================================================
 * IRQ, worker
 * ====================================================================== */
static void service(void)
{
    for (unsigned rounds = 0; rounds < 64 && h.started; rounds++) {
        u32 sts = dwc2_rd(DWC2_GINTSTS) & h.gintmsk;
        if (!sts)
            return;
        if (sts & GINT_DISCONNINT) {
            dwc2_wr(DWC2_GINTSTS, GINT_DISCONNINT);
            port_gone();
        }
        if (sts & GINT_PRTINT)
            port_irq();
        if (sts & GINT_HCHINT) {
            u32 haint = dwc2_rd(DWC2_HAINT);
            for (unsigned n = 0; n < h.n_ch; n++)
                if (haint & (1u << n))
                    chan_irq(n);
        }
        u32 other = sts & ~(GINT_DISCONNINT | GINT_PRTINT | GINT_HCHINT);
        if (other)
            dwc2_wr(DWC2_GINTSTS, other);
        flush_done();
        schedule();
    }
}

/* Mask the line at the interrupt controller (QEMU's DWC2 model does not
 * lower it for GAHBCFG.GlblIntrMsk); the worker unmasks it when done. */
static void hc_irq(int irq, void *arg)
{
    (void)arg;
    h.irqs++;
    cz_irq_disable(irq);
    cz_sem_post(&h.sem);
}

static void worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        cz_sem_wait(&h.sem, -1);
        while (cz_sem_wait(&h.sem, 0) == 0) {}
        if (h.started) {
            service();
            split_run_due();
        }
        flush_done();
        schedule();
        flush_done();
        if (h.started && h.irq_on)
            cz_irq_enable(CZ_IRQ_USB);
    }
}

/* ======================================================================
 * core bring-up / stop
 * ====================================================================== */
static int core_reset(void)
{
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_AHBIDLE, true, 100000))
        return -CZ_ETIMEDOUT;
    dwc2_wr(DWC2_GRSTCTL, dwc2_rd(DWC2_GRSTCTL) | GRSTCTL_CSFTRST);
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_CSFTRST, false, 50000))
        return -CZ_ETIMEDOUT;
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_AHBIDLE, true, 100000))
        return -CZ_ETIMEDOUT;
    return 0;
}

static void power_off(void)
{
    if (!h.powered)
        return;
    dwc2_wr(DWC2_GAHBCFG, 0);
    dwc2_wr(DWC2_GINTMSK, 0);
    cz_mbox_set_power_state(CZ_PWR_USB, false, true);
    h.powered = false;
}

/* Power, ID check, reset, UTMI+ PHY.  Leaves the force-mode bits clear, so
 * GOTGCTL.ConIDSts / GINTSTS.CurMod show the switch.  0 or <0. */
static int core_power_phy(void)
{
    if (!h.powered) {
        if (cz_mbox_set_power_state(CZ_PWR_USB, true, true) < 0) {
            h.last_error = "USB power domain";
            return -CZ_ENODEV;
        }
        h.powered = true;
    }
    h.snpsid = dwc2_rd(DWC2_GSNPSID);
    if ((h.snpsid & GSNPSID_ID_MASK) != GSNPSID_ID) {
        h.last_error = "no DWC_otg core";
        return -CZ_ENODEV;
    }
    dwc2_wr(DWC2_GAHBCFG, 0);
    dwc2_wr(DWC2_GINTMSK, 0);
    h.hwcfg2 = dwc2_rd(DWC2_GHWCFG2);
    h.hwcfg3 = dwc2_rd(DWC2_GHWCFG3);
    h.hwcfg4 = dwc2_rd(DWC2_GHWCFG4);
    if (GHWCFG2_ARCH(h.hwcfg2) != 2u) {
        h.last_error = "no internal DMA";
        return -CZ_ENODEV;
    }
    if (core_reset()) {
        h.last_error = "core reset";
        return -CZ_ETIMEDOUT;
    }
    bool w16 = GHWCFG4_UTMI_WIDTH(h.hwcfg4) != 0;
    u32 u = dwc2_rd(DWC2_GUSBCFG);
    u32 want = (u & ~(GUSBCFG_ULPI_UTMI_SEL | GUSBCFG_PHYSEL | GUSBCFG_PHYIF16)) |
               (w16 ? GUSBCFG_PHYIF16 : 0);
    if (want != u) {
        dwc2_wr(DWC2_GUSBCFG, want);
        if (core_reset()) {
            h.last_error = "core reset";
            return -CZ_ETIMEDOUT;
        }
    }
    u = dwc2_rd(DWC2_GUSBCFG);
    u &= ~(GUSBCFG_FORCEHOSTMODE | GUSBCFG_FORCEDEVMODE | GUSBCFG_HNPCAP | GUSBCFG_SRPCAP |
           GUSBCFG_TOUTCAL_MASK | GUSBCFG_USBTRDTIM_MASK);
    u |= GUSBCFG_TOUTCAL(7) | GUSBCFG_USBTRDTIM(w16 ? 5 : 9);
    dwc2_wr(DWC2_GUSBCFG, u);
    return 0;
}

/* Force host mode and wait for GINTSTS.CurMod.  0 or -1. */
static int force_host(void)
{
    u32 u = dwc2_rd(DWC2_GUSBCFG);
    dwc2_wr(DWC2_GUSBCFG, (u & ~GUSBCFG_FORCEDEVMODE) | GUSBCFG_FORCEHOSTMODE);
    cz_sleep_ms(25);                            /* databook: >= 25 ms */
    u64 t0 = cz_time_us();
    while (!(dwc2_rd(DWC2_GINTSTS) & GINT_CURMOD_HOST)) {
        if (cz_time_us() - t0 > 100000) {
            h.last_error = "core does not enter host mode";
            return -1;
        }
        cz_sleep_ms(1);
    }
    return 0;
}

int dwc2_switch_probe(void)
{
    /* ID pin, for the log only (see dwc2_priv.h) */
    char trace[96];
    size_t o = 0;
    int last = -1;
    trace[0] = 0;
    for (u32 t = 0; t <= ID_TRACE_MS; t += 10) {
        int id = (dwc2_rd(DWC2_GOTGCTL) & GOTGCTL_CONID_B) ? 1 : 0;
        if (id != last && o + 16 < sizeof(trace)) {
            o += (size_t)snprintf(trace + o, sizeof(trace) - o, " %s@%u", id ? "high" : "low", t);
            last = id;
        }
        cz_sleep_ms(10);
    }
    /* the hub: host mode + port power, wait for a connection */
    int pos = 0;
    u32 ms = 0, hprt = 0;
    if (force_host() == 0) {
        dwc2_wr(DWC2_HPRT0, hprt_rd() | HPRT_PWR);
        for (; ms <= HUB_PROBE_MS; ms += 5) {
            hprt = dwc2_rd(DWC2_HPRT0);
            if (hprt & HPRT_CONNSTS) {
                pos = 1;
                break;
            }
            cz_sleep_ms(5);
        }
        dwc2_wr(DWC2_HPRT0, hprt_rd() & ~HPRT_PWR);
    } else {
        pos = -CZ_EIO;
    }
    dwc2_wr(DWC2_GUSBCFG, dwc2_rd(DWC2_GUSBCFG) & ~(GUSBCFG_FORCEHOSTMODE | GUSBCFG_FORCEDEVMODE));
    if (core_reset())
        pos = -CZ_ETIMEDOUT;
    if (pos == 1)
        CZ_LOGI(TAG, "USB switch: Host (hub connected after %u ms; ID pin%s)", ms, trace);
    else
        CZ_LOGI(TAG, "USB switch: %s (no hub in %u ms, HPRT %08x; ID pin%s)",
                pos == 0 ? "Slave" : "unknown", HUB_PROBE_MS, hprt, trace);
    if (pos >= 0)
        h.switch_pos = pos;
    return pos;
}

/* 1 = switch on Host, 0 = Slave, <0 error.  Powers the core. */
static int read_switch(void)
{
    int r = core_power_phy();
    if (r)
        return r;
    return dwc2_switch_probe();
}

static void free_bounces(void)
{
    for (unsigned n = 0; n < DWC2_MAX_HOST_CH; n++) {
        if (h.ch[n].bounce)
            cz_dma_free(h.ch[n].bounce);
        h.ch[n].bounce = NULL;
    }
}

static int host_bringup(void)
{
    int r = core_power_phy();
    if (r)
        return r;
    /* forced: the ID pin is not reliable on this board (see switch_probe) */
    if (force_host())
        return -CZ_EIO;
    h.n_ch = CZ_MIN(GHWCFG2_NUM_HOST_CH(h.hwcfg2), (u32)DWC2_MAX_HOST_CH);
    h.max_pkts = CZ_MIN((1u << (GHWCFG3_PKT_W(h.hwcfg3) + 4)) - 1u, 1023u);
    for (unsigned n = 0; n < h.n_ch; n++) {
        if (!h.ch[n].bounce)
            h.ch[n].bounce = cz_dma_alloc(BOUNCE_SIZE, 64);
        if (!h.ch[n].bounce) {
            h.last_error = "out of DMA memory";
            return -CZ_ENOMEM;
        }
        h.ch[n].x = NULL;
    }

    dwc2_wr(DWC2_PCGCTL, 0);
    wr_mask(DWC2_HCFG, HCFG_FSLSPCLKSEL_MASK | HCFG_FSLSSUPP, 0);   /* 30/60 MHz, HS */
    /* FIFO RAM: RX, non-periodic TX, periodic TX */
    u32 depth = GHWCFG3_DFIFO_DEPTH(h.hwcfg3);
    u32 rx = RX_FIFO_WORDS, np = NP_TX_FIFO_WORDS, pt = P_TX_FIFO_WORDS;
    if (rx + np + pt > depth) {
        rx = depth / 2;
        np = depth / 4;
        pt = depth - rx - np;
    }
    dwc2_wr(DWC2_GRXFSIZ, rx);
    dwc2_wr(DWC2_GNPTXFSIZ, FIFOSIZE(rx, np));
    dwc2_wr(DWC2_HPTXFSIZ, FIFOSIZE(rx + np, pt));
    wr_mask(DWC2_GOTGCTL, GOTGCTL_HSTSETHNPEN, 0);
    dwc2_wr(DWC2_GRSTCTL, GRSTCTL_TXFFLSH | GRSTCTL_TXFNUM(GRSTCTL_TXFNUM_ALL));
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_TXFFLSH, false, 10000))
        return -CZ_ETIMEDOUT;
    dwc2_wr(DWC2_GRSTCTL, GRSTCTL_RXFFLSH);
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_RXFFLSH, false, 10000))
        return -CZ_ETIMEDOUT;
    /* halt every channel into a known state */
    for (unsigned n = 0; n < h.n_ch; n++) {
        u32 cc = dwc2_rd(DWC2_HCCHAR(n));
        if (cc & HCCHAR_CHENA)
            dwc2_wr(DWC2_HCCHAR(n), (cc & ~(HCCHAR_CHENA | HCCHAR_EPDIR_IN)) | HCCHAR_CHDIS);
    }
    for (unsigned n = 0; n < h.n_ch; n++) {
        u32 cc = dwc2_rd(DWC2_HCCHAR(n));
        if (cc & HCCHAR_CHENA) {
            dwc2_wr(DWC2_HCCHAR(n), (cc & ~HCCHAR_EPDIR_IN) | HCCHAR_CHENA | HCCHAR_CHDIS);
            wait_bits(DWC2_HCCHAR(n), HCCHAR_CHENA, false, 2000);
        }
        dwc2_wr(DWC2_HCINTMSK(n), 0);
        dwc2_wr(DWC2_HCINT(n), HCINT_ALL);
    }
    dwc2_wr(DWC2_HAINTMSK, (1u << h.n_ch) - 1u);
    /* interrupts: port, channels, disconnect, ID pin.  No SOF. */
    dwc2_wr(DWC2_GOTGINT, 0xFFFFFFFFu);
    dwc2_wr(DWC2_GINTSTS, 0xFFFFFFFFu);
    h.gintmsk = GINT_PRTINT | GINT_HCHINT | GINT_DISCONNINT;
    dwc2_wr(DWC2_GINTMSK, h.gintmsk);
    h.gahbcfg = GAHBCFG_GLBL_INTR_EN | GAHBCFG_DMA_EN | GAHBCFG_HBSTLEN(3);
    /* port power on: the hub (or a device) now sees the bus */
    dwc2_wr(DWC2_HPRT0, hprt_rd() | HPRT_PWR);
    return 0;
}

static int host_start(void)
{
    if (h.started)
        return 0;
    if (!h.worker) {
        cz_sem_init(&h.sem, 0);
        cz_sem_init(&h.port_sem, 0);
        h.worker = cz_thread_create("usbh-hc", worker_main, NULL, 16 * 1024, CZ_PRIO_NORMAL);
        if (!h.worker)
            return -CZ_ENOMEM;
    }
    h.port_conn = h.port_ena = false;
    h.root_speed = CZ_USB_SPEED_UNKNOWN;
    int r = host_bringup();
    if (r) {
        CZ_LOGW(TAG, "host mode failed: %s (%d)", h.last_error ? h.last_error : "?", r);
        power_off();
        return r;
    }
    h.started = true;
    cz_irq_register(CZ_IRQ_USB, hc_irq, NULL);
    h.irq_on = true;
    dwc2_wr(DWC2_GAHBCFG, h.gahbcfg);
    CZ_LOGI(TAG, "host mode on: core %x.%03x, %u channels, FIFO %u words", (h.snpsid >> 12) & 0xFu,
            h.snpsid & 0xFFFu, h.n_ch, GHWCFG3_DFIFO_DEPTH(h.hwcfg3));
    /* A device that is already there raises PrtConnDet after port power;
     * QEMU keeps the port connected across a stop / start instead. */
    if ((dwc2_rd(DWC2_HPRT0) & HPRT_CONNSTS) && !h.port_conn) {
        h.port_conn = true;
        if (cz_usbh_root_event)
            cz_usbh_root_event(true);
    }
    return 0;
}

static void host_stop(void)
{
    if (!h.started)
        return;
    abort_all();
    flush_done();
    h.started = false;                          /* submit fails from here on */
    h.port_conn = h.port_ena = false;
    if (cz_usbh_host_stopped)
        cz_usbh_host_stopped();                 /* drivers' disconnect callbacks */
    flush_done();
    /* no HPRT.PrtPwr = 0: the power domain goes off below (that resets the
     * core), and QEMU's model would detach its devices for good */
    if (h.irq_on) {
        cz_irq_unregister(CZ_IRQ_USB);
        h.irq_on = false;
    }
    power_off();
    free_bounces();
    CZ_LOGI(TAG, "host mode off (irqs %u, transfers %u, errors %u)", h.irqs, h.xfers, h.errors);
}

/* ======================================================================
 * role manager
 * ====================================================================== */
/* Called by the device-mode driver (dwc2.c, weak reference there). */
int dwc2_role_take(int role)
{
    if (role == CZ_USBH_ROLE_DEVICE) {
        if (h.role == CZ_USBH_ROLE_HOST)
            return -CZ_EBUSY;
        h.role = CZ_USBH_ROLE_DEVICE;
    }
    return 0;
}

void dwc2_role_give(int role)
{
    if (h.role == role)
        h.role = CZ_USBH_ROLE_NONE;
}

static void role_post(u32 ev)
{
    h.role_ev |= ev;
    if (h.role_thread)
        cz_sem_post(&h.role_sem);
}

/* Called by the device side (dwc2.c, its worker context: post, don't block).
 * host_lost: the PC went away while it ran.  id_event(true): it found the
 * hub when it started (switch on Host) and gave up the controller. */
void dwc2_role_host_lost(void)
{
    role_post(EV_HOST_LOST);
}

void dwc2_role_id_event(bool host_side)
{
    h.switch_pos = host_side ? 1 : 0;
    CZ_LOGI(TAG, "USB switch moved to %s", host_side ? "Host" : "Slave");
    role_post(host_side ? EV_TO_HOST : EV_TO_DEVICE);
}

static bool host_allowed(void) { return cz_setting_get_int("usb.host", 1) != 0; }

static void device_side_stop(void)
{
    cz_usb_console_info_t ci;
    memset(&ci, 0, sizeof(ci));
    if (cz_usb_console_info && cz_usb_console_info(&ci) == 0)
        h.console_was_on = ci.running || ci.paused;
    if (cz_usb_msc_stop)
        cz_usb_msc_stop();
    if (cz_usb_console_stop)
        cz_usb_console_stop();
}

static void device_side_start(void)
{
    if (cz_usb_console_start && (h.console_was_on || cz_setting_get_int("usb.console", 0)))
        cz_usb_console_start();
    h.console_was_on = false;
}

static void go_host(void)
{
    if (h.started || !host_allowed())
        return;
    if (h.role == CZ_USBH_ROLE_DEVICE)
        device_side_stop();
    if (h.role == CZ_USBH_ROLE_DEVICE) {
        CZ_LOGW(TAG, "device side still owns the controller");
        return;
    }
    h.role = CZ_USBH_ROLE_HOST;
    if (host_start()) {
        h.role = CZ_USBH_ROLE_NONE;
        device_side_start();
        return;
    }
    /* On the device the hub connects at once.  Without it this is not the
     * Host position after all: give the port back to the device side. */
    if (cz_platform() != CZ_PLATFORM_EMU) {
        u32 ms = 0;
        while (h.started && !(dwc2_rd(DWC2_HPRT0) & HPRT_CONNSTS) && ms < HUB_WAIT_MS) {
            cz_sleep_ms(10);
            ms += 10;
        }
        if (h.started && !(dwc2_rd(DWC2_HPRT0) & HPRT_CONNSTS)) {
            CZ_LOGW(TAG, "no hub on the root port after %u ms: back to the device side", ms);
            h.switch_pos = 0;
            host_stop();
            h.role = CZ_USBH_ROLE_NONE;
            device_side_start();
        } else if (h.started) {
            h.switch_pos = 1;
            CZ_LOGI(TAG, "USB switch: Host (hub connected after %u ms)", ms);
        }
    }
}

/* The device side holds the port but no PC uses it (never connected, gone,
 * or suspended), and it is not a USB drive session.  A flip to Host then
 * sends no event, so `usbhost check` has to look. */
static bool device_side_idle(void)
{
    dwc2_status_t st;
    memset(&st, 0, sizeof(st));
    dwc2_get_status(&st);
    if (st.started && st.connected && !st.suspended)
        return false;
    cz_msc_info_t mi;
    if (cz_usb_msc_info && cz_usb_msc_info(&mi) == 0 && mi.state != CZ_MSC_OFF)
        return false;
    return true;
}

/* The device side's PC went away: suspended, or disconnected.  The switch
 * may have moved to Host (the GL852G took the port) - or the PC sleeps or
 * the cable came out.  Still idle after a second: look for the hub
 * (go_host gives the port back when there is none).  A sleeping PC sees
 * the device leave and come back once; a PC that only suspends us for a
 * moment is left alone.  The device side reports this only after it was
 * connected, so a port without a PC is not probed over and over. */
static void host_lost(void)
{
    if (h.started || h.role != CZ_USBH_ROLE_DEVICE || !host_allowed())
        return;
    cz_sleep_ms(LOST_WAIT_MS);
    dwc2_status_t st;
    memset(&st, 0, sizeof(st));
    dwc2_get_status(&st);
    if (h.started || h.role != CZ_USBH_ROLE_DEVICE || !st.started || (st.connected && !st.suspended))
        return;
    cz_msc_info_t mi;
    if (cz_usb_msc_info && cz_usb_msc_info(&mi) == 0 && mi.state != CZ_MSC_OFF)
        return;                         /* USB drive mode: the USB app owns the port */
    CZ_LOGI(TAG, "the PC went away: USB switch on Host?  Looking for the hub");
    go_host();
}

static void go_device(void)
{
    if (h.started)
        host_stop();
    if (h.role == CZ_USBH_ROLE_HOST)
        h.role = CZ_USBH_ROLE_NONE;
    device_side_start();
}

/* EMU: QEMU's controller is host-only and the device side is the PV UDC, so
 * the host stack runs when QEMU has a USB device plugged in (-device usb-*). */
static void boot_emu(void)
{
    h.role = CZ_USBH_ROLE_HOST;
    if (host_start()) {
        h.role = CZ_USBH_ROLE_NONE;
        return;
    }
    cz_sleep_ms(100);
    if (!cz_hcd_port_connected()) {
        CZ_LOGD(TAG, "no USB device on the emulated root port");
        host_stop();
        h.role = CZ_USBH_ROLE_NONE;
    }
}

static void boot_hw(void)
{
    /* the device side checks the switch itself when it starts (console) */
    if (h.role == CZ_USBH_ROLE_DEVICE)
        return;
    if (cz_setting_get_int("usb.console", 0) && cz_usb_console_start)
        return;                         /* its autostart decides: see dwc2.c */
    int pos = read_switch();
    if (pos == 1) {
        CZ_LOGI(TAG, "USB switch on Host");
        go_host();
        if (!h.started)
            power_off();
    } else {
        if (pos == 0)
            CZ_LOGD(TAG, "USB switch on Slave");
        power_off();
    }
}

static void role_main(void *arg)
{
    (void)arg;
    for (;;) {
        cz_sem_wait(&h.role_sem, -1);
        u32 ev = h.role_ev;
        h.role_ev = 0;
        if (ev & EV_BOOT) {
            if (cz_platform() == CZ_PLATFORM_EMU)
                boot_emu();
            else if (host_allowed())
                boot_hw();
        }
        if ((ev & EV_TO_DEVICE) && h.started && cz_platform() != CZ_PLATFORM_EMU)
            go_device();
        if ((ev & EV_TO_HOST) && !h.started)
            go_host();
        if ((ev & EV_HOST_LOST) && cz_platform() != CZ_PLATFORM_EMU)
            host_lost();
    }
}

static int usbh_role_init(void)
{
    cz_sem_init(&h.role_sem, 0);
    h.role_thread = cz_thread_create("usbh-role", role_main, NULL, 8192, CZ_PRIO_NORMAL);
    if (!h.role_thread)
        return -CZ_ENOMEM;
    role_post(EV_BOOT);
    return 0;
}
CZ_INIT(usbh_role_init, CZ_INIT_APP);

/* ======================================================================
 * manual control and status
 * ====================================================================== */
int cz_usbh_start(void)
{
    if (h.started)
        return 0;
    if (h.role == CZ_USBH_ROLE_DEVICE)
        device_side_stop();
    if (h.role == CZ_USBH_ROLE_DEVICE)
        return -CZ_EBUSY;
    h.role = CZ_USBH_ROLE_HOST;
    int r = host_start();
    if (r)
        h.role = CZ_USBH_ROLE_NONE;
    return r;
}

void cz_usbh_stop(void)
{
    host_stop();
    if (h.role == CZ_USBH_ROLE_HOST)
        h.role = CZ_USBH_ROLE_NONE;
}

/* Re-read the switch (shell `usbhost check`): host side on Host.  1/0/<0. */
int cz_usbh_check_switch(void)
{
    if (h.started)
        return h.port_conn ? 1 : 0;
    if (h.role == CZ_USBH_ROLE_DEVICE) {
        if (!host_allowed() || !device_side_idle())
            return h.switch_pos;            /* a PC uses the port: Slave */
        go_host();                          /* back to the device side without a hub */
        return h.started ? 1 : 0;
    }
    int pos = read_switch();
    if (pos == 1)
        go_host();
    if (!h.started)
        power_off();
    return pos;
}

int cz_usbh_hc_info(cz_usbh_info_t *o)
{
    o->running = h.started;
    o->port_connected = h.started && h.port_conn;
    o->role = h.role;
    o->switch_pos = h.switch_pos;
    o->root_speed = h.port_ena ? h.root_speed : CZ_USB_SPEED_UNKNOWN;
    o->channels = h.n_ch;
    o->irqs = h.irqs;
    o->xfers = h.xfers;
    o->errors = h.errors;
    o->stalls = h.stalls;
    o->retries = h.retries;
    o->last_error = h.last_error;
    return 0;
}

/* Register / channel dump for `usbhost regs`. */
void cz_usbh_dump_regs(cz_tty_t *t)
{
    if (!h.powered) {
        cz_tty_printf(t, "controller is off\n");
        return;
    }
    cz_tty_printf(t, "GOTGCTL %08x GUSBCFG %08x GAHBCFG %08x GINTSTS %08x GINTMSK %08x\n",
                  dwc2_rd(DWC2_GOTGCTL), dwc2_rd(DWC2_GUSBCFG), dwc2_rd(DWC2_GAHBCFG),
                  dwc2_rd(DWC2_GINTSTS), dwc2_rd(DWC2_GINTMSK));
    cz_tty_printf(t, "HCFG %08x HFIR %08x HFNUM %08x HPRT0 %08x HAINT %08x HAINTMSK %08x\n",
                  dwc2_rd(DWC2_HCFG), dwc2_rd(DWC2_HFIR), dwc2_rd(DWC2_HFNUM), dwc2_rd(DWC2_HPRT0),
                  dwc2_rd(DWC2_HAINT), dwc2_rd(DWC2_HAINTMSK));
    for (unsigned n = 0; n < h.n_ch; n++) {
        cz_usbh_xfer_t *x = h.ch[n].x;
        cz_tty_printf(t, "ch%-2u %s HCCHAR %08x HCTSIZ %08x HCINT %03x", n, x ? "busy" : "free",
                      dwc2_rd(DWC2_HCCHAR(n)), dwc2_rd(DWC2_HCTSIZ(n)), dwc2_rd(DWC2_HCINT(n)));
        if (x)
            cz_tty_printf(t, "  dev %u ep %02x %s stage %u", x->dev ? x->dev->addr : 0, x->ep,
                          x->type == CZ_USB_EP_CONTROL ? "ctrl" : x->type == CZ_USB_EP_BULK ? "bulk"
                                                                                           : "intr",
                          h.ch[n].stage);
        cz_tty_printf(t, "\n");
    }
    unsigned q = 0, polls = 0;
    for (cz_usbh_xfer_t *x = h.q_head; x; x = x->hc_next)
        x->hc_due_ms ? polls++ : q++;
    cz_tty_printf(t, "waiting for a channel: %u, between two polls: %u\n", q, polls);
}
