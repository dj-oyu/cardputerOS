/* DWC2 USB device controller driver ("dwc2", include/cz/usb_udc.h).
 *
 * The BCM2837 (RP3A0 / CM0) USB block is a Synopsys DWC_otg 2.80a core with
 * an internal UTMI+ high-speed PHY.  On the Cardputer Zero the Host/Slave
 * switch routes the right-hand USB-C port to it in Slave mode.  This driver
 * runs the core in device mode:
 *
 *   - Slave (PIO) mode with dedicated TX FIFOs: OUT data and SETUP packets are
 *     popped from the shared RX FIFO (GRXSTSP + FIFO reads), IN data is pushed
 *     into a per-endpoint TX FIFO.  No DMA, so no cache maintenance and any
 *     buffer alignment works.  Why PIO: docs/modules/usb-dwc2.md.
 *   - Interrupts: the IRQ handler only clears GAHBCFG.GlblIntrMsk (which
 *     drops the interrupt line) and posts the worker semaphore.  The worker
 *     thread handles every event, runs every gadget callback and request
 *     completion, then sets GlblIntrMsk again.  SOF and other periodic
 *     interrupts stay masked: no wakeups while idle, suspended or waiting
 *     for a host.
 *   - Request completions are always deferred to a "done" list that only the
 *     worker flushes at its top level, so a completion never runs nested in a
 *     cz_udc_* call made by the gadget (contract in usb_udc.h).
 *
 * Register semantics: Synopsys databook naming; Linux drivers/usb/dwc2 and
 * Circle's dwusbgadget were read to understand the hardware behaviour only.
 */
#include <string.h>
#include <cz/kernel.h>
#include <cz/soc.h>
#include "dwc2_priv.h"

#define TAG "dwc2"

extern int cz_udc_register_driver(const cz_udc_driver_t *drv) DWC2_WEAK_REF;
/* Host/Slave role manager (dwc2_host.c): the controller has one owner. */
extern int  dwc2_role_take(int role) DWC2_WEAK_REF;
extern void dwc2_role_give(int role) DWC2_WEAK_REF;
extern void dwc2_role_id_event(bool host_side) DWC2_WEAK_REF;
extern void dwc2_role_host_lost(void) DWC2_WEAK_REF;
extern int  dwc2_switch_probe(void) DWC2_WEAK_REF;
#define DWC2_ROLE_DEVICE 1          /* CZ_USBH_ROLE_DEVICE (cz/usb_host.h) */

/* ---- tunables ----------------------------------------------------------------- */
#define RX_FIFO_WORDS    2048u      /* 8 KiB: 15 HS packets of OUT buffering       */
#define MIN_RX_WORDS     512u
#define EP0_FIFO_WORDS   64u
#define BIG_FIFO_WORDS   1024u      /* first TX FIFO: 8 HS packets (bulk IN)        */
#define SMALL_FIFO_WORDS 128u       /* the others: one HS packet each               */
#define EP0_MPS          64u
#define CHUNK_MAX        65536u     /* bytes programmed per transfer (PIO: no limit
                                       really needed, keeps PktCnt small)            */
#define YIELD_US         2000u      /* worker yields to other threads this often   */
#define RX_BATCH         32         /* RX FIFO entries per service round            */
#define STOP_WAIT_US     2000u      /* bounded waits of endpoint stop procedures    */
#define QUEUED_KEY       0xD3C2B1A0u

enum { EP0_IDLE, EP0_SETUP_CB, EP0_DATA_IN, EP0_DATA_OUT, EP0_STATUS_IN, EP0_STATUS_OUT };
static const char *const ep0_state_names[] = { "idle", "setup", "data-in", "data-out",
                                               "status-in", "status-out" };

typedef struct dwc2_ep {
    u8   num;
    bool in;
    bool enabled;
    bool halted;
    bool busy;              /* a transfer is programmed in the hardware        */
    bool stopping;          /* hardware stop in progress: do not restart       */
    bool short_pkt;         /* OUT: short packet in this chunk                 */
    bool overflow;          /* OUT: more data than room in the request         */
    u8   type;
    u8   fifo;              /* IN: dedicated TX FIFO number                    */
    u16  mps;
    u32  chunk_max;
    cz_usb_req_t *head, *tail;
    u32  xfer_off;          /* request offset of the programmed chunk          */
    u32  xfer_len;          /* bytes programmed (OUT: packets * mps)           */
    u32  xfer_pkts;
    u32  loaded;            /* IN: bytes pushed into the TX FIFO               */
} dwc2_ep_t;

/* per-request private state (udc_priv[]) */
#define RQ_TAG      0       /* (uintptr_t)r ^ QUEUED_KEY while owned by us     */
#define RQ_FLAGS    1
#define  RQF_STARTED 1u
#define  RQF_ZLP     2u     /* IN: a ZLP still has to follow the data          */

static struct {
    /* life cycle */
    bool  started, powered, connected, configured, suspended, reset_pending;
    bool  bvalid_override, force_fs, caps_valid;
    bool  host_side;        /* start refused: the switch is on Host           */
    int   speed;
    u8    address;
    u32   gen;              /* ++ on every bus reset / disconnect / stop       */
    const cz_usb_gadget_ops_t *ops;
    void *ctx;
    int   last_err;
    const char *step;
    /* hardware */
    u32   snpsid, hwcfg1, hwcfg2, hwcfg3, hwcfg4;
    unsigned n_eps, n_fifos;
    u32   max_xfer, max_pkts;
    u16   cap_rx, cap_ep0, cap_tx[DWC2_MAX_EPS];
    dwc2_fifo_layout_t fifo;
    u16   fifo_used;
    /* register shadows */
    u32   gahbcfg, gintmsk, daintmsk, empmsk, diepmsk, doepmsk;
    /* endpoints */
    dwc2_ep_t in[DWC2_MAX_EPS], out[DWC2_MAX_EPS];
    /* ep0 */
    int   ep0_state;
    cz_usb_setup_t setup, setup_rx;
    bool  setup_valid, setup_pending;
    cz_usb_req_t *ep0_req;
    u32   ep0_len, ep0_done, ep0_inflight;
    bool  ep0_zlp, ep0_short, ep0_overflow;
    /* worker */
    cz_thread_t *worker;
    cz_sem_t sem, stop_done;
    volatile bool stop_req;
    cz_usb_req_t *done_head, *done_tail;
    /* statistics */
    u32   irqs, resets, setups, errors, stalls, timeouts, suspends, disconnects, sessions;
    u32   rx_dropped, ep0_aborts, worker_rounds;
    u64   in_bytes, out_bytes;
} d;

/* ======================================================================
 * small helpers
 * ====================================================================== */
static inline void wr_mask(u32 off, u32 clear, u32 set)
{
    dwc2_wr(off, (dwc2_rd(off) & ~clear) | set);
}

/* DxEPCTL read-modify-write that never re-triggers action bits and never
 * writes back an EPEna the core may have cleared in the meantime (writing
 * EPEna = 0 has no effect, only EPDis disables).                         */
static inline void epctl_set(u32 off, u32 clear, u32 set)
{
    dwc2_wr(off, (dwc2_rd(off) & ~(clear | EPCTL_ACTION_BITS | EPCTL_EPENA)) | set);
}

/* Poll until (reg & mask) is all set / all clear.  Bounded. */
static int wait_bits(u32 off, u32 mask, bool set, u32 timeout_us)
{
    u64 t0 = cz_time_us();
    for (;;) {
        u32 v = dwc2_rd(off) & mask;
        if (set ? v == mask : v == 0)
            return 0;
        if (cz_time_us() - t0 >= timeout_us)
            return -CZ_ETIMEDOUT;
        cz_delay_us(1);
    }
}

static int flush_tx(unsigned fifo)
{
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_AHBIDLE, true, 10000))
        d.timeouts++;
    dwc2_wr(DWC2_GRSTCTL, GRSTCTL_TXFNUM(fifo) | GRSTCTL_TXFFLSH);
    int r = wait_bits(DWC2_GRSTCTL, GRSTCTL_TXFFLSH, false, 10000);
    if (r)
        d.timeouts++;
    cz_delay_us(1);         /* >= 3 PHY clocks */
    return r;
}

static int flush_rx(void)
{
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_AHBIDLE, true, 10000))
        d.timeouts++;
    dwc2_wr(DWC2_GRSTCTL, GRSTCTL_RXFFLSH);
    int r = wait_bits(DWC2_GRSTCTL, GRSTCTL_RXFFLSH, false, 10000);
    if (r)
        d.timeouts++;
    cz_delay_us(1);
    return r;
}

static void set_gintmsk(u32 m) { d.gintmsk = m; dwc2_wr(DWC2_GINTMSK, m); }
static void set_daintmsk(u32 m) { d.daintmsk = m; dwc2_wr(DWC2_DAINTMSK, m); }
static void empmsk(unsigned n, bool on)
{
    u32 m = on ? d.empmsk | (1u << n) : d.empmsk & ~(1u << n);
    if (m != d.empmsk) {
        d.empmsk = m;
        dwc2_wr(DWC2_DIEPEMPMSK, m);
    }
}

static void kick(void) { if (d.worker) cz_sem_post(&d.sem); }

/* ---- FIFO data movement (PIO) ------------------------------------------------ */
static void fifo_write(unsigned ep, const u8 *src, u32 len)
{
    u32 off = DWC2_FIFO(ep);
    if (((uintptr_t)src & 3u) == 0) {
        const u32 *w = (const u32 *)src;
        for (u32 n = len / 4; n; n--)
            dwc2_wr(off, *w++);
        src = (const u8 *)w;
    } else {
        for (u32 n = len / 4; n; n--, src += 4) {
            u32 v;
            memcpy(&v, src, 4);
            dwc2_wr(off, v);
        }
    }
    if (len & 3u) {
        u32 v = 0;
        memcpy(&v, src, len & 3u);
        dwc2_wr(off, v);
    }
}

/* Pop a received packet of bcnt bytes: the first `take` bytes go to dst, the
 * rest is discarded.  Every word of the packet is read (the RX FIFO is word
 * based and the next status entry follows the last data word).           */
static void fifo_read(unsigned ep, u8 *dst, u32 take, u32 bcnt)
{
    u32 off = DWC2_FIFO(ep);
    u32 words = (bcnt + 3) / 4, full = take / 4;
    if (((uintptr_t)dst & 3u) == 0) {
        u32 *w = (u32 *)dst;
        for (u32 n = full; n; n--)
            *w++ = dwc2_rd(off);
    } else {
        for (u32 n = 0; n < full; n++) {
            u32 v = dwc2_rd(off);
            memcpy(dst + n * 4, &v, 4);
        }
    }
    words -= full;
    if (take & 3u) {
        u32 v = dwc2_rd(off);
        memcpy(dst + full * 4, &v, take & 3u);
        words--;
    }
    while (words--)
        (void)dwc2_rd(off);
}

/* ---- request lists -------------------------------------------------------------- */
static inline bool rq_owned(const cz_usb_req_t *r)
{
    return r->udc_priv[RQ_TAG] == ((uintptr_t)r ^ QUEUED_KEY);
}

static void rq_push(dwc2_ep_t *ep, cz_usb_req_t *r)
{
    r->udc_next = NULL;
    if (ep->tail)
        ep->tail->udc_next = r;
    else
        ep->head = r;
    ep->tail = r;
}

static cz_usb_req_t *rq_pop(dwc2_ep_t *ep)
{
    cz_usb_req_t *r = ep->head;
    if (r) {
        ep->head = r->udc_next;
        if (!ep->head)
            ep->tail = NULL;
        r->udc_next = NULL;
    }
    return r;
}

static bool rq_unlink(dwc2_ep_t *ep, cz_usb_req_t *r)
{
    cz_usb_req_t *prev = NULL;
    for (cz_usb_req_t *p = ep->head; p; prev = p, p = p->udc_next) {
        if (p != r)
            continue;
        if (prev)
            prev->udc_next = p->udc_next;
        else
            ep->head = p->udc_next;
        if (ep->tail == p)
            ep->tail = prev;
        p->udc_next = NULL;
        return true;
    }
    return false;
}

/* Hand a finished request to the worker; complete() runs from flush_done(). */
static void rq_done(cz_usb_req_t *r, int status)
{
    r->status = status;
    if (r->actual > r->length)
        r->actual = r->length;
    r->udc_next = NULL;
    if (d.done_tail)
        d.done_tail->udc_next = r;
    else
        d.done_head = r;
    d.done_tail = r;
}

static void kill_queue(dwc2_ep_t *ep, int status)
{
    cz_usb_req_t *r;
    while ((r = rq_pop(ep)))
        rq_done(r, status);
}

/* Worker only (top level): run the completion callbacks. */
static void flush_done(void)
{
    cz_usb_req_t *r;
    while ((r = d.done_head)) {
        d.done_head = r->udc_next;
        if (!d.done_head)
            d.done_tail = NULL;
        r->udc_next = NULL;
        r->udc_priv[RQ_TAG] = 0;      /* the gadget may queue it again in complete() */
        if (r->complete)
            r->complete(r);
    }
}

static dwc2_ep_t *ep_of(u8 addr)
{
    unsigned n = addr & 0x0Fu;
    if ((addr & 0x70u) || n == 0 || n >= d.n_eps)
        return NULL;
    return (addr & 0x80u) ? &d.in[n] : &d.out[n];
}

/* ======================================================================
 * FIFO RAM layout (portable, unit tested)
 * ====================================================================== */
int dwc2_fifo_layout(u32 total, u32 cap_rx, u32 cap_ep0, const u16 *cap_tx, unsigned n_fifos,
                     dwc2_fifo_layout_t *o)
{
    memset(o, 0, sizeof(*o));
    if (n_fifos > DWC2_MAX_EPS - 1)
        n_fifos = DWC2_MAX_EPS - 1;
    u32 rx = RX_FIFO_WORDS, ep0 = EP0_FIFO_WORDS;
    if (cap_rx && rx > cap_rx)
        rx = cap_rx;
    if (cap_ep0 && ep0 > cap_ep0)
        ep0 = cap_ep0;
    if (ep0 < 16 || rx < 64)
        return -CZ_ENOSPC;
    u32 tx[DWC2_MAX_EPS] = { 0 };
    for (unsigned f = 1; f <= n_fifos; f++) {
        tx[f] = f == 1 ? BIG_FIFO_WORDS : SMALL_FIFO_WORDS;
        if (cap_tx && cap_tx[f] && tx[f] > cap_tx[f])
            tx[f] = cap_tx[f];
    }
    unsigned n = n_fifos;
    for (;;) {
        u32 sum = rx + ep0;
        for (unsigned f = 1; f <= n; f++)
            sum += tx[f];
        if (sum <= total)
            break;
        u32 over = sum - total;
        if (rx > MIN_RX_WORDS) {                     /* shrink RX first ...       */
            u32 cut = CZ_MIN(over, rx - MIN_RX_WORDS);
            rx -= cut;
        } else if (n >= 1 && tx[1] > SMALL_FIFO_WORDS) {   /* ... then FIFO 1 ... */
            u32 cut = CZ_MIN(over, tx[1] - SMALL_FIFO_WORDS);
            tx[1] -= cut;
        } else if (n > 1) {                          /* ... then drop FIFOs       */
            tx[n--] = 0;
        } else if (n == 1 && tx[1] > 16) {
            tx[1] -= CZ_MIN(over, tx[1] - 16);
        } else if (rx > 64) {
            rx -= CZ_MIN(over, rx - 64);
        } else {
            return -CZ_ENOSPC;
        }
    }
    o->rx = (u16)rx;
    u32 addr = rx;
    o->tx_start[0] = (u16)addr;
    o->tx_depth[0] = (u16)ep0;
    addr += ep0;
    for (unsigned f = 1; f <= n; f++) {
        o->tx_start[f] = (u16)addr;
        o->tx_depth[f] = (u16)tx[f];
        addr += tx[f];
    }
    o->n_tx = (u8)n;
    o->end = (u16)addr;
    return 0;
}

/* Prefer TX FIFO n for IN endpoint n: then "DTXFSTSn" means the same thing
 * whether the core indexes it by FIFO (Linux's reading) or by endpoint. */
static int fifo_alloc(unsigned ep, u16 mps, int type)
{
    u32 need = (mps + 3u) / 4u;
    if (ep <= d.fifo.n_tx && !(d.fifo_used & (1u << ep)) && d.fifo.tx_depth[ep] >= need) {
        d.fifo_used |= (u16)(1u << ep);
        return (int)ep;
    }
    int best = -1;
    for (unsigned f = 1; f <= d.fifo.n_tx; f++) {
        if ((d.fifo_used & (1u << f)) || d.fifo.tx_depth[f] < need)
            continue;
        if (best < 0 ||
            (type == CZ_USB_EP_BULK ? d.fifo.tx_depth[f] > d.fifo.tx_depth[best]
                                    : d.fifo.tx_depth[f] < d.fifo.tx_depth[best]))
            best = (int)f;
    }
    if (best > 0)
        d.fifo_used |= (u16)(1u << best);
    return best;
}

/* ======================================================================
 * endpoint hardware stop procedures (databook "disabling an endpoint")
 * ====================================================================== */
static bool rx_one(void);

/* IN endpoint n: NAK, wait NAK effective, disable, wait, flush its TX FIFO. */
static void in_hw_stop(unsigned n, unsigned fifo)
{
    if (dwc2_rd(DWC2_DIEPCTL(n)) & EPCTL_EPENA) {
        epctl_set(DWC2_DIEPCTL(n), 0, EPCTL_SNAK);
        if (wait_bits(DWC2_DIEPINT(n), EPINT_INEPNAKEFF, true, STOP_WAIT_US))
            d.timeouts++;
        if (dwc2_rd(DWC2_DIEPCTL(n)) & EPCTL_EPENA) {
            epctl_set(DWC2_DIEPCTL(n), 0, EPCTL_EPDIS | EPCTL_SNAK);
            if (wait_bits(DWC2_DIEPINT(n), EPINT_EPDISBLD, true, STOP_WAIT_US))
                d.timeouts++;
        }
    }
    /* a completion latched before the stop must not finish the next transfer */
    dwc2_wr(DWC2_DIEPINT(n), EPINT_EPDISBLD | EPINT_INEPNAKEFF | EPINT_XFERCOMPL | EPINT_TIMEOUT);
    flush_tx(fifo);
    empmsk(n, false);
}

/* OUT endpoint n (n >= 1): global OUT NAK (in slave mode it becomes effective
 * once its marker is popped from the RX FIFO, so the entries in front of it
 * are processed on the way), disable the endpoint, clear the global NAK.  */
static void out_hw_stop(unsigned n)
{
    if (!(dwc2_rd(DWC2_DOEPCTL(n)) & EPCTL_EPENA))
        return;
    bool own_nak = !(dwc2_rd(DWC2_GINTSTS) & GINT_GOUTNAKEFF);
    if (own_nak) {
        wr_mask(DWC2_DCTL, 0, DCTL_SGOUTNAK);
        u64 t0 = cz_time_us();
        for (;;) {
            u32 g = dwc2_rd(DWC2_GINTSTS);
            if (g & GINT_GOUTNAKEFF)
                break;
            if (g & GINT_RXFLVL) {
                rx_one();
                continue;
            }
            if (cz_time_us() - t0 >= STOP_WAIT_US) {
                d.timeouts++;
                break;
            }
            cz_delay_us(1);
        }
    }
    if (dwc2_rd(DWC2_DOEPCTL(n)) & EPCTL_EPENA) {
        epctl_set(DWC2_DOEPCTL(n), 0, EPCTL_EPDIS | EPCTL_SNAK);
        if (wait_bits(DWC2_DOEPINT(n), EPINT_EPDISBLD, true, STOP_WAIT_US))
            d.timeouts++;
    }
    dwc2_wr(DWC2_DOEPINT(n), EPINT_EPDISBLD | EPINT_XFERCOMPL);
    if (own_nak)
        wr_mask(DWC2_DCTL, 0, DCTL_CGOUTNAK);
}

/* Stop the active transfer of ep (IN or OUT) keeping the request queued.
 * IN: actual = bytes the host acknowledged (whole packets).             */
static void ep_abort_xfer(dwc2_ep_t *ep)
{
    bool was = ep->stopping;
    ep->stopping = true;
    if (ep->in) {
        in_hw_stop(ep->num, ep->fifo);
        if (ep->busy && ep->head) {
            u32 left = TSIZ_GET_PKTCNT(dwc2_rd(DWC2_DIEPTSIZ(ep->num)));
            u32 sent = left <= ep->xfer_pkts ? (ep->xfer_pkts - left) * ep->mps : 0;
            ep->head->actual = ep->xfer_off + CZ_MIN(sent, ep->xfer_len);
        }
    } else {
        out_hw_stop(ep->num);
    }
    ep->busy = false;
    ep->stopping = was;
}

/* ======================================================================
 * bulk / interrupt transfers
 * ====================================================================== */
static void in_fill(dwc2_ep_t *ep)
{
    cz_usb_req_t *r = ep->head;
    if (!ep->busy || !r)
        return;
    u32 room = 0;
    while (ep->loaded < ep->xfer_len) {
        u32 pkt = CZ_MIN((u32)ep->mps, ep->xfer_len - ep->loaded);
        u32 words = (pkt + 3) / 4;
        if (room < words) {
            room = dwc2_rd(DWC2_DTXFSTS(ep->fifo)) & 0xFFFFu;
            if (room < words)
                break;
        }
        fifo_write(ep->num, (const u8 *)r->buf + ep->xfer_off + ep->loaded, pkt);
        ep->loaded += pkt;
        room -= words;
    }
    empmsk(ep->num, ep->loaded < ep->xfer_len);
}

static void ep_start(dwc2_ep_t *ep)
{
    cz_usb_req_t *r = ep->head;
    if (!r || ep->busy || ep->halted || !ep->enabled || ep->stopping || !d.started)
        return;
    unsigned n = ep->num;
    u32 mps = ep->mps;
    if (!(r->udc_priv[RQ_FLAGS] & RQF_STARTED)) {
        r->udc_priv[RQ_FLAGS] = RQF_STARTED;
        r->actual = 0;
        if (ep->in && r->zero && r->length && r->length % mps == 0)
            r->udc_priv[RQ_FLAGS] |= RQF_ZLP;
    }
    u32 rest = r->length - r->actual;
    if (ep->in) {
        u32 len, pkts;
        if (rest) {
            len = CZ_MIN(rest, ep->chunk_max);
            pkts = (len + mps - 1) / mps;
        } else {                        /* zero-length request or trailing ZLP */
            r->udc_priv[RQ_FLAGS] &= ~(uintptr_t)RQF_ZLP;
            len = 0;
            pkts = 1;
        }
        ep->xfer_off = r->actual;
        ep->xfer_len = len;
        ep->xfer_pkts = pkts;
        ep->loaded = 0;
        ep->busy = true;
        dwc2_wr(DWC2_DIEPTSIZ(n), TSIZ_MC(1) | TSIZ_PKTCNT(pkts) | TSIZ_XFERSIZE(len));
        epctl_set(DWC2_DIEPCTL(n), 0, EPCTL_EPENA | EPCTL_CNAK);
        in_fill(ep);
    } else {
        u32 len = CZ_MIN(rest, ep->chunk_max);
        u32 pkts = len ? (len + mps - 1) / mps : 1;
        ep->xfer_off = r->actual;
        ep->xfer_len = pkts * mps;      /* OUT: whole packets (databook)   */
        ep->xfer_pkts = pkts;
        ep->short_pkt = false;
        ep->overflow = false;
        ep->busy = true;
        dwc2_wr(DWC2_DOEPTSIZ(n), TSIZ_PKTCNT(pkts) | TSIZ_XFERSIZE(pkts * mps));
        epctl_set(DWC2_DOEPCTL(n), 0, EPCTL_EPENA | EPCTL_CNAK);
    }
}

/* IN XferCompl: the programmed chunk went out completely. */
static void in_done(dwc2_ep_t *ep)
{
    cz_usb_req_t *r = ep->head;
    if (!ep->busy || !r)
        return;
    ep->busy = false;
    empmsk(ep->num, false);
    if (ep->loaded < ep->xfer_len)
        d.errors++;                     /* cannot happen: completion before load */
    r->actual = ep->xfer_off + ep->xfer_len;
    d.in_bytes += ep->xfer_len;
    if (r->actual < r->length || (r->udc_priv[RQ_FLAGS] & RQF_ZLP)) {
        ep_start(ep);                   /* next chunk / trailing ZLP */
        return;
    }
    rq_pop(ep);
    rq_done(r, 0);
    ep_start(ep);
}

static void out_rx(dwc2_ep_t *ep, u32 bcnt)
{
    cz_usb_req_t *r = ep->head;
    if (!ep->busy || !r) {
        fifo_read(ep->num, NULL, 0, bcnt);
        d.rx_dropped++;
        return;
    }
    u32 room = r->length - r->actual;
    u32 take = CZ_MIN(bcnt, room);
    fifo_read(ep->num, (u8 *)r->buf + r->actual, take, bcnt);
    r->actual += take;
    d.out_bytes += take;
    if (take < bcnt)
        ep->overflow = true;
    if (bcnt < ep->mps)
        ep->short_pkt = true;
}

/* OUT transfer completed (RX FIFO "OUT done" entry popped). */
static void out_done(dwc2_ep_t *ep)
{
    cz_usb_req_t *r = ep->head;
    if (!ep->busy || !r)
        return;
    ep->busy = false;
    if (!ep->overflow && !ep->short_pkt && r->actual < r->length) {
        ep_start(ep);                   /* buffer not full yet: next chunk */
        return;
    }
    rq_pop(ep);
    rq_done(r, ep->overflow ? -CZ_EIO : 0);
    ep_start(ep);
}

/* ======================================================================
 * ep0 (control) state machine
 * ====================================================================== */
/* ep0 OUT: always enabled so SETUPs land in the RX FIFO (SUPCnt 3, room
 * for back-to-back SETUPs).  data: also accept one OUT data / status
 * packet (CNAK); otherwise OUT tokens are NAKed.                       */
static void ep0_arm_out(bool data)
{
    if (dwc2_rd(DWC2_DOEPCTL(0)) & EPCTL_EPENA) {
        if (data)
            epctl_set(DWC2_DOEPCTL(0), 0, EPCTL_CNAK);
        return;
    }
    /* one 64-byte window whatever comes next: valid whether or not the core
     * keeps EPEna set after a SETUP (SETUPs only count down SUPCnt)      */
    dwc2_wr(DWC2_DOEPTSIZ(0), TSIZ_SUPCNT(3) | TSIZ_PKTCNT(1) | TSIZ_XFERSIZE(EP0_MPS));
    epctl_set(DWC2_DOEPCTL(0), 0, EPCTL_EPENA | (data ? EPCTL_CNAK : 0));
}

static void ep0_in_send(u32 n)
{
    d.ep0_inflight = n;
    dwc2_wr(DWC2_DIEPTSIZ(0), TSIZ_PKTCNT(1) | TSIZ_XFERSIZE(n));
    epctl_set(DWC2_DIEPCTL(0), 0, EPCTL_EPENA | EPCTL_CNAK);
    if (n)
        fifo_write(0, (const u8 *)d.ep0_req->buf + d.ep0_done, n);
}

static void ep0_finish_req(int status)
{
    cz_usb_req_t *r = d.ep0_req;
    if (!r)
        return;
    d.ep0_req = NULL;
    r->actual = d.ep0_done;
    rq_done(r, status);
}

static void ep0_status_in(void)
{
    d.ep0_state = EP0_STATUS_IN;
    dwc2_wr(DWC2_DIEPTSIZ(0), TSIZ_PKTCNT(1) | TSIZ_XFERSIZE(0));
    epctl_set(DWC2_DIEPCTL(0), 0, EPCTL_EPENA | EPCTL_CNAK);
    ep0_arm_out(false);
}

static void ep0_in_next(void)
{
    u32 left = d.ep0_len - d.ep0_done;
    if (left) {
        ep0_in_send(CZ_MIN(left, EP0_MPS));
        return;
    }
    if (d.ep0_zlp) {
        d.ep0_zlp = false;
        ep0_in_send(0);
        return;
    }
    ep0_finish_req(0);
    d.ep0_state = EP0_STATUS_OUT;
    ep0_arm_out(true);
}

/* End whatever control transfer is in progress. */
static void ep0_abort(int status)
{
    if (dwc2_rd(DWC2_DIEPCTL(0)) & EPCTL_EPENA)
        in_hw_stop(0, 0);
    if (d.ep0_req)
        d.ep0_aborts++;
    ep0_finish_req(status);
    d.ep0_state = EP0_IDLE;
    d.ep0_inflight = 0;
    d.ep0_zlp = false;
}

static void ep0_stall(void)
{
    d.stalls++;
    epctl_set(DWC2_DIEPCTL(0), 0, EPCTL_STALL);
    epctl_set(DWC2_DOEPCTL(0), 0, EPCTL_STALL);
    d.ep0_state = EP0_IDLE;
    ep0_arm_out(false);                 /* the core clears STALL on the next SETUP */
}

static void ep0_in_xfercompl(void)
{
    switch (d.ep0_state) {
    case EP0_DATA_IN:
        d.ep0_done += d.ep0_inflight;
        d.in_bytes += d.ep0_inflight;
        d.ep0_inflight = 0;
        ep0_in_next();
        break;
    case EP0_STATUS_IN:
        d.ep0_state = EP0_IDLE;
        ep0_arm_out(false);
        break;
    default:
        break;
    }
}

static void ep0_rx(u32 bcnt)
{
    if (d.ep0_state == EP0_DATA_OUT && d.ep0_req) {
        cz_usb_req_t *r = d.ep0_req;
        u32 room = r->length > d.ep0_done ? r->length - d.ep0_done : 0;
        room = CZ_MIN(room, d.ep0_len - d.ep0_done);
        u32 take = CZ_MIN(bcnt, room);
        fifo_read(0, (u8 *)r->buf + d.ep0_done, take, bcnt);
        if (take < bcnt)
            d.ep0_overflow = true;
        d.ep0_done += take;
        d.out_bytes += take;
        if (bcnt < EP0_MPS)
            d.ep0_short = true;
        return;
    }
    fifo_read(0, NULL, 0, bcnt);        /* status-stage ZLP or stale data */
    if (bcnt)
        d.rx_dropped++;
}

static void ep0_out_done(void)
{
    switch (d.ep0_state) {
    case EP0_DATA_OUT:
        if (d.ep0_overflow) {
            ep0_finish_req(-CZ_EIO);
            ep0_stall();
        } else if (d.ep0_short || d.ep0_done >= d.ep0_len) {
            ep0_finish_req(0);
            ep0_status_in();
        } else {
            ep0_arm_out(true);
        }
        break;
    case EP0_STATUS_OUT:
        d.ep0_state = EP0_IDLE;
        ep0_arm_out(false);
        break;
    default:
        ep0_arm_out(false);
        break;
    }
}

static void dispatch_setup(void)
{
    d.setup_pending = false;
    cz_usb_setup_t s = d.setup;
    d.setups++;
    ep0_abort(-CZ_EIO);                 /* a new SETUP ends the previous transfer */
    flush_done();                       /* (worker top level) the gadget sees that
                                           completion before the new setup()   */
    if (!d.started)
        return;
    d.ep0_done = 0;
    d.ep0_short = d.ep0_overflow = false;

    if (s.bmRequestType == 0x00 && s.bRequest == 5 /* SET_ADDRESS */) {
        if (s.wValue > 127 || s.wIndex || s.wLength) {
            ep0_stall();
            return;
        }
        /* DCFG before the status stage: the core switches to the new
         * address once the status IN transaction has completed.          */
        wr_mask(DWC2_DCFG, DCFG_DEVADDR_MASK, DCFG_DEVADDR(s.wValue));
        d.address = (u8)s.wValue;
        ep0_status_in();
        return;
    }
    if (!d.ops || !d.ops->setup) {
        ep0_stall();
        return;
    }
    d.ep0_state = EP0_SETUP_CB;
    u32 gen = d.gen;
    int r = d.ops->setup(d.ctx, &s);
    if (!d.started || d.gen != gen || d.ep0_state != EP0_SETUP_CB)
        return;                         /* stopped / reset / ep0 halted meanwhile */
    if (r < 0) {
        ep0_finish_req(-CZ_EIO);
        ep0_stall();
        return;
    }
    if (s.wLength == 0) {               /* (ep_queue refuses ep0 requests here) */
        ep0_status_in();
        return;
    }
    if (!d.ep0_req) {
        CZ_LOGW(TAG, "setup %02x %02x: no data stage request queued, stalling", s.bmRequestType,
                s.bRequest);
        ep0_stall();
        return;
    }
    if (s.bmRequestType & 0x80) {
        d.ep0_len = CZ_MIN(d.ep0_req->length, (u32)s.wLength);
        d.ep0_zlp = d.ep0_len < s.wLength && d.ep0_len % EP0_MPS == 0;
        d.ep0_state = EP0_DATA_IN;
        ep0_arm_out(false);             /* a new SETUP may abort the data stage */
        ep0_in_next();
    } else {
        d.ep0_len = s.wLength;
        d.ep0_state = EP0_DATA_OUT;
        ep0_arm_out(true);
    }
}

/* ======================================================================
 * RX FIFO
 * ====================================================================== */
static bool rx_one(void)
{
    if (!(dwc2_rd(DWC2_GINTSTS) & GINT_RXFLVL))
        return false;
    u32 st = dwc2_rd(DWC2_GRXSTSP);
    unsigned n = GRXSTS_EPNUM(st);
    u32 bcnt = GRXSTS_BCNT(st);
    switch (GRXSTS_PKTSTS(st)) {
    case PKTSTS_SETUP_DATA:
        if (n == 0 && bcnt == 8) {
            u32 w[2];
            w[0] = dwc2_rd(DWC2_FIFO(0));
            w[1] = dwc2_rd(DWC2_FIFO(0));
            memcpy(&d.setup_rx, w, 8);
            d.setup_valid = true;       /* back-to-back SETUPs: the last one wins */
        } else {
            fifo_read(n, NULL, 0, bcnt);
            d.errors++;
        }
        break;
    case PKTSTS_SETUP_DONE:
        if (d.setup_valid) {
            d.setup = d.setup_rx;
            d.setup_valid = false;
            d.setup_pending = true;
        }
        break;
    case PKTSTS_OUT_DATA:
        if (n == 0)
            ep0_rx(bcnt);
        else if (n < d.n_eps)
            out_rx(&d.out[n], bcnt);
        else
            fifo_read(n, NULL, 0, bcnt);
        break;
    case PKTSTS_OUT_DONE:
        if (n == 0)
            ep0_out_done();
        else if (n < d.n_eps)
            out_done(&d.out[n]);
        break;
    case PKTSTS_GOUTNAK:
        break;
    default:
        fifo_read(n, NULL, 0, bcnt);
        d.errors++;
        break;
    }
    return true;
}

/* ======================================================================
 * bus events
 * ====================================================================== */
static void ep_shutdown(dwc2_ep_t *ep, int status)
{
    unsigned n = ep->num;
    if (d.started && (ep->enabled || ep->busy)) {
        if (ep->busy)
            ep_abort_xfer(ep);
        else if (ep->in)
            in_hw_stop(n, ep->fifo);
        else
            out_hw_stop(n);
        /* deactivate (clears USBActEP, STALL, type, FIFO number) */
        dwc2_wr(ep->in ? DWC2_DIEPCTL(n) : DWC2_DOEPCTL(n), EPCTL_SNAK);
        set_daintmsk(d.daintmsk & ~(ep->in ? DAINT_IN(n) : DAINT_OUT(n)));
    }
    if (ep->in && ep->fifo) {
        d.fifo_used &= (u16)~(1u << ep->fifo);
        ep->fifo = 0;
    }
    kill_queue(ep, status);
    ep->enabled = ep->halted = ep->busy = false;
}

static void bus_cleanup(int status)
{
    ep0_abort(status);
    for (unsigned n = 1; n < d.n_eps; n++) {
        ep_shutdown(&d.in[n], status);
        ep_shutdown(&d.out[n], status);
    }
    wr_mask(DWC2_DCFG, DCFG_DEVADDR_MASK, 0);
    d.address = 0;
    d.configured = false;
    d.setup_pending = d.setup_valid = false;
    set_daintmsk(DAINT_IN(0) | DAINT_OUT(0));
    d.empmsk = 0;
    dwc2_wr(DWC2_DIEPEMPMSK, 0);
}

static void on_usb_reset(void)
{
    d.resets++;
    d.gen++;
    d.suspended = false;
    bus_cleanup(-CZ_ESHUTDOWN);
    for (unsigned n = 1; n < d.n_eps; n++)
        epctl_set(DWC2_DOEPCTL(n), 0, EPCTL_SNAK);
    flush_tx(GRSTCTL_TXFNUM_ALL);
    d.connected = false;
    d.reset_pending = true;
    d.speed = CZ_USB_SPEED_UNKNOWN;
    ep0_arm_out(false);
}

static void on_enum_done(void)
{
    u32 spd = DSTS_ENUMSPD(dwc2_rd(DWC2_DSTS));
    d.speed = spd == 0 ? CZ_USB_SPEED_HIGH : spd == 2 ? CZ_USB_SPEED_LOW : CZ_USB_SPEED_FULL;
    epctl_set(DWC2_DIEPCTL(0), 3u, EP0CTL_MPS_64);
    ep0_arm_out(false);
    d.connected = true;
    d.reset_pending = false;
    d.suspended = false;
    flush_done();                       /* -CZ_ESHUTDOWN completions first */
    CZ_LOGI(TAG, "bus reset: %s speed", d.speed == CZ_USB_SPEED_HIGH ? "high" :
                                        d.speed == CZ_USB_SPEED_FULL ? "full" : "low");
    if (d.ops && d.ops->reset)
        d.ops->reset(d.ctx, d.speed);
}

/* The PC went away (suspend, disconnect).  Maybe the Host/Slave switch moved
 * to Host and the port now belongs to the board's hub: the ID pin does not
 * tell (dwc2_priv.h), so the role manager looks for the hub. */
static void host_lost(const char *why)
{
    u32 otg = dwc2_rd(DWC2_GOTGCTL);
    CZ_LOGI(TAG, "%s: ID pin %s (GOTGCTL %08x)", why, (otg & GOTGCTL_CONID_B) ? "high" : "low", otg);
    if (dwc2_role_host_lost)
        dwc2_role_host_lost();
}


static void on_disconnect(const char *why)
{
    if (!d.connected && !d.reset_pending)
        return;
    d.disconnects++;
    d.gen++;
    CZ_LOGI(TAG, "host gone (%s)", why);
    bus_cleanup(-CZ_ESHUTDOWN);
    d.connected = d.reset_pending = d.suspended = false;
    d.speed = CZ_USB_SPEED_UNKNOWN;
    ep0_arm_out(false);
    flush_done();
    if (d.ops && d.ops->disconnect)
        d.ops->disconnect(d.ctx);
    host_lost(why);
}

static void on_suspend(void)
{
    if (!(dwc2_rd(DWC2_DSTS) & DSTS_SUSPSTS) || !d.connected || d.suspended)
        return;
    /* With VBUS sensing, a suspend without B-session = the cable is gone. */
    if (!(dwc2_rd(DWC2_GOTGCTL) & GOTGCTL_BSESVLD)) {
        on_disconnect("VBUS lost");
        return;
    }
    d.suspended = true;
    d.suspends++;
    if (d.ops && d.ops->suspend)
        d.ops->suspend(d.ctx);
    host_lost("suspend");
}

static void on_resume(void)
{
    if (!d.suspended)
        return;
    d.suspended = false;
    if (d.ops && d.ops->resume)
        d.ops->resume(d.ctx);
}

static void in_ep_irq(unsigned n)
{
    u32 mask = d.diepmsk | (((d.empmsk >> n) & 1u) ? EPINT_TXFEMP : 0);
    u32 ints = dwc2_rd(DWC2_DIEPINT(n)) & mask;
    if (ints & ~EPINT_TXFEMP)
        dwc2_wr(DWC2_DIEPINT(n), ints & ~EPINT_TXFEMP);
    if (ints & (EPINT_AHBERR | EPINT_TIMEOUT))
        d.errors++;
    if (n == 0) {
        if (ints & EPINT_XFERCOMPL)
            ep0_in_xfercompl();
        return;
    }
    dwc2_ep_t *ep = &d.in[n];
    if (ints & EPINT_XFERCOMPL)
        in_done(ep);
    if (ints & EPINT_TXFEMP) {
        u32 before = ep->loaded;
        in_fill(ep);
        if (ep->busy && ep->loaded == before && ep->loaded < ep->xfer_len) {
            d.errors++;                 /* FIFO empty but no room: never spin */
            empmsk(n, false);
        }
        if (!ep->busy)
            empmsk(n, false);
    }
}

static void ep_irqs(void)
{
    u32 daint = dwc2_rd(DWC2_DAINT) & d.daintmsk;
    for (unsigned n = 0; n < d.n_eps; n++) {
        if (daint & DAINT_IN(n))
            in_ep_irq(n);
        if (daint & DAINT_OUT(n)) {
            u32 ints = dwc2_rd(DWC2_DOEPINT(n)) & d.doepmsk;
            dwc2_wr(DWC2_DOEPINT(n), ints);
            if (ints & EPINT_AHBERR)
                d.errors++;
        }
    }
}

/* One pass over everything the core reports. */
static void handle(u32 sts)
{
    u32 ack = sts & (GINT_USBRST | GINT_ENUMDONE | GINT_USBSUSP | GINT_WKUPINT | GINT_SESSREQINT |
                     GINT_ERLYSUSP | GINT_MODEMIS);
    if (ack)
        dwc2_wr(DWC2_GINTSTS, ack);
    if (sts & GINT_WKUPINT)
        on_resume();
    if (sts & GINT_USBRST)
        on_usb_reset();
    if (sts & GINT_ENUMDONE)
        on_enum_done();
    if (sts & GINT_SESSREQINT) {
        d.sessions++;
        CZ_LOGI(TAG, "VBUS detected (new session)");
    }
    if (sts & GINT_CONIDSTSCHNG) {
        dwc2_wr(DWC2_GINTSTS, GINT_CONIDSTSCHNG);
        u32 otg = dwc2_rd(DWC2_GOTGCTL);        /* for the log only: see dwc2_priv.h */
        CZ_LOGI(TAG, "ID pin changed: %s (GOTGCTL %08x)", (otg & GOTGCTL_CONID_B) ? "high" : "low", otg);
    }
    if (sts & GINT_OTGINT) {
        u32 o = dwc2_rd(DWC2_GOTGINT);
        dwc2_wr(DWC2_GOTGINT, o);
        if (o & GOTGINT_SES_END_DET)
            on_disconnect("session end");
    }
    if (!d.started)
        return;
    if (sts & GINT_RXFLVL)
        for (int i = 0; i < RX_BATCH && !d.setup_pending && rx_one(); i++) {}
    if (sts & (GINT_IEPINT | GINT_OEPINT))
        ep_irqs();
    if (sts & GINT_USBSUSP)
        on_suspend();
}

static void service(void)
{
    u64 t0 = cz_time_us();
    /* bounded: a status bit nobody clears ends the round; the interrupt
     * then fires again instead of the worker spinning here forever      */
    for (unsigned rounds = 0; rounds < 4096; rounds++) {
        if (!d.started || d.stop_req)
            return;
        u32 sts = dwc2_rd(DWC2_GINTSTS) & d.gintmsk;
        if (sts)
            handle(sts);
        bool more = d.setup_pending || d.done_head;
        if (d.setup_pending && d.started)
            dispatch_setup();
        flush_done();
        if (!sts && !more)
            return;
        d.worker_rounds++;
        if (cz_time_us() - t0 >= YIELD_US) {
            cz_yield();
            t0 = cz_time_us();
        }
    }
}

/* ======================================================================
 * IRQ + worker thread
 * ====================================================================== */
static void dwc2_irq(int irq, void *arg)
{
    (void)irq; (void)arg;
    d.irqs++;
    dwc2_wr(DWC2_GAHBCFG, d.gahbcfg & ~GAHBCFG_GLBL_INTR_EN);   /* line goes low */
    cz_sem_post(&d.sem);
}

static void stop_on_worker(void);

static void worker_step(void)
{
    while (cz_sem_wait(&d.sem, 0) == 0) {}     /* one pass covers every post */
    if (d.stop_req) {
        if (d.started)
            stop_on_worker();
        d.stop_req = false;
        cz_sem_post(&d.stop_done);
        return;
    }
    if (d.started)
        service();
    flush_done();
    if (d.started && !d.stop_req)
        dwc2_wr(DWC2_GAHBCFG, d.gahbcfg);       /* re-arm the interrupt line */
}

static void worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        cz_sem_wait(&d.sem, -1);
        cz_sem_post(&d.sem);                    /* worker_step drains it */
        worker_step();
    }
}

/* ======================================================================
 * start / stop
 * ====================================================================== */
static void power_off(void)
{
    if (!d.powered)
        return;
    cz_mbox_set_power_state(CZ_PWR_USB, false, true);
    d.powered = false;
}

/* Leave the (identified) core quiet: no interrupts, off the bus. */
static void core_quiesce(void)
{
    dwc2_wr(DWC2_GAHBCFG, 0);
    dwc2_wr(DWC2_GINTMSK, 0);
    d.gahbcfg = d.gintmsk = 0;
}

static int core_reset(void)
{
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_AHBIDLE, true, 100000)) {
        CZ_LOGE(TAG, "AHB master never idle (GRSTCTL %08x)", dwc2_rd(DWC2_GRSTCTL));
        return -CZ_ETIMEDOUT;
    }
    dwc2_wr(DWC2_GRSTCTL, dwc2_rd(DWC2_GRSTCTL) | GRSTCTL_CSFTRST);
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_CSFTRST, false, 50000)) {
        CZ_LOGE(TAG, "core soft reset did not finish (GRSTCTL %08x)", dwc2_rd(DWC2_GRSTCTL));
        return -CZ_ETIMEDOUT;
    }
    if (wait_bits(DWC2_GRSTCTL, GRSTCTL_AHBIDLE, true, 100000))
        return -CZ_ETIMEDOUT;
    return 0;
}

static u32 chunk_for(u32 mps)
{
    u32 c = CZ_MIN(CHUNK_MAX, d.max_xfer);
    c = CZ_MIN(c, d.max_pkts * mps);
    c -= c % mps;
    return c ? c : mps;
}

static int core_bringup(void)
{
    d.step = "power";
    int r = cz_mbox_set_power_state(CZ_PWR_USB, true, true);
    if (r < 0) {
        CZ_LOGE(TAG, "USB power domain on failed: %d", r);
        return -CZ_ENODEV;
    }
    d.powered = true;

    d.step = "id";
    d.snpsid = dwc2_rd(DWC2_GSNPSID);
    if ((d.snpsid & GSNPSID_ID_MASK) != GSNPSID_ID) {
        CZ_LOGE(TAG, "no DWC_otg core (GSNPSID %08x)", d.snpsid);
        return -CZ_ENODEV;
    }
    core_quiesce();
    d.hwcfg1 = dwc2_rd(DWC2_GHWCFG1);
    d.hwcfg2 = dwc2_rd(DWC2_GHWCFG2);
    d.hwcfg3 = dwc2_rd(DWC2_GHWCFG3);
    d.hwcfg4 = dwc2_rd(DWC2_GHWCFG4);
    if (!(d.hwcfg2 & GHWCFG2_DYNAMIC_FIFO) || !(d.hwcfg4 & GHWCFG4_DED_FIFO_EN) ||
        !(GHWCFG2_HS_PHY(d.hwcfg2) & 1u) || GHWCFG3_DFIFO_DEPTH(d.hwcfg3) < 256) {
        CZ_LOGE(TAG, "unsupported core configuration (GHWCFG2 %08x GHWCFG3 %08x GHWCFG4 %08x)",
                d.hwcfg2, d.hwcfg3, d.hwcfg4);
        return -CZ_ENODEV;
    }

    d.step = "reset";
    if ((r = core_reset()))
        return r;

    /* UTMI+ PHY (BCM2835 internal HS PHY, 8-bit per GHWCFG4).  PHY
     * selection bits need another soft reset to take effect.            */
    d.step = "phy";
    bool w16 = GHWCFG4_UTMI_WIDTH(d.hwcfg4) != 0;
    u32 u = dwc2_rd(DWC2_GUSBCFG);
    u32 want = (u & ~(GUSBCFG_ULPI_UTMI_SEL | GUSBCFG_PHYSEL | GUSBCFG_PHYIF16)) |
               (w16 ? GUSBCFG_PHYIF16 : 0);
    if (want != u) {
        dwc2_wr(DWC2_GUSBCFG, want);
        if ((r = core_reset()))
            return r;
    }
    /* Host/Slave switch: on Host the port is wired to the board's USB hub,
     * not to a PC.  dwc2_host.c looks for the hub before device mode is
     * forced (the power-on state has no force bits). */
    if (dwc2_switch_probe && dwc2_role_id_event) {
        d.step = "switch";
        int sw = dwc2_switch_probe();
        if (sw == 1) {
            CZ_LOGI(TAG, "USB switch is on Host: the port belongs to the hub");
            d.host_side = true;
            return -CZ_EBUSY;
        }
    }
    u = dwc2_rd(DWC2_GUSBCFG);
    u &= ~(GUSBCFG_FORCEHOSTMODE | GUSBCFG_HNPCAP | GUSBCFG_SRPCAP | GUSBCFG_TOUTCAL_MASK |
           GUSBCFG_USBTRDTIM_MASK);
    u |= GUSBCFG_FORCEDEVMODE | GUSBCFG_TOUTCAL(7) | GUSBCFG_USBTRDTIM(w16 ? 5 : 9);
    dwc2_wr(DWC2_GUSBCFG, u);

    /* databook: >= 25 ms after changing the force mode bits; Linux waits
     * up to 110 ms for GINTSTS.CurMod.  QEMU's dwc2 is host-only: it never
     * switches, which is how plain QEMU fails here (cleanly).            */
    d.step = "device mode";
    cz_sleep_ms(25);
    u64 t0 = cz_time_us();
    while (dwc2_rd(DWC2_GINTSTS) & GINT_CURMOD_HOST) {
        if (cz_time_us() - t0 > 100000) {
            CZ_LOGE(TAG, "core stays in host mode (no device mode, e.g. QEMU's host-only dwc2)");
            return -CZ_ENODEV;
        }
        cz_sleep_ms(1);
    }
    /* device mode now: keep the D+ pull-up off until fully set up */
    dwc2_wr(DWC2_DCTL, DCTL_SFTDISCON);
    dwc2_wr(DWC2_PCGCTL, 0);            /* PHY clock not stopped / gated */
    if (d.bvalid_override)
        wr_mask(DWC2_GOTGCTL, 0, GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL);
    else
        wr_mask(DWC2_GOTGCTL, GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL, 0);

    /* endpoints, transfer limits, FIFO RAM */
    d.step = "fifo";
    d.n_eps = CZ_MIN((unsigned)DWC2_MAX_EPS, GHWCFG2_NUM_DEV_EP(d.hwcfg2) + 1u);
    d.n_fifos = CZ_MIN((unsigned)DWC2_MAX_EPS - 1u, GHWCFG4_NUM_IN_EPS(d.hwcfg4));
    /* transfer counter widths; capped like Linux's bcm2835 parameters */
    d.max_xfer = CZ_MIN((1u << (GHWCFG3_XFER_W(d.hwcfg3) + 11)) - 1u, 65535u);
    d.max_pkts = CZ_MIN((1u << (GHWCFG3_PKT_W(d.hwcfg3) + 4)) - 1u, 511u);
    if (!d.caps_valid) {        /* power-on depths are the per-FIFO maxima */
        d.cap_rx = (u16)(dwc2_rd(DWC2_GRXFSIZ) & 0xFFFFu);
        d.cap_ep0 = (u16)FIFOSIZE_DEPTH(dwc2_rd(DWC2_GNPTXFSIZ));
        for (unsigned f = 1; f <= d.n_fifos; f++)
            d.cap_tx[f] = (u16)FIFOSIZE_DEPTH(dwc2_rd(DWC2_DIEPTXF(f)));
        d.caps_valid = true;
    }
    if ((r = dwc2_fifo_layout(GHWCFG3_DFIFO_DEPTH(d.hwcfg3), d.cap_rx, d.cap_ep0, d.cap_tx,
                              d.n_fifos, &d.fifo))) {
        CZ_LOGE(TAG, "FIFO RAM layout impossible");
        return r;
    }
    dwc2_wr(DWC2_GRXFSIZ, d.fifo.rx);
    dwc2_wr(DWC2_GNPTXFSIZ, FIFOSIZE(d.fifo.tx_start[0], d.fifo.tx_depth[0]));
    for (unsigned f = 1; f <= d.fifo.n_tx; f++)
        dwc2_wr(DWC2_DIEPTXF(f), FIFOSIZE(d.fifo.tx_start[f], d.fifo.tx_depth[f]));
    dwc2_wr(DWC2_GDFIFOCFG, GHWCFG3_DFIFO_DEPTH(d.hwcfg3) | ((u32)d.fifo.end << 16));
    d.fifo_used = 0;
    if (flush_tx(GRSTCTL_TXFNUM_ALL) || flush_rx())
        return -CZ_ETIMEDOUT;

    /* device configuration: stay soft-disconnected until everything is set */
    d.step = "device";
    dwc2_wr(DWC2_DCFG, (d.force_fs ? DCFG_DEVSPD_FS : DCFG_DEVSPD_HS) | DCFG_EPMISCNT(1));
    for (unsigned n = 0; n < d.n_eps; n++) {
        if (dwc2_rd(DWC2_DIEPCTL(n)) & EPCTL_EPENA)
            dwc2_wr(DWC2_DIEPCTL(n), EPCTL_EPDIS | EPCTL_SNAK);
        if (dwc2_rd(DWC2_DOEPCTL(n)) & EPCTL_EPENA)
            dwc2_wr(DWC2_DOEPCTL(n), EPCTL_EPDIS | EPCTL_SNAK);
        dwc2_wr(DWC2_DIEPTSIZ(n), 0);
        dwc2_wr(DWC2_DOEPTSIZ(n), 0);
        dwc2_wr(DWC2_DIEPINT(n), 0xFFFFu);
        dwc2_wr(DWC2_DOEPINT(n), 0xFFFFu);
    }
    epctl_set(DWC2_DIEPCTL(0), 3u | EPCTL_TXFNUM_MASK | EPCTL_STALL, EP0CTL_MPS_64);
    d.diepmsk = EPINT_XFERCOMPL | EPINT_TIMEOUT | EPINT_AHBERR;
    d.doepmsk = EPINT_AHBERR;           /* OUT progress comes from the RX FIFO */
    dwc2_wr(DWC2_DIEPMSK, d.diepmsk);
    dwc2_wr(DWC2_DOEPMSK, d.doepmsk);
    d.empmsk = 0;
    dwc2_wr(DWC2_DIEPEMPMSK, 0);
    set_daintmsk(DAINT_IN(0) | DAINT_OUT(0));
    dwc2_wr(DWC2_GOTGINT, 0xFFFFFFFFu);
    dwc2_wr(DWC2_GINTSTS, 0xFFFFFFFFu);
    set_gintmsk(GINT_USBRST | GINT_ENUMDONE | GINT_USBSUSP | GINT_WKUPINT | GINT_OTGINT |
                GINT_SESSREQINT | GINT_RXFLVL | GINT_IEPINT | GINT_OEPINT | GINT_CONIDSTSCHNG);
    ep0_arm_out(false);
    d.step = "ok";
    return 0;
}

static void reset_soft_state(void)
{
    for (unsigned n = 0; n < DWC2_MAX_EPS; n++) {
        memset(&d.in[n], 0, sizeof(d.in[n]));
        memset(&d.out[n], 0, sizeof(d.out[n]));
        d.in[n].num = d.out[n].num = (u8)n;
        d.in[n].in = true;
    }
    d.in[0].mps = d.out[0].mps = EP0_MPS;
    d.ep0_state = EP0_IDLE;
    d.ep0_req = NULL;
    d.setup_pending = d.setup_valid = false;
    d.connected = d.configured = d.suspended = d.reset_pending = false;
    d.speed = CZ_USB_SPEED_UNKNOWN;
    d.address = 0;
    d.stop_req = false;
}

static int dwc2_start(const cz_usb_gadget_ops_t *ops, void *ctx)
{
    if (d.started)
        return -CZ_EBUSY;
    if (!ops)
        return -CZ_EINVAL;
    if (dwc2_role_take && dwc2_role_take(DWC2_ROLE_DEVICE)) {
        CZ_LOGI(TAG, "the controller is in host mode (USB switch on Host)");
        return -CZ_EBUSY;
    }
    if (!d.worker) {
        /* gadget callbacks (mass storage: SD I/O) run on this stack */
        d.worker = cz_thread_create("usb-dwc2", worker_main, NULL, 32 * 1024, CZ_PRIO_HIGH);
        if (!d.worker) {
            if (dwc2_role_give)
                dwc2_role_give(DWC2_ROLE_DEVICE);
            return -CZ_ENOMEM;
        }
    }
    reset_soft_state();
    d.host_side = false;
    int r = core_bringup();
    if (r) {
        d.last_err = r;
        CZ_LOGW(TAG, "start failed at step '%s': %d", d.step, r);
        if (d.powered && (d.snpsid & GSNPSID_ID_MASK) == GSNPSID_ID) {
            core_quiesce();             /* interrupt line stays low */
            wr_mask(DWC2_GUSBCFG, GUSBCFG_FORCEDEVMODE, 0);
        }
        power_off();
        if (dwc2_role_give)
            dwc2_role_give(DWC2_ROLE_DEVICE);
        if (d.host_side && dwc2_role_id_event)
            dwc2_role_id_event(true);           /* start the host side instead */
        return r;
    }
    d.last_err = 0;
    d.ops = ops;
    d.ctx = ctx;
    d.gen++;
    d.started = true;
    cz_irq_register(CZ_IRQ_USB, dwc2_irq, NULL);
    d.gahbcfg = GAHBCFG_GLBL_INTR_EN | GAHBCFG_NP_TXF_EMP_LVL | GAHBCFG_P_TXF_EMP_LVL;
    dwc2_wr(DWC2_GAHBCFG, d.gahbcfg);
    wr_mask(DWC2_DCTL, DCTL_SFTDISCON, DCTL_CGOUTNAK | DCTL_CGNPINNAK);   /* D+ pull-up on */
    u32 otg = dwc2_rd(DWC2_GOTGCTL);
    CZ_LOGI(TAG, "started: core %x.%03x, %u endpoints, FIFO rx %u / ep0 %u / tx %u x%u words, "
            "%s speed, B-session %s%s", (d.snpsid >> 12) & 0xFu, d.snpsid & 0xFFFu, d.n_eps,
            d.fifo.rx, d.fifo.tx_depth[0], d.fifo.tx_depth[1], d.fifo.n_tx,
            d.force_fs ? "full" : "high", (otg & GOTGCTL_BSESVLD) ? "valid" : "not valid",
            d.bvalid_override ? " (override)" : "");
    return 0;
}

static void stop_on_worker(void)
{
    wr_mask(DWC2_DCTL, 0, DCTL_SFTDISCON);      /* host sees the detach now */
    core_quiesce();
    bool was = d.connected || d.reset_pending;
    ep0_finish_req(-CZ_ESHUTDOWN);
    for (unsigned n = 1; n < d.n_eps; n++) {
        kill_queue(&d.in[n], -CZ_ESHUTDOWN);
        kill_queue(&d.out[n], -CZ_ESHUTDOWN);
        d.in[n].enabled = d.out[n].enabled = false;
        d.in[n].busy = d.out[n].busy = false;
    }
    d.connected = d.configured = d.suspended = d.reset_pending = false;
    d.speed = CZ_USB_SPEED_UNKNOWN;
    d.address = 0;
    d.gen++;
    d.started = false;                  /* no register access from here on */
    flush_done();
    if (was && d.ops && d.ops->disconnect)
        d.ops->disconnect(d.ctx);
}

static void dwc2_stop(void)
{
    if (!d.started)
        return;
    if (d.worker && cz_thread_self() != d.worker) {
        while (cz_sem_wait(&d.stop_done, 0) == 0) {}
        d.stop_req = true;
        cz_sem_post(&d.sem);
        if (cz_sem_wait(&d.stop_done, 3000) != 0) {
            /* worker blocked in a gadget callback: tear down without it
             * (completions then run on this thread, as a last resort) */
            CZ_LOGE(TAG, "worker did not stop in time, forcing");
            d.stop_req = false;
            if (d.started)
                stop_on_worker();
        }
    } else {
        stop_on_worker();               /* called from a gadget callback */
    }
    cz_irq_unregister(CZ_IRQ_USB);
    power_off();
    d.ops = NULL;
    if (dwc2_role_give)
        dwc2_role_give(DWC2_ROLE_DEVICE);
    CZ_LOGI(TAG, "stopped (irqs %u, resets %u, setups %u, errors %u, in %llu B, out %llu B)",
            d.irqs, d.resets, d.setups, d.errors, (unsigned long long)d.in_bytes,
            (unsigned long long)d.out_bytes);
}

/* ======================================================================
 * endpoint API
 * ====================================================================== */
static int dwc2_ep_enable(u8 addr, int type, u16 mps)
{
    if (!d.started)
        return -CZ_ENODEV;
    dwc2_ep_t *ep = ep_of(addr);
    if (!ep || (type != CZ_USB_EP_BULK && type != CZ_USB_EP_INTR))
        return -CZ_EINVAL;
    if (mps < 8 || mps > 1024 || (type == CZ_USB_EP_BULK && mps > 512))
        return -CZ_EINVAL;
    unsigned n = ep->num;
    u32 dir = (d.hwcfg1 >> (2 * n)) & 3u;      /* 0 both, 1 IN only, 2 OUT only */
    if ((ep->in && dir == 2) || (!ep->in && dir == 1))
        return -CZ_EINVAL;
    if (ep->enabled)
        ep_shutdown(ep, -CZ_ESHUTDOWN);
    ep->type = (u8)type;
    ep->mps = mps;
    ep->chunk_max = chunk_for(mps);
    ep->halted = ep->busy = ep->stopping = false;
    if (ep->in) {
        int f = fifo_alloc(n, mps, type);
        if (f < 0)
            return -CZ_ENOSPC;
        ep->fifo = (u8)f;
        flush_tx((unsigned)f);
        dwc2_wr(DWC2_DIEPINT(n), 0xFFFFu);
        dwc2_wr(DWC2_DIEPCTL(n), EPCTL_USBACTEP | EPCTL_EPTYPE(type) | (mps & EPCTL_MPS_MASK) |
                                 EPCTL_TXFNUM(f) | EPCTL_SETD0PID | EPCTL_SNAK);
        set_daintmsk(d.daintmsk | DAINT_IN(n));
    } else {
        dwc2_wr(DWC2_DOEPINT(n), 0xFFFFu);
        dwc2_wr(DWC2_DOEPCTL(n), EPCTL_USBACTEP | EPCTL_EPTYPE(type) | (mps & EPCTL_MPS_MASK) |
                                 EPCTL_SETD0PID | EPCTL_SNAK);
        set_daintmsk(d.daintmsk | DAINT_OUT(n));
    }
    ep->enabled = true;
    if (d.done_head)
        kick();                         /* requests of a previous enable */
    return 0;
}

static int dwc2_ep_disable(u8 addr)
{
    if (!d.started)
        return -CZ_ENODEV;
    dwc2_ep_t *ep = ep_of(addr);
    if (!ep)
        return -CZ_EINVAL;
    if (!ep->enabled && !ep->head)
        return 0;
    ep_shutdown(ep, -CZ_ESHUTDOWN);
    if (d.done_head)
        kick();
    return 0;
}

static int dwc2_ep_queue(u8 addr, cz_usb_req_t *r)
{
    if (!r || (r->length && !r->buf))
        return -CZ_EINVAL;
    if (!d.started)
        return -CZ_ESHUTDOWN;
    if (rq_owned(r))
        return -CZ_EBUSY;                       /* already queued */
    r->actual = 0;
    r->status = 0;
    r->udc_next = NULL;
    r->udc_priv[RQ_FLAGS] = 0;
    if ((addr & 0x7Fu) == 0) {
        /* ep0 data stage: only from the setup() callback, one request */
        if (d.ep0_state != EP0_SETUP_CB || d.ep0_req || d.setup.wLength == 0)
            return -CZ_EINVAL;
        r->udc_priv[RQ_TAG] = (uintptr_t)r ^ QUEUED_KEY;
        d.ep0_req = r;
        return 0;
    }
    dwc2_ep_t *ep = ep_of(addr);
    if (!ep)
        return -CZ_EINVAL;
    if (!ep->enabled)
        return -CZ_ESHUTDOWN;
    r->udc_priv[RQ_TAG] = (uintptr_t)r ^ QUEUED_KEY;
    rq_push(ep, r);
    ep_start(ep);
    return 0;
}

static int dwc2_ep_dequeue(u8 addr, cz_usb_req_t *r)
{
    if (!r)
        return -CZ_EINVAL;
    if (!d.started)
        return -CZ_ENODEV;
    if ((addr & 0x7Fu) == 0) {
        if (d.ep0_req != r)
            return -CZ_EINVAL;
        ep0_abort(-CZ_ECANCELED);
        ep0_stall();                    /* the control transfer cannot finish */
        kick();
        return 0;
    }
    dwc2_ep_t *ep = ep_of(addr);
    if (!ep)
        return -CZ_EINVAL;
    bool found = false;
    for (cz_usb_req_t *p = ep->head; p; p = p->udc_next)
        found |= p == r;
    if (!found)
        return -CZ_EINVAL;
    if (ep->head == r && ep->busy) {
        ep->stopping = true;
        ep_abort_xfer(ep);              /* may complete r if it just finished */
        ep->stopping = false;
    }
    if (rq_unlink(ep, r))
        rq_done(r, -CZ_ECANCELED);
    ep_start(ep);
    kick();
    return 0;
}

static int dwc2_ep_set_halt(u8 addr, bool halt)
{
    if (!d.started)
        return -CZ_ENODEV;
    if ((addr & 0x7Fu) == 0) {
        if (halt) {
            ep0_abort(-CZ_EIO);
            ep0_stall();
            if (d.done_head)
                kick();
        }
        return 0;
    }
    dwc2_ep_t *ep = ep_of(addr);
    if (!ep || !ep->enabled)
        return -CZ_EINVAL;
    u32 ctl = ep->in ? DWC2_DIEPCTL(ep->num) : DWC2_DOEPCTL(ep->num);
    if (halt) {
        if (ep->busy) {
            /* stop the transfer; it resumes (from what the host already
             * acknowledged) after the halt is cleared */
            ep->stopping = true;
            ep_abort_xfer(ep);
            ep->stopping = false;
        }
        epctl_set(ctl, 0, EPCTL_STALL | EPCTL_SNAK);
        ep->halted = true;
        if (d.done_head)
            kick();
    } else {
        epctl_set(ctl, EPCTL_STALL, EPCTL_SETD0PID);   /* clear-halt resets the toggle */
        ep->halted = false;
        ep_start(ep);
    }
    return 0;
}

static bool dwc2_ep_is_halted(u8 addr)
{
    dwc2_ep_t *ep = ep_of(addr);
    return d.started && ep && ep->halted;
}

static void dwc2_set_configured(bool configured) { d.configured = configured; }

static void dwc2_info(cz_udc_info_t *o)
{
    o->driver = "dwc2";
    o->started = d.started;
    o->connected = d.connected;
    o->configured = d.configured;
    o->suspended = d.suspended;
    o->speed = d.speed;
    o->address = d.address;
    o->resets = d.resets;
    o->setups = d.setups;
    o->irqs = d.irqs;
    o->errors = d.errors;
    o->in_bytes = d.in_bytes;
    o->out_bytes = d.out_bytes;
}

static const cz_udc_driver_t dwc2_drv = {
    .name = "dwc2",
    .start = dwc2_start,
    .stop = dwc2_stop,
    .ep_enable = dwc2_ep_enable,
    .ep_disable = dwc2_ep_disable,
    .ep_queue = dwc2_ep_queue,
    .ep_dequeue = dwc2_ep_dequeue,
    .ep_set_halt = dwc2_ep_set_halt,
    .ep_is_halted = dwc2_ep_is_halted,
    .set_configured = dwc2_set_configured,
    .info = dwc2_info,
};

const cz_udc_driver_t *dwc2_driver(void) { return &dwc2_drv; }

/* Registration only: the controller stays powered off (services/power
 * switches the USB domain off at boot) until a gadget calls start().     */
static int dwc2_init(void)
{
    if (cz_platform() == CZ_PLATFORM_EMU)
        return 0;                       /* the emulator uses drivers/pv (pv_udc) */
    if (!cz_udc_register_driver) {
        CZ_LOGD(TAG, "no UDC dispatcher (services/usb) in this build");
        return 0;
    }
    int r = cz_udc_register_driver(&dwc2_drv);
    if (r)
        CZ_LOGW(TAG, "not registered: %d", r);
    return 0;
}
CZ_INIT(dwc2_init, CZ_INIT_DRIVER);

/* ======================================================================
 * status / bring-up helpers for the shell command
 * ====================================================================== */
void dwc2_get_status(dwc2_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->started = d.started;
    st->connected = d.connected;
    st->configured = d.configured;
    st->suspended = d.suspended;
    st->bvalid = d.started && (dwc2_rd(DWC2_GOTGCTL) & GOTGCTL_BSESVLD);
    st->bvalid_override = d.bvalid_override;
    st->force_fs = d.force_fs;
    st->speed = d.speed;
    st->address = d.address;
    st->snpsid = d.snpsid;
    st->hwcfg2 = d.hwcfg2;
    st->hwcfg3 = d.hwcfg3;
    st->hwcfg4 = d.hwcfg4;
    st->n_eps = d.n_eps;
    st->n_fifos = d.n_fifos;
    st->fifo = d.fifo;
    st->irqs = d.irqs;
    st->resets = d.resets;
    st->setups = d.setups;
    st->errors = d.errors;
    st->stalls = d.stalls;
    st->timeouts = d.timeouts;
    st->suspends = d.suspends;
    st->disconnects = d.disconnects;
    st->sessions = d.sessions;
    st->rx_dropped = d.rx_dropped;
    st->ep0_aborts = d.ep0_aborts;
    st->worker_rounds = d.worker_rounds;
    st->in_bytes = d.in_bytes;
    st->out_bytes = d.out_bytes;
    st->last_start_error = d.last_err;
    st->last_start_step = d.step;
}

void dwc2_set_bvalid_override(bool on)
{
    d.bvalid_override = on;
    if (d.started)
        wr_mask(DWC2_GOTGCTL, GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL,
                on ? GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL : 0);
}

void dwc2_set_force_fs(bool on) { d.force_fs = on; }

int dwc2_probe_ids(dwc2_status_t *st)
{
    if (d.started)
        return -CZ_EBUSY;
    int r = cz_mbox_set_power_state(CZ_PWR_USB, true, true);
    if (r < 0)
        return -CZ_ENODEV;
    d.powered = true;
    st->snpsid = dwc2_rd(DWC2_GSNPSID);
    if ((st->snpsid & GSNPSID_ID_MASK) == GSNPSID_ID) {
        st->hwcfg2 = dwc2_rd(DWC2_GHWCFG2);
        st->hwcfg3 = dwc2_rd(DWC2_GHWCFG3);
        st->hwcfg4 = dwc2_rd(DWC2_GHWCFG4);
    }
    power_off();
    return 0;
}

void dwc2_dump_regs(cz_tty_t *t)
{
    if (!d.started) {
        cz_tty_printf(t, "controller powered off (start a gadget first: dwc2 start / usbmsc)\n");
        return;
    }
    static const struct { u32 off; const char *name; } regs[] = {
        { DWC2_GOTGCTL, "GOTGCTL" }, { DWC2_GOTGINT, "GOTGINT" }, { DWC2_GAHBCFG, "GAHBCFG" },
        { DWC2_GUSBCFG, "GUSBCFG" }, { DWC2_GRSTCTL, "GRSTCTL" }, { DWC2_GINTSTS, "GINTSTS" },
        { DWC2_GINTMSK, "GINTMSK" }, { DWC2_GRXFSIZ, "GRXFSIZ" }, { DWC2_GNPTXFSIZ, "GNPTXFSIZ" },
        { DWC2_GSNPSID, "GSNPSID" }, { DWC2_GHWCFG1, "GHWCFG1" }, { DWC2_GHWCFG2, "GHWCFG2" },
        { DWC2_GHWCFG3, "GHWCFG3" }, { DWC2_GHWCFG4, "GHWCFG4" }, { DWC2_GDFIFOCFG, "GDFIFOCFG" },
        { DWC2_DCFG, "DCFG" }, { DWC2_DCTL, "DCTL" }, { DWC2_DSTS, "DSTS" },
        { DWC2_DIEPMSK, "DIEPMSK" }, { DWC2_DOEPMSK, "DOEPMSK" }, { DWC2_DAINT, "DAINT" },
        { DWC2_DAINTMSK, "DAINTMSK" }, { DWC2_DIEPEMPMSK, "DIEPEMPMSK" }, { DWC2_PCGCTL, "PCGCTL" },
    };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(regs); i++)
        cz_tty_printf(t, "%-10s %08x%s", regs[i].name, dwc2_rd(regs[i].off), i % 3 == 2 ? "\n" : "   ");
    cz_tty_printf(t, "\n");
    for (unsigned f = 1; f <= d.fifo.n_tx; f++)
        cz_tty_printf(t, "DIEPTXF%-3u %08x%s", f, dwc2_rd(DWC2_DIEPTXF(f)), f % 3 == 0 ? "\n" : "   ");
    cz_tty_printf(t, "\nep  DIEPCTL  DIEPINT  DIEPTSIZ DTXFSTS  | DOEPCTL  DOEPINT  DOEPTSIZ\n");
    for (unsigned n = 0; n < d.n_eps && n < 4; n++)
        cz_tty_printf(t, "%-3u %08x %08x %08x %08x | %08x %08x %08x\n", n,
                      dwc2_rd(DWC2_DIEPCTL(n)), dwc2_rd(DWC2_DIEPINT(n)), dwc2_rd(DWC2_DIEPTSIZ(n)),
                      dwc2_rd(DWC2_DTXFSTS(n)), dwc2_rd(DWC2_DOEPCTL(n)), dwc2_rd(DWC2_DOEPINT(n)),
                      dwc2_rd(DWC2_DOEPTSIZ(n)));
    cz_tty_printf(t, "ep0 state %s, gen %u\n", ep0_state_names[d.ep0_state], d.gen);
}

#ifdef CZ_DWC2_HOST_TEST
void dwc2_test_worker_step(void) { worker_step(); }
cz_sem_t *dwc2_test_worker_sem(void) { return &d.sem; }
int dwc2_test_initcall(void) { return dwc2_init(); }
void dwc2_test_reset_state(void)
{
    cz_thread_t *w = d.worker;
    memset(&d, 0, sizeof(d));
    d.worker = w;
}
#endif
