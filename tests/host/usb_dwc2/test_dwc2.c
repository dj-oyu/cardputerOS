/* Host tests for drivers/usb (DWC2 device mode) against the register model
 * in model.c and a simulated host.  The fake gadget checks the UDC
 * contract: callbacks only on the driver's worker thread and never nested
 * in a cz_udc_* call; -CZ_ESHUTDOWN completions before reset/disconnect.  */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cz/soc.h>
#include <cz/mem.h>
#include "model.h"

host_t H;

static int n_checks, n_fail;
#define CHECK(c, ...)                                                         \
    do {                                                                      \
        n_checks++;                                                           \
        if (!(c)) {                                                           \
            n_fail++;                                                         \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);               \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
        }                                                                     \
    } while (0)

static bool verbose;

/* ======================================================================
 * kernel mocks
 * ====================================================================== */
static cz_platform_t platform = CZ_PLATFORM_HW;
cz_platform_t cz_platform(void) { return platform; }
u64 cz_time_us(void) { return now_us; }
void cz_delay_us(u32 us) { now_us += us; }
void cz_sleep_ms(u32 ms) { now_us += (u64)ms * 1000; }
static u32 yields;
void cz_yield(void) { yields++; }

static char thr_main, thr_worker;
#define T_MAIN   ((cz_thread_t *)(void *)&thr_main)
#define T_WORKER ((cz_thread_t *)(void *)&thr_worker)
static cz_thread_t *cur = T_MAIN;
static int threads_created;
cz_thread_t *cz_thread_self(void) { return cur; }
cz_thread_t *cz_thread_create(const char *name, cz_thread_fn fn, void *arg, size_t stack, int prio)
{
    (void)name; (void)fn; (void)arg; (void)stack; (void)prio;
    threads_created++;
    return T_WORKER;
}

static char last_log[256];
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof(last_log), fmt, ap);
    va_end(ap);
    if (verbose)
        printf("    [%d %s] %s\n", level, tag, last_log);
}

static char tty_out[16384];
static size_t tty_len;
int cz_tty_printf(cz_tty_t *t, const char *fmt, ...)
{
    (void)t;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tty_out + tty_len, sizeof(tty_out) - tty_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        tty_len = CZ_MIN(tty_len + (size_t)n, sizeof(tty_out) - 1);
    return n;
}

void *cz_memalign(size_t align, size_t size) { return aligned_alloc(align, (size + align - 1) / align * align); }
void cz_free(void *p) { free(p); }

static int mbox_err, power_on_calls, power_off_calls;
int cz_mbox_set_power_state(u32 dev, bool on, bool wait)
{
    (void)wait;
    CHECK(dev == CZ_PWR_USB, "power domain %u", dev);
    if (mbox_err)
        return mbox_err;
    if (on) {
        power_on_calls++;
        if (!M.powered)
            model_power_on();
    } else {
        power_off_calls++;
        M.powered = false;
    }
    return 0;
}

static cz_irq_handler_t irq_fn;
static void *irq_arg;
static u32 irq_calls;
int cz_irq_register(int irq, cz_irq_handler_t h, void *arg)
{
    CHECK(irq == CZ_IRQ_USB, "irq %d", irq);
    CHECK(!irq_fn, "IRQ registered twice");
    irq_fn = h;
    irq_arg = arg;
    return 0;
}
void cz_irq_unregister(int irq) { CHECK(irq == CZ_IRQ_USB, "irq %d", irq); irq_fn = NULL; }

/* the host stack's role manager (drivers/usb/dwc2_host.c) */
static int role_owner, role_refuse, id_events;
int dwc2_role_take(int role)
{
    if (role_refuse || (role_owner && role_owner != role))
        return -CZ_EBUSY;
    role_owner = role;
    return 0;
}
void dwc2_role_give(int role)
{
    CHECK(role_owner == role, "role %d given back by %d", role_owner, role);
    role_owner = 0;
}
void dwc2_role_id_event(bool host_side)
{
    CHECK(host_side, "ID event without host side");
    id_events++;
}
/* dwc2_host.c's switch probe: host mode + port power, is the board's hub
 * there?  The model has no host side: "switch on Host" = M.id_low. */
static int probes, lost_events;
void dwc2_role_host_lost(void) { lost_events++; }
int dwc2_switch_probe(void)
{
    probes++;
    CHECK(M.powered && !(M.gusbcfg & GUSBCFG_FORCEDEVMODE), "probe: core not powered / forced device");
    return M.id_low ? 1 : 0;
}

static const cz_udc_driver_t *registered;
int cz_udc_register_driver(const cz_udc_driver_t *drv)
{
    if (registered)
        return -CZ_EBUSY;
    registered = drv;
    return 0;
}

/* worker thread simulation */
static u32 worker_steps;
static void pump(void);
static void run_worker(void)
{
    cz_thread_t *was = cur;
    cur = T_WORKER;
    worker_steps++;
    dwc2_test_worker_step();
    cur = was;
}

int cz_sem_wait(cz_sem_t *s, int timeout_ms)
{
    if (s->count > 0) {
        s->count--;
        return 0;
    }
    if (timeout_ms == 0)
        return -CZ_ETIMEDOUT;
    CHECK(cur != T_WORKER, "the worker blocks on a semaphore inside a step");
    pump();                     /* other threads (the worker) run meanwhile */
    if (s->count > 0) {
        s->count--;
        return 0;
    }
    now_us += (u64)(timeout_ms < 0 ? 1000 : timeout_ms) * 1000;
    return -CZ_ETIMEDOUT;
}
void cz_sem_post(cz_sem_t *s) { s->count++; }

/* IRQ line + worker until quiet */
static void pump(void)
{
    cz_sem_t *ws = dwc2_test_worker_sem();
    for (int i = 0; i < 20000; i++) {
        bool did = false;
        if (irq_fn && model_irq_line()) {
            irq_calls++;
            irq_fn(CZ_IRQ_USB, irq_arg);
            CHECK(!model_irq_line(), "IRQ line still high after the handler");
            did = true;
        }
        if (ws->count > 0) {
            run_worker();
            did = true;
        }
        if (!did)
            return;
    }
    CHECK(0, "interrupts never settle (storm)");
}

/* ======================================================================
 * fake gadget
 * ====================================================================== */
static const cz_udc_driver_t *D;
static int depth_main, depth_worker;
static int *depth(void) { return cur == T_WORKER ? &depth_worker : &depth_main; }
#define UDC(call) ({ (*depth())++; __typeof__(call) r_ = (call); (*depth())--; r_; })
#define UDCV(call) do { (*depth())++; call; (*depth())--; } while (0)

static int seq;
static void cb_ctx(const char *what)
{
    CHECK(cur == T_WORKER, "%s callback not on the worker thread", what);
    CHECK(depth_worker == 0, "%s callback nested inside a cz_udc call", what);
}

typedef struct { cz_usb_req_t *r; int status; u32 actual; int seq; } done_t;
static done_t dlog[1024];
static int ndone;
static void req_complete(cz_usb_req_t *r)
{
    cb_ctx("complete");
    if (ndone < (int)CZ_ARRAY_SIZE(dlog))
        dlog[ndone++] = (done_t){ r, r->status, r->actual, ++seq };
}
static done_t *done_of(cz_usb_req_t *r)
{
    for (int i = ndone - 1; i >= 0; i--)
        if (dlog[i].r == r)
            return &dlog[i];
    return NULL;
}

static struct {
    int resets, disconnects, suspends, resumes, setups;
    int speed, seq_reset, seq_disc;
    cz_usb_setup_t last;
    bool eps, auto_halt_ops;
    u16 mps;
    cz_usb_req_t ep0req;
    u8 ep0buf[512];
    int ep0_status[64], n_ep0;
    u32 ep0_actual;
    int dq_first, dq_second;
} G;

static void ep0_complete(cz_usb_req_t *r)
{
    cb_ctx("ep0 complete");
    if (G.n_ep0 < 64)
        G.ep0_status[G.n_ep0++] = r->status;
    G.ep0_actual = r->actual;
}

static int ep0_queue(u32 len)
{
    memset(&G.ep0req, 0, sizeof(G.ep0req));
    G.ep0req.buf = G.ep0buf;
    G.ep0req.length = len;
    G.ep0req.complete = ep0_complete;
    return UDC(D->ep_queue(0x00, &G.ep0req));
}

static u8 pat(u32 i, u32 seed) { return (u8)(i * 7u + seed + (i >> 8) * 13u); }

static int fg_setup(void *ctx, const cz_usb_setup_t *s)
{
    (void)ctx;
    cb_ctx("setup");
    G.setups++;
    G.last = *s;
    CHECK(!(s->bmRequestType == 0 && s->bRequest == 5), "SET_ADDRESS reached the gadget");
    u8 *b = G.ep0buf;
    switch (s->bmRequestType << 8 | s->bRequest) {
    case 0x8006: {
        u8 type = (u8)(s->wValue >> 8);
        u32 n;
        if (type == 1) {
            static const u8 dev[18] = { 18, 1, 0, 2, 0, 0, 0, 64, 0x09, 0x12, 0x01, 0, 0, 1, 1, 2, 0, 1 };
            memcpy(b, dev, 18);
            n = 18;
        } else if (type == 2) {
            n = 32;
            for (u32 i = 0; i < n; i++)
                b[i] = pat(i, 2);
            b[0] = 9; b[1] = 2; b[2] = 32; b[3] = 0;
        } else if (type == 0x22 || type == 0x23 || type == 0x24) {
            n = type == 0x22 ? 200 : type == 0x23 ? 64 : 0;
            for (u32 i = 0; i < n; i++)
                b[i] = pat(i, type);
        } else {
            return -1;
        }
        return ep0_queue(n);           /* full length: the UDC clips to wLength */
    }
    case 0x0009:
        if (s->wValue == 1) {
            CHECK(UDC(D->ep_enable(0x81, CZ_USB_EP_BULK, G.mps)) == 0, "enable 0x81");
            CHECK(UDC(D->ep_enable(0x01, CZ_USB_EP_BULK, G.mps)) == 0, "enable 0x01");
            G.eps = true;
        } else {
            UDC(D->ep_disable(0x81));
            UDC(D->ep_disable(0x01));
            G.eps = false;
        }
        return 0;
    case 0x0201:
        return UDC(D->ep_set_halt((u8)s->wIndex, false)) ? -1 : 0;
    case 0x0203:
        return UDC(D->ep_set_halt((u8)s->wIndex, true)) ? -1 : 0;
    case 0x4042:
        return ep0_queue(s->wLength);
    case 0x4043:
        return ep0_queue(10);
    case 0x4045:
        return 0;
    case 0x4046:
        return 0;                      /* wLength > 0 but nothing queued */
    case 0x4047: {
        int r = ep0_queue(s->wLength);
        static cz_usb_req_t extra;
        memset(&extra, 0, sizeof(extra));
        extra.buf = G.ep0buf + 256;
        extra.length = 8;
        extra.complete = ep0_complete;
        G.dq_first = r;
        G.dq_second = UDC(D->ep_queue(0x00, &extra));
        return r;
    }
    case 0xC044:
        for (u32 i = 0; i < s->wValue && i < sizeof(G.ep0buf); i++)
            b[i] = pat(i, 0x44);
        return ep0_queue(s->wValue);
    default:
        return -1;
    }
}

static void fg_reset(void *ctx, int speed)
{
    (void)ctx;
    cb_ctx("reset");
    G.resets++;
    G.speed = speed;
    G.seq_reset = ++seq;
    G.eps = false;
}
static void fg_disconnect(void *ctx) { (void)ctx; cb_ctx("disconnect"); G.disconnects++; G.seq_disc = ++seq; G.eps = false; }
static void fg_suspend(void *ctx) { (void)ctx; cb_ctx("suspend"); G.suspends++; }
static void fg_resume(void *ctx) { (void)ctx; cb_ctx("resume"); G.resumes++; }

static const cz_usb_gadget_ops_t fg_ops = {
    .reset = fg_reset, .disconnect = fg_disconnect, .suspend = fg_suspend,
    .resume = fg_resume, .setup = fg_setup,
};

/* ======================================================================
 * host side helpers
 * ====================================================================== */
static int tok_in(int ep, u8 *buf, u32 *len)
{
    for (int i = 0; i < 400; i++) {
        int r = host_in(ep, buf, len);
        if (r != H_NAK)
            return r;
        pump();
    }
    return H_NAK;
}

static int tok_out(int ep, const u8 *data, u32 len)
{
    for (int i = 0; i < 400; i++) {
        int r = host_out(ep, data, len);
        if (r != H_NAK)
            return r;
        pump();
    }
    return H_NAK;
}

enum { HC_OK = 0, HC_STALL = -1, HC_ERR = -2 };

static int h_control(u8 bm, u8 req, u16 val, u16 idx, u16 len, u8 *data, u32 *got)
{
    u8 s[8] = { bm, req, (u8)val, (u8)(val >> 8), (u8)idx, (u8)(idx >> 8), (u8)len, (u8)(len >> 8) };
    pump();
    if (host_setup(s) != H_ACK)
        return HC_ERR;
    u32 total = 0;
    u8 pkt[1024];
    u32 n;
    if (bm & 0x80) {
        while (len) {
            int r = tok_in(0, pkt, &n);
            if (r == H_STALL) { pump(); return HC_STALL; }
            if (r != H_ACK) return HC_ERR;
            if (total + n > len) { CHECK(0, "device sent more than wLength"); return HC_ERR; }
            memcpy(data + total, pkt, n);
            total += n;
            if (n < 64 || total == len)
                break;
        }
        int r = tok_out(0, NULL, 0);
        if (r == H_STALL) { pump(); return HC_STALL; }
        if (r != H_ACK) return HC_ERR;
    } else {
        while (total < len) {
            n = CZ_MIN(64u, len - total);
            int r = tok_out(0, data + total, n);
            if (r == H_STALL) { pump(); return HC_STALL; }
            if (r != H_ACK) return HC_ERR;
            total += n;
        }
        int r = tok_in(0, pkt, &n);
        if (r == H_STALL) { pump(); return HC_STALL; }
        if (r != H_ACK || n != 0) return HC_ERR;
        if (req == 5 && bm == 0)
            H.addr = (u8)val;
        if (req == 9 && bm == 0) {
            memset(H.tog_in, 0, sizeof(H.tog_in));
            memset(H.tog_out, 0, sizeof(H.tog_out));
        }
        if (req == 1 && bm == 2 && val == 0) {       /* CLEAR_FEATURE(HALT) */
            if (idx & 0x80)
                H.tog_in[idx & 15] = 0;
            else
                H.tog_out[idx & 15] = 0;
        }
    }
    pump();
    if (got)
        *got = total;
    return HC_OK;
}

/* bulk IN until a short packet or max bytes */
static int h_bulk_in(int ep, u8 *buf, u32 max, u32 *got)
{
    u32 total = 0, n;
    u8 pkt[1024];
    for (;;) {
        int r = tok_in(ep, pkt, &n);
        if (r != H_ACK) {
            *got = total;
            return r;
        }
        CHECK(total + n <= max, "bulk IN overrun");
        memcpy(buf + total, pkt, CZ_MIN(n, max - total));
        total += n;
        if (n < G.mps || total >= max)
            break;
    }
    *got = total;
    return H_ACK;
}

static int h_bulk_out(int ep, const u8 *buf, u32 len, bool zlp)
{
    u32 off = 0;
    while (off < len) {
        u32 n = CZ_MIN((u32)G.mps, len - off);
        int r = tok_out(ep, buf + off, n);
        if (r != H_ACK)
            return r;
        off += n;
    }
    if (zlp)
        return tok_out(ep, NULL, 0);
    return H_ACK;
}

/* ======================================================================
 * scenario helpers
 * ====================================================================== */
static dwc2_status_t st(void)
{
    dwc2_status_t s;
    dwc2_get_status(&s);
    return s;
}

static u64 total_rd, total_wr;
static void fresh(void)
{
    if (st().started)
        UDCV(D->stop());
    pump();
    total_rd += M.rd;
    total_wr += M.wr;
    memset(&M, 0, sizeof(M));
    M.vbus = M.vbus_effective_for_host = true;
    memset(&H, 0, sizeof(H));
    memset(&G, 0, sizeof(G));
    ndone = 0;
    dwc2_test_reset_state();
    irq_fn = NULL;
    mbox_err = 0;
    role_owner = role_refuse = id_events = probes = lost_events = 0;
    now_us += 1000000;
}

static int start(void)
{
    int r = UDC(D->start(&fg_ops, NULL));
    pump();
    return r;
}

static void connect(bool hs)
{
    G.mps = hs ? 512 : 64;
    host_bus_reset();
    pump();
    host_enum_done(hs);
    pump();
}

static void enumerate(bool hs)
{
    CHECK(start() == 0, "start");
    connect(hs);
    u8 b[256];
    u32 got = 0;
    CHECK(h_control(0x80, 6, 0x0100, 0, 64, b, &got) == HC_OK && got == 18, "device descriptor %u", got);
    CHECK(h_control(0x00, 5, 9, 0, 0, NULL, NULL) == HC_OK, "SET_ADDRESS");
    CHECK(h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK && G.eps, "SET_CONFIGURATION");
}

static cz_usb_req_t *mkreq(u32 len, u32 seed, bool zero)
{
    cz_usb_req_t *r = calloc(1, sizeof(*r));
    r->buf = malloc(len ? len : 1);
    r->length = len;
    r->zero = zero;
    r->complete = req_complete;
    for (u32 i = 0; i < len; i++)
        ((u8 *)r->buf)[i] = pat(i, seed);
    return r;
}
static void freereq(cz_usb_req_t *r) { free(r->buf); free(r); }

static bool pat_ok(const u8 *b, u32 len, u32 off, u32 seed)
{
    for (u32 i = 0; i < len; i++)
        if (b[i] != pat(off + i, seed))
            return false;
    return true;
}

static void no_violations(const char *where)
{
    CHECK(M.violations == 0, "%s: %u model violations", where, M.violations);
    CHECK(M.toggle_errors == 0, "%s: %u data toggle errors", where, M.toggle_errors);
    CHECK(M.setup_while_disabled == 0, "%s: %u SETUPs while ep0 OUT disarmed", where,
          M.setup_while_disabled);
    M.violations = M.toggle_errors = M.setup_while_disabled = 0;
}

/* ======================================================================
 * tests
 * ====================================================================== */
static void t_fifo_layout(void)
{
    dwc2_fifo_layout_t l;
    u16 caps[16];
    for (int i = 0; i < 16; i++)
        caps[i] = CAP_TX;
    CHECK(dwc2_fifo_layout(4080, CAP_RX, CAP_EP0, caps, 7, &l) == 0, "bcm layout");
    CHECK(l.rx == 2048 && l.tx_start[0] == 2048 && l.tx_depth[0] == 64, "rx %u ep0 %u@%u", l.rx,
          l.tx_depth[0], l.tx_start[0]);
    CHECK(l.tx_depth[1] == 512 && l.tx_start[1] == 2112, "tx1 %u@%u", l.tx_depth[1], l.tx_start[1]);
    CHECK(l.n_tx == 7 && l.tx_depth[7] == 128 && l.end == 3392, "n %u end %u", l.n_tx, l.end);
    CHECK(dwc2_fifo_layout(4080, 0, 0, NULL, 7, &l) == 0 && l.tx_depth[1] == 1024 && l.end == 3904,
          "uncapped tx1 %u end %u", l.tx_depth[1], l.end);
    CHECK(dwc2_fifo_layout(2048, 0, 0, NULL, 7, &l) == 0 && l.rx == 512 && l.tx_depth[1] == 704 &&
          l.end == 2048, "2048: rx %u tx1 %u end %u", l.rx, l.tx_depth[1], l.end);
    CHECK(dwc2_fifo_layout(40, 0, 0, NULL, 7, &l) == -CZ_ENOSPC, "too small");
    int bad = 0;
    for (u32 total = 100; total < 6000; total += 37) {
        if (dwc2_fifo_layout(total, CAP_RX, CAP_EP0, caps, 7, &l))
            continue;
        u32 a = l.rx;
        if (l.tx_start[0] != a || l.tx_depth[0] < 16)
            bad++;
        a += l.tx_depth[0];
        for (unsigned f = 1; f <= l.n_tx; f++) {
            if (l.tx_start[f] != a || l.tx_depth[f] < 16 || l.tx_depth[f] > CAP_TX)
                bad++;
            a += l.tx_depth[f];
        }
        if (a != l.end || l.end > total || l.n_tx < 1)
            bad++;
    }
    CHECK(bad == 0, "%d layout invariant failures", bad);
}

static void t_start_failures(void)
{
    fresh();
    mbox_err = -CZ_ENODEV;
    CHECK(start() == -CZ_ENODEV, "no power domain");
    CHECK(!irq_fn && !M.powered, "irq/power after mbox failure");
    no_violations("mbox failure");

    fresh();
    M.bad_id = true;
    int pon = power_off_calls;
    CHECK(start() == -CZ_ENODEV, "wrong GSNPSID");
    CHECK(!M.powered && power_off_calls == pon + 1 && !irq_fn, "power off after bad ID");
    no_violations("bad id");

    fresh();
    M.reset_hang = true;
    u64 t0 = now_us;
    CHECK(start() == -CZ_ETIMEDOUT, "core reset hang");
    CHECK(now_us - t0 < 500000, "reset hang took %llu us", (unsigned long long)(now_us - t0));
    CHECK(!M.powered && !irq_fn, "state after reset hang");
    no_violations("reset hang");

    /* plain QEMU: host-only core never enters device mode */
    fresh();
    M.host_only = true;
    t0 = now_us;
    u32 irqs = irq_calls, steps = worker_steps;
    CHECK(start() == -CZ_ENODEV, "host-only core");
    /* 150 ms ID pin poll (Host/Slave switch, Slave here) + the device-mode wait */
    CHECK(now_us - t0 <= 300000, "host-only start took %llu us", (unsigned long long)(now_us - t0));
    CHECK(!M.powered && !irq_fn, "host-only: powered %d irq %p", M.powered, (void *)irq_fn);
    CHECK(M.gahbcfg == 0 && M.gintmsk == 0 && !(M.gusbcfg & GUSBCFG_FORCEDEVMODE),
          "host-only: core not quiet (GAHBCFG %08x GINTMSK %08x)", M.gahbcfg, M.gintmsk);
    CHECK(!(M.gintsts & GINT_MODEMIS), "device registers touched in host mode");
    now_us += 10000000;
    pump();
    CHECK(irq_calls == irqs && worker_steps == steps, "activity after a failed start");
    CHECK(st().last_start_error == -CZ_ENODEV && !strcmp(st().last_start_step, "device mode"),
          "status step %s", st().last_start_step);
    no_violations("host only");

    /* and a normal start still works afterwards */
    fresh();
    CHECK(start() == 0, "start after failures");
    CHECK(UDC(D->start(&fg_ops, NULL)) == -CZ_EBUSY, "double start");
    UDCV(D->stop());
    no_violations("restart");
}

static void t_start_regs(void)
{
    fresh();
    /* power-on PHY selection = ULPI / 16 bit: needs a reprogram + reset */
    M.gusbcfg_por = 0x00001400u | GUSBCFG_ULPI_UTMI_SEL | GUSBCFG_PHYIF16;
    u64 t0 = now_us;
    CHECK(start() == 0, "start");
    CHECK(now_us - t0 >= 20000 && now_us - t0 < 200000, "start took %llu us",
          (unsigned long long)(now_us - t0));
    CHECK(M.powered && irq_fn && M.dev_mode, "powered/irq/device mode");
    u32 u = M.gusbcfg;
    CHECK((u & GUSBCFG_FORCEDEVMODE) && !(u & GUSBCFG_FORCEHOSTMODE) && (u & 7u) == 7 &&
          ((u >> 10) & 0xFu) == 9 && !(u & (GUSBCFG_PHYIF16 | GUSBCFG_ULPI_UTMI_SEL | GUSBCFG_PHYSEL)) &&
          !(u & (GUSBCFG_HNPCAP | GUSBCFG_SRPCAP)), "GUSBCFG %08x", u);
    CHECK((M.dcfg & 3u) == DCFG_DEVSPD_HS && (M.dcfg & DCFG_DEVADDR_MASK) == 0, "DCFG %08x", M.dcfg);
    CHECK(M.gahbcfg == (GAHBCFG_GLBL_INTR_EN | GAHBCFG_NP_TXF_EMP_LVL | GAHBCFG_P_TXF_EMP_LVL),
          "GAHBCFG %08x", M.gahbcfg);
    u32 need = GINT_USBRST | GINT_ENUMDONE | GINT_USBSUSP | GINT_WKUPINT | GINT_OTGINT |
               GINT_RXFLVL | GINT_IEPINT | GINT_OEPINT;
    CHECK((M.gintmsk & need) == need && !(M.gintmsk & GINT_SOF), "GINTMSK %08x", M.gintmsk);
    CHECK(!(M.dctl & DCTL_SFTDISCON) && M.connects == 1 && M.layout_checked == 1, "soft connect");
    CHECK(M.resets_done == 2 && M.out[0].epena, "core resets %u / ep0 armed", M.resets_done);
    CHECK(threads_created == 1, "one worker thread (%d)", threads_created);
    /* waiting for a host: no interrupts, no worker activity */
    u32 irqs = irq_calls, steps = worker_steps;
    now_us += 60000000;
    pump();
    CHECK(irq_calls == irqs && worker_steps == steps, "idle activity: %u irqs %u steps",
          irq_calls - irqs, worker_steps - steps);
    dwc2_status_t s = st();
    CHECK(s.started && !s.connected && s.n_eps == 8 && s.n_fifos == 7 && s.fifo.tx_depth[1] == 512,
          "status: eps %u fifos %u tx1 %u", s.n_eps, s.n_fifos, s.fifo.tx_depth[1]);
    no_violations("start regs");
}

static void t_enumeration(void)
{
    fresh();
    CHECK(start() == 0, "start");
    connect(true);
    CHECK(G.resets == 1 && G.speed == CZ_USB_SPEED_HIGH, "reset callback %d speed %d", G.resets, G.speed);
    CHECK((M.dcfg & DCFG_DEVADDR_MASK) == 0, "address after reset");
    cz_udc_info_t info;
    memset(&info, 0, sizeof(info));
    D->info(&info);
    CHECK(info.connected && info.speed == CZ_USB_SPEED_HIGH && info.resets == 1, "info after reset");

    u8 b[512];
    u32 got = 0;
    CHECK(h_control(0x80, 6, 0x0100, 0, 64, b, &got) == HC_OK && got == 18 && b[0] == 18 && b[8] == 0x09,
          "GET_DESCRIPTOR device: %u", got);
    CHECK(h_control(0x80, 6, 0x0100, 0, 8, b, &got) == HC_OK && got == 8, "clipped to wLength: %u", got);
    CHECK(h_control(0x80, 6, 0x0200, 0, 9, b, &got) == HC_OK && got == 9, "config 9: %u", got);
    CHECK(h_control(0x80, 6, 0x0200, 0, 255, b, &got) == HC_OK && got == 32 && pat_ok(b + 4, 28, 4, 2),
          "config 255: %u", got);
    int ok_before = G.n_ep0;
    CHECK(h_control(0x80, 6, 0x2200, 0, 255, b, &got) == HC_OK && got == 200 && pat_ok(b, 200, 0, 0x22),
          "200-byte descriptor: %u", got);
    CHECK(h_control(0x80, 6, 0x2300, 0, 255, b, &got) == HC_OK && got == 64 && pat_ok(b, 64, 0, 0x23),
          "64 bytes + ZLP: %u", got);
    CHECK(h_control(0x80, 6, 0x2300, 0, 64, b, &got) == HC_OK && got == 64, "exactly wLength: %u", got);
    CHECK(h_control(0x80, 6, 0x2400, 0, 16, b, &got) == HC_OK && got == 0, "empty: %u", got);
    int all0 = 1;
    for (int i = ok_before; i < G.n_ep0; i++)
        all0 &= G.ep0_status[i] == 0;
    CHECK(all0 && G.n_ep0 - ok_before == 4, "ep0 completions %d", G.n_ep0 - ok_before);

    int setups = G.setups;
    CHECK(h_control(0x00, 5, 7, 0, 0, NULL, NULL) == HC_OK, "SET_ADDRESS");
    CHECK(G.setups == setups, "SET_ADDRESS handled internally");
    CHECK(((M.dcfg >> 4) & 0x7F) == 7 && M.eff_addr == 7 && H.addr == 7, "address 7");
    CHECK(h_control(0x80, 6, 0x0100, 0, 18, b, &got) == HC_OK && got == 18, "at the new address");
    CHECK(h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK && G.eps, "SET_CONFIGURATION");
    CHECK(M.in[1].usbactep && M.out[1].usbactep && M.in[1].mps == 512, "bulk EPs active");
    UDCV(D->set_configured(true));
    memset(&info, 0, sizeof(info));
    D->info(&info);
    CHECK(info.configured && info.address == 7 && info.setups >= 8, "info: conf %d addr %u setups %u",
          info.configured, info.address, info.setups);

    /* rejected request: STALL, then the next SETUP works */
    u32 stalls = st().stalls;
    CHECK(h_control(0x80, 6, 0x9900, 0, 64, b, &got) == HC_STALL, "unknown descriptor stalls");
    CHECK(st().stalls == stalls + 1, "stall counted");
    CHECK(h_control(0x80, 6, 0x0100, 0, 64, b, &got) == HC_OK && got == 18, "after stall");
    CHECK(h_control(0x40, 0x46, 0, 0, 8, b, NULL) == HC_STALL, "data stage without request stalls");
    CHECK(h_control(0x40, 0x99, 0, 0, 0, NULL, NULL) == HC_STALL, "no-data request rejected");

    /* OUT data stage */
    for (int i = 0; i < 100; i++)
        b[i] = pat((u32)i, 0x42);
    memset(G.ep0buf, 0, sizeof(G.ep0buf));
    CHECK(h_control(0x40, 0x42, 0, 0, 100, b, &got) == HC_OK && got == 100, "OUT data stage");
    CHECK(G.ep0_status[G.n_ep0 - 1] == 0 && G.ep0_actual == 100 && pat_ok(G.ep0buf, 100, 0, 0x42),
          "OUT data: status %d actual %u", G.ep0_status[G.n_ep0 - 1], G.ep0_actual);
    CHECK(h_control(0x40, 0x43, 0, 0, 100, b, &got) == HC_STALL, "OUT data overflow stalls");
    CHECK(G.ep0_status[G.n_ep0 - 1] == -CZ_EIO, "overflow status %d", G.ep0_status[G.n_ep0 - 1]);
    CHECK(h_control(0x40, 0x45, 1, 0, 0, NULL, NULL) == HC_OK, "vendor no-data");
    CHECK(h_control(0xC0, 0x44, 100, 0, 100, b, &got) == HC_OK && got == 100 && pat_ok(b, 100, 0, 0x44),
          "vendor IN");
    CHECK(h_control(0x40, 0x47, 0, 0, 8, b, &got) == HC_OK, "double queue setup");
    CHECK(G.dq_first == 0 && G.dq_second == -CZ_EINVAL, "second ep0 queue: %d", G.dq_second);
    cz_usb_req_t r0 = { .buf = b, .length = 8, .complete = req_complete };
    CHECK(UDC(D->ep_queue(0x00, &r0)) == -CZ_EINVAL, "ep0 queue outside setup()");

    /* back-to-back SETUPs: only the last one is dispatched */
    setups = G.setups;
    u8 sa[8] = { 0x40, 0x45, 1, 0, 0, 0, 0, 0 }, sb[8] = { 0x40, 0x45, 2, 0, 0, 0, 0, 0 };
    pump();
    CHECK(host_setup(sa) == H_ACK && host_setup(sb) == H_ACK, "two SETUPs");
    u32 n;
    CHECK(tok_in(0, b, &n) == H_ACK && n == 0, "status of the second");
    pump();
    CHECK(G.setups == setups + 1 && G.last.wValue == 2, "dispatched %d, wValue %u", G.setups - setups,
          G.last.wValue);

    /* SETUP during an IN data stage aborts it */
    u8 s200[8] = { 0x80, 6, 0, 0x22, 0, 0, 255, 0 };
    pump();
    int n0 = G.n_ep0;
    CHECK(host_setup(s200) == H_ACK && tok_in(0, b, &n) == H_ACK && n == 64, "first packet");
    CHECK(h_control(0x80, 6, 0x0100, 0, 64, b, &got) == HC_OK && got == 18 && b[0] == 18 && b[1] == 1,
          "new request after abort: %u bytes, %02x %02x", got, b[0], b[1]);
    CHECK(G.n_ep0 == n0 + 2 && G.ep0_status[n0] == -CZ_EIO && G.ep0_status[n0 + 1] == 0,
          "aborted request status %d", G.ep0_status[n0]);
    CHECK(st().ep0_aborts >= 1, "ep0 abort counted");
    no_violations("enumeration");
}

static void t_bulk_out(void)
{
    fresh();
    enumerate(true);
    u8 *buf = malloc(70000);
    for (u32 i = 0; i < 70000; i++)
        buf[i] = pat(i, 0x5A);

    cz_usb_req_t *a = mkreq(512, 0, false);
    CHECK(UDC(D->ep_queue(0x01, a)) == 0, "queue 512");
    CHECK(UDC(D->ep_queue(0x01, a)) == -CZ_EBUSY, "double queue");
    CHECK(h_bulk_out(1, buf, 31, false) == H_ACK, "31-byte CBW");
    pump();
    done_t *dn = done_of(a);
    CHECK(dn && dn->status == 0 && dn->actual == 31 && pat_ok(a->buf, 31, 0, 0x5A), "31 bytes: %d %u",
          dn ? dn->status : 99, dn ? dn->actual : 0);
    freereq(a);

    cz_usb_req_t *big = mkreq(65536, 0, false);
    memset(big->buf, 0, 65536);
    u64 acc0 = M.rd + M.wr, irq0 = irq_calls;
    CHECK(UDC(D->ep_queue(0x01, big)) == 0, "queue 64K");
    CHECK(h_bulk_out(1, buf, 65536, false) == H_ACK, "send 64K");
    pump();
    dn = done_of(big);
    CHECK(dn && dn->status == 0 && dn->actual == 65536 && pat_ok(big->buf, 65536, 0, 0x5A),
          "64K OUT: %d %u", dn ? dn->status : 99, dn ? dn->actual : 0);
    printf("  bulk OUT 64 KiB: %.1f MMIO accesses per 512-byte packet (128 FIFO words), %u IRQs\n",
           (double)(M.rd + M.wr - acc0) / 128.0, (unsigned)(irq_calls - irq0));
    CHECK((M.rd + M.wr - acc0) / 128 <= 160, "OUT MMIO overhead");
    freereq(big);

    /* two requests, data flows across them; short packet ends the second */
    cz_usb_req_t *r1 = mkreq(1024, 0, false), *r2 = mkreq(1024, 0, false);
    CHECK(UDC(D->ep_queue(0x01, r1)) == 0 && UDC(D->ep_queue(0x01, r2)) == 0, "queue 2");
    CHECK(h_bulk_out(1, buf, 1536 + 100, false) == H_ACK, "send 1636");
    pump();
    CHECK(done_of(r1) && done_of(r1)->actual == 1024 && done_of(r2) && done_of(r2)->actual == 612 &&
          pat_ok(r2->buf, 612, 1024, 0x5A), "split: %u %u", done_of(r1) ? done_of(r1)->actual : 0,
          done_of(r2) ? done_of(r2)->actual : 0);
    CHECK(done_of(r1)->seq < done_of(r2)->seq, "completion order");
    freereq(r1);
    freereq(r2);

    /* request not a multiple of MPS; exact fill and overflow */
    cz_usb_req_t *o = mkreq(700, 0, false);
    CHECK(UDC(D->ep_queue(0x01, o)) == 0 && h_bulk_out(1, buf, 700, false) == H_ACK, "700");
    pump();
    CHECK(done_of(o) && done_of(o)->status == 0 && done_of(o)->actual == 700, "700 exact");
    ndone = 0;
    CHECK(UDC(D->ep_queue(0x01, o)) == 0 && h_bulk_out(1, buf, 1024, false) == H_ACK, "1024 into 700");
    pump();
    CHECK(done_of(o) && done_of(o)->status == -CZ_EIO && done_of(o)->actual == 700, "overflow -> EIO");
    freereq(o);

    /* ZLP completes a request with 0 bytes */
    cz_usb_req_t *z = mkreq(512, 0, false);
    CHECK(UDC(D->ep_queue(0x01, z)) == 0 && tok_out(1, NULL, 0) == H_ACK, "ZLP");
    pump();
    CHECK(done_of(z) && done_of(z)->status == 0 && done_of(z)->actual == 0, "ZLP request");
    freereq(z);
    free(buf);
    CHECK(st().out_bytes >= 65536 + 31, "out bytes counted");
    no_violations("bulk out");
}

static void t_bulk_in(void)
{
    fresh();
    enumerate(true);
    u8 *buf = malloc(120000);
    u32 got = 0, n;

    cz_usb_req_t *a = mkreq(1024, 1, true);
    CHECK(UDC(D->ep_queue(0x81, a)) == 0, "queue 1024+ZLP");
    CHECK(h_bulk_in(1, buf, 2048, &got) == H_ACK && got == 1024 && pat_ok(buf, 1024, 0, 1), "1024: %u", got);
    pump();
    CHECK(done_of(a) && done_of(a)->status == 0 && done_of(a)->actual == 1024, "1024 done");
    CHECK(host_in(1, buf, &n) == H_NAK, "nothing after the ZLP");
    freereq(a);

    cz_usb_req_t *b = mkreq(1000, 2, true);
    CHECK(UDC(D->ep_queue(0x81, b)) == 0, "queue 1000");
    CHECK(h_bulk_in(1, buf, 2048, &got) == H_ACK && got == 1000 && pat_ok(buf, 1000, 0, 2), "1000: %u", got);
    pump();
    CHECK(done_of(b) && done_of(b)->status == 0 && done_of(b)->actual == 1000, "1000 done");
    freereq(b);

    cz_usb_req_t *e = mkreq(512, 3, false);
    CHECK(UDC(D->ep_queue(0x81, e)) == 0, "queue 512 no zlp");
    CHECK(tok_in(1, buf, &n) == H_ACK && n == 512, "one packet");
    pump();
    CHECK(host_in(1, buf, &n) == H_NAK && done_of(e) && done_of(e)->actual == 512, "no ZLP without zero");
    freereq(e);

    cz_usb_req_t *big = mkreq(100000, 4, false);
    u64 acc0 = M.rd + M.wr, irq0 = irq_calls;
    CHECK(UDC(D->ep_queue(0x81, big)) == 0, "queue 100000");
    CHECK(h_bulk_in(1, buf, 120000, &got) == H_ACK && got == 100000 && pat_ok(buf, 100000, 0, 4),
          "100000: %u", got);
    pump();
    CHECK(done_of(big) && done_of(big)->status == 0 && done_of(big)->actual == 100000, "100000 done");
    u32 pkts = (100000 + 511) / 512, irqs = irq_calls - (u32)irq0;
    printf("  bulk IN 100000 B: %.1f MMIO accesses per 512-byte packet, %u IRQs for %u packets\n",
           (double)(M.rd + M.wr - acc0) / pkts, irqs, pkts);
    CHECK((M.rd + M.wr - acc0) / pkts <= 160, "IN MMIO overhead");
    CHECK(irqs <= pkts / 4 + 8, "IRQ count %u for %u packets", irqs, pkts);
    freereq(big);

    cz_usb_req_t *z = mkreq(0, 0, false);
    CHECK(UDC(D->ep_queue(0x81, z)) == 0 && tok_in(1, buf, &n) == H_ACK && n == 0, "0-byte request = ZLP");
    pump();
    CHECK(done_of(z) && done_of(z)->status == 0 && done_of(z)->actual == 0, "ZLP done");
    freereq(z);

    cz_usb_req_t *p = mkreq(600, 5, false), *q = mkreq(600, 6, false);
    CHECK(UDC(D->ep_queue(0x81, p)) == 0 && UDC(D->ep_queue(0x81, q)) == 0, "queue 2x600");
    CHECK(h_bulk_in(1, buf, 600, &got) == H_ACK && got == 600 && pat_ok(buf, 600, 0, 5), "first 600");
    CHECK(h_bulk_in(1, buf, 600, &got) == H_ACK && got == 600 && pat_ok(buf, 600, 0, 6), "second 600");
    pump();
    CHECK(done_of(p) && done_of(q) && done_of(p)->seq < done_of(q)->seq, "IN completion order");
    freereq(p);
    freereq(q);
    free(buf);
    no_violations("bulk in");
}

static void t_halt(void)
{
    fresh();
    enumerate(true);
    u8 buf[8192];
    u32 got, n;

    cz_usb_req_t *a = mkreq(512, 7, false);
    CHECK(UDC(D->ep_queue(0x81, a)) == 0 && tok_in(1, buf, &n) == H_ACK, "toggle to DATA1");
    pump();
    CHECK(UDC(D->ep_set_halt(0x81, true)) == 0 && D->ep_is_halted(0x81), "halt IN");
    CHECK(host_in(1, buf, &n) == H_STALL, "IN stalls");
    cz_usb_req_t *b = mkreq(1500, 8, false);
    CHECK(UDC(D->ep_queue(0x81, b)) == 0, "queue on halted EP");
    CHECK(tok_in(1, buf, &n) == H_STALL, "still stalled with a request queued");
    u8 st2[2];
    CHECK(h_control(0x82, 0, 0, 0x81, 2, st2, &got) == HC_STALL, "GET_STATUS not handled by fake");
    CHECK(h_control(0x02, 1, 0, 0x81, 0, NULL, NULL) == HC_OK, "CLEAR_FEATURE(HALT)");
    CHECK(!D->ep_is_halted(0x81) && !(M.in[1].stall) && M.in[1].dpid == 0, "halt cleared, DATA0");
    CHECK(h_bulk_in(1, buf, 1500, &got) == H_ACK && got == 1500 && pat_ok(buf, 1500, 0, 8),
          "data after clear-halt: %u", got);
    pump();
    freereq(a);
    freereq(b);

    /* halt in the middle of a transfer: resumes after the clear */
    cz_usb_req_t *c = mkreq(4096, 9, false);
    CHECK(UDC(D->ep_queue(0x81, c)) == 0 && tok_in(1, buf, &n) == H_ACK && n == 512, "first packet");
    CHECK(UDC(D->ep_set_halt(0x81, true)) == 0, "halt busy IN");
    CHECK(host_in(1, buf + 512, &n) == H_STALL, "stalled mid transfer");
    CHECK(!done_of(c), "request kept while halted");
    CHECK(h_control(0x02, 1, 0, 0x81, 0, NULL, NULL) == HC_OK, "clear");
    CHECK(h_bulk_in(1, buf + 512, 4096 - 512, &got) == H_ACK && got == 3584 && pat_ok(buf, 4096, 0, 9),
          "rest after clear: %u", got);
    pump();
    CHECK(done_of(c) && done_of(c)->status == 0 && done_of(c)->actual == 4096, "4096 done");
    freereq(c);

    /* OUT halt + toggle reset */
    cz_usb_req_t *o = mkreq(512, 0, false);
    CHECK(UDC(D->ep_queue(0x01, o)) == 0 && tok_out(1, buf, 64) == H_ACK, "OUT toggle DATA1");
    pump();
    CHECK(h_control(0x02, 3, 0, 0x01, 0, NULL, NULL) == HC_OK && D->ep_is_halted(0x01), "SET_FEATURE(HALT) OUT");
    CHECK(host_out(1, buf, 64) == H_STALL, "OUT stalls");
    CHECK(h_control(0x02, 1, 0, 0x01, 0, NULL, NULL) == HC_OK, "clear OUT");
    ndone = 0;
    CHECK(UDC(D->ep_queue(0x01, o)) == 0 && tok_out(1, buf, 100) == H_ACK, "OUT after clear");
    pump();
    CHECK(done_of(o) && done_of(o)->actual == 100, "OUT data after clear");
    freereq(o);
    CHECK(UDC(D->ep_set_halt(0x83, true)) == -CZ_EINVAL, "halt of a disabled EP");
    CHECK(UDC(D->ep_set_halt(0x7F, true)) == -CZ_EINVAL, "halt of a bad address");
    CHECK(h_control(0x02, 3, 0, 0x85, 0, NULL, NULL) == HC_STALL, "SET_FEATURE on an unknown EP");
    no_violations("halt");
}

static void t_dequeue(void)
{
    fresh();
    enumerate(true);
    u8 buf[8192];
    u32 got, n;
    for (u32 i = 0; i < sizeof(buf); i++)
        buf[i] = pat(i, 0x33);

    cz_usb_req_t *a = mkreq(1024, 0, false), *b = mkreq(1024, 0, false);
    CHECK(UDC(D->ep_queue(0x01, a)) == 0 && UDC(D->ep_queue(0x01, b)) == 0, "queue OUT a b");
    CHECK(tok_out(1, buf, 512) == H_ACK, "512 into a");
    pump();
    CHECK(UDC(D->ep_dequeue(0x01, a)) == 0, "dequeue active OUT");
    CHECK(!done_of(a), "completion deferred to the worker");
    pump();
    CHECK(done_of(a) && done_of(a)->status == -CZ_ECANCELED && done_of(a)->actual == 512, "a cancelled: %d %u",
          done_of(a) ? done_of(a)->status : 0, done_of(a) ? done_of(a)->actual : 0);
    CHECK(tok_out(1, buf, 100) == H_ACK, "100 into b");
    pump();
    CHECK(done_of(b) && done_of(b)->status == 0 && done_of(b)->actual == 100 && pat_ok(b->buf, 100, 0, 0x33),
          "b got the data");
    CHECK(UDC(D->ep_dequeue(0x01, b)) == -CZ_EINVAL, "dequeue of a finished request");

    cz_usb_req_t *c = mkreq(4096, 10, false), *e = mkreq(600, 11, false);
    CHECK(UDC(D->ep_queue(0x81, c)) == 0 && UDC(D->ep_queue(0x81, e)) == 0, "queue IN c e");
    CHECK(tok_in(1, buf, &n) == H_ACK && n == 512, "one packet of c");
    CHECK(UDC(D->ep_dequeue(0x81, c)) == 0, "dequeue active IN");
    pump();
    CHECK(done_of(c) && done_of(c)->status == -CZ_ECANCELED && done_of(c)->actual == 512, "c: %u",
          done_of(c) ? done_of(c)->actual : 0);
    CHECK(h_bulk_in(1, buf, 600, &got) == H_ACK && got == 600 && pat_ok(buf, 600, 0, 11), "e after c: %u", got);
    pump();
    CHECK(done_of(e) && done_of(e)->status == 0, "e done");

    cz_usb_req_t *f = mkreq(512, 12, false), *g = mkreq(512, 13, false);
    CHECK(UDC(D->ep_queue(0x81, f)) == 0 && UDC(D->ep_queue(0x81, g)) == 0, "queue f g");
    CHECK(UDC(D->ep_dequeue(0x81, g)) == 0, "dequeue the waiting one");
    CHECK(tok_in(1, buf, &n) == H_ACK && n == 512 && pat_ok(buf, 512, 0, 12), "f still sent");
    pump();
    CHECK(done_of(g)->status == -CZ_ECANCELED && done_of(f)->status == 0, "f ok, g cancelled");
    CHECK(host_in(1, buf, &n) == H_NAK, "nothing of g sent");
    freereq(a); freereq(b); freereq(c); freereq(e); freereq(f); freereq(g);
    no_violations("dequeue");
}

static void t_reset_during_transfer(void)
{
    fresh();
    enumerate(true);
    u8 buf[4096];
    u32 n;
    memset(buf, 0x11, sizeof(buf));
    cz_usb_req_t *i = mkreq(65536, 1, false), *o = mkreq(65536, 0, false);
    CHECK(UDC(D->ep_queue(0x81, i)) == 0 && UDC(D->ep_queue(0x01, o)) == 0, "queue both");
    for (int k = 0; k < 3; k++) {
        CHECK(tok_in(1, buf, &n) == H_ACK, "in %d", k);
        CHECK(tok_out(1, buf, 512) == H_ACK, "out %d", k);
    }
    host_bus_reset();
    pump();
    CHECK(done_of(i) && done_of(i)->status == -CZ_ESHUTDOWN && done_of(o) &&
          done_of(o)->status == -CZ_ESHUTDOWN, "requests shut down by the reset");
    CHECK(!D->ep_is_halted(0x81) && !M.in[1].usbactep && !M.out[1].usbactep, "EPs deactivated");
    CHECK((M.dcfg & DCFG_DEVADDR_MASK) == 0, "address cleared");
    host_enum_done(true);
    pump();
    CHECK(G.resets == 2 && done_of(i)->seq < G.seq_reset && done_of(o)->seq < G.seq_reset,
          "completions before reset()");
    CHECK(UDC(D->ep_queue(0x81, i)) == -CZ_ESHUTDOWN, "queue on a disabled EP");
    freereq(i);
    freereq(o);
    /* the bus works again */
    u8 b[64];
    u32 got;
    CHECK(h_control(0x80, 6, 0x0100, 0, 64, b, &got) == HC_OK && got == 18, "after reset");
    CHECK(h_control(0x00, 5, 3, 0, 0, NULL, NULL) == HC_OK && h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK,
          "re-enumerated");
    cz_usb_req_t *x = mkreq(2000, 14, true);
    CHECK(UDC(D->ep_queue(0x81, x)) == 0 && h_bulk_in(1, buf, 4096, &got) == H_ACK && got == 2000 &&
          pat_ok(buf, 2000, 0, 14), "IN after reset: %u", got);
    pump();
    freereq(x);
    /* reset and enum done in one interrupt, requests pending */
    cz_usb_req_t *y = mkreq(4096, 15, false), *w = mkreq(512, 0, false);
    CHECK(UDC(D->ep_queue(0x81, y)) == 0 && UDC(D->ep_queue(0x01, w)) == 0, "queue before reset");
    host_bus_reset();
    host_enum_done(true);
    pump();
    CHECK(G.resets == 3, "combined reset");
    CHECK(done_of(y) && done_of(w) && done_of(y)->status == -CZ_ESHUTDOWN &&
          done_of(y)->seq < G.seq_reset && done_of(w)->seq < G.seq_reset,
          "combined reset: completions before reset()");
    freereq(y);
    freereq(w);
    no_violations("reset during transfer");
}

static void t_bus_events(void)
{
    fresh();
    enumerate(true);
    host_suspend();
    pump();
    CHECK(G.suspends == 1 && st().suspended && G.disconnects == 0, "suspend");
    host_resume();
    pump();
    CHECK(G.resumes == 1 && !st().suspended, "resume");

    cz_usb_req_t *o = mkreq(512, 0, false);
    CHECK(UDC(D->ep_queue(0x01, o)) == 0, "queue");
    host_vbus(false);
    pump();
    CHECK(G.disconnects == 1 && done_of(o) && done_of(o)->status == -CZ_ESHUTDOWN &&
          done_of(o)->seq < G.seq_disc, "session end: disconnect after completions");
    CHECK(!st().connected && st().disconnects == 1, "not connected");
    host_vbus(true);
    pump();
    CHECK(st().sessions == 1, "session request counted");
    M.vbus_effective_for_host = true;
    connect(true);
    CHECK(G.resets == 2 && st().connected, "host back");

    /* VBUS sensing without session-end interrupt: suspend + no B-session */
    M.vbus = false;
    host_suspend();
    pump();
    CHECK(G.disconnects == 2 && G.suspends == 1, "suspend without VBUS = disconnect");
    M.vbus = true;
    M.vbus_effective_for_host = true;

    /* B-valid override */
    connect(true);
    dwc2_set_bvalid_override(true);
    CHECK((M.gotgctl & (GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL)) == (GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL),
          "override bits");
    M.vbus = false;
    host_suspend();
    pump();
    CHECK(G.suspends == 2 && G.disconnects == 2, "override: suspend stays a suspend");
    dwc2_set_bvalid_override(false);
    CHECK(!(M.gotgctl & GOTGCTL_BVALOEN), "override off");
    M.vbus = true;
    freereq(o);
    no_violations("bus events");
}

static void t_stop_restart(void)
{
    fresh();
    enumerate(true);
    cz_usb_req_t *i = mkreq(4096, 1, false), *o = mkreq(4096, 0, false);
    CHECK(UDC(D->ep_queue(0x81, i)) == 0 && UDC(D->ep_queue(0x01, o)) == 0, "queue");
    int pon = power_off_calls;
    UDCV(D->stop());
    CHECK(done_of(i) && done_of(i)->status == -CZ_ESHUTDOWN && done_of(o) &&
          done_of(o)->status == -CZ_ESHUTDOWN, "stop completes requests");
    CHECK(G.disconnects == 1 && done_of(i)->seq < G.seq_disc, "disconnect after completions");
    CHECK(!M.powered && power_off_calls == pon + 1 && !irq_fn, "powered off, irq released");
    CHECK(M.dctl & DCTL_SFTDISCON, "soft disconnected before power off");
    u64 acc = M.rd + M.wr;
    now_us += 5000000;
    pump();
    UDCV(D->stop());
    CHECK(M.rd + M.wr == acc && M.unpowered_access == 0, "no register access after stop");
    CHECK(UDC(D->ep_queue(0x81, i)) == -CZ_ESHUTDOWN, "queue after stop");
    freereq(i);
    freereq(o);
    /* restart, enumerate again */
    memset(&G, 0, sizeof(G));
    memset(&H, 0, sizeof(H));
    enumerate(true);
    CHECK(G.resets == 1 && threads_created == 1, "restart: worker reused");
    no_violations("stop/restart");
}

static void t_full_speed(void)
{
    fresh();
    dwc2_set_force_fs(true);
    CHECK(start() == 0, "start fs");
    dwc2_set_force_fs(false);
    CHECK((M.dcfg & 3u) == DCFG_DEVSPD_FS, "DCFG FS");
    connect(false);
    CHECK(G.speed == CZ_USB_SPEED_FULL, "full speed reported");
    CHECK(h_control(0x00, 5, 4, 0, 0, NULL, NULL) == HC_OK && h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK,
          "configured at FS");
    CHECK(M.in[1].mps == 64, "mps 64");
    u8 buf[2048];
    u32 got;
    cz_usb_req_t *i = mkreq(1000, 3, false), *o = mkreq(512, 0, false);
    CHECK(UDC(D->ep_queue(0x81, i)) == 0 && h_bulk_in(1, buf, 2048, &got) == H_ACK && got == 1000 &&
          pat_ok(buf, 1000, 0, 3), "FS IN 1000: %u", got);
    for (u32 k = 0; k < 200; k++)
        buf[k] = pat(k, 9);
    CHECK(UDC(D->ep_queue(0x01, o)) == 0 && h_bulk_out(1, buf, 200, false) == H_ACK, "FS OUT");
    pump();
    CHECK(done_of(o) && done_of(o)->actual == 200 && pat_ok(o->buf, 200, 0, 9), "FS OUT 200");
    freereq(i);
    freereq(o);
    no_violations("full speed");
}

static int sh(const char *line)
{
    char tmp[128], *argv[8];
    int argc = 0;
    snprintf(tmp, sizeof(tmp), "%s", line);
    for (char *p = strtok(tmp, " "); p && argc < 8; p = strtok(NULL, " "))
        argv[argc++] = p;
    tty_len = 0;
    tty_out[0] = 0;
    int r = dwc2_shell_cmd(NULL, argc, argv);
    if (verbose)
        printf("    $ %s -> %d\n%s", line, r, tty_out);
    return r;
}

static void t_shell(void)
{
    fresh();
    CHECK(sh("dwc2") == 0 && strstr(tty_out, "stopped"), "status: %s", tty_out);
    CHECK(sh("dwc2 regs") == 0 && strstr(tty_out, "powered off"), "regs while stopped");
    CHECK(sh("dwc2 probe") == 0 && strstr(tty_out, "4f54280a") && strstr(tty_out, "dedicated") && !M.powered,
          "probe: %s", tty_out);
    CHECK(sh("dwc2 start") == 0 && strstr(tty_out, "test gadget up"), "start: %s", tty_out);
    CHECK(UDC(D->start(&fg_ops, NULL)) == -CZ_EBUSY, "gadget excluded while the test gadget runs");
    CHECK(sh("dwc2 probe") == 0 && strstr(tty_out, "in use"), "probe while running");
    G.mps = 512;
    host_bus_reset();
    host_enum_done(true);
    pump();
    u8 b[256];
    u32 got;
    CHECK(h_control(0x80, 6, 0x0100, 0, 64, b, &got) == HC_OK && got == 18 && b[8] == 0x09 && b[9] == 0x12,
          "test gadget device descriptor");
    CHECK(h_control(0x80, 6, 0x0200, 0, 255, b, &got) == HC_OK && got == 32 && b[22] == 0x00 && b[23] == 0x02,
          "config (mps 512)");
    CHECK(h_control(0x80, 6, 0x0302, 0, 255, b, &got) == HC_OK && got > 2 && b[1] == 3, "string");
    CHECK(h_control(0x00, 5, 3, 0, 0, NULL, NULL) == HC_OK && h_control(0x00, 9, 1, 0, 0, NULL, NULL) == HC_OK,
          "configured");
    u8 *buf = malloc(40000);
    u32 total = 0;
    while (total < 40000) {
        CHECK(h_bulk_in(1, buf, 512, &got) == H_ACK && got == 512, "source");
        total += got;
        if (got != 512)
            break;
    }
    memset(buf, 0xA5, 40000);
    CHECK(h_bulk_out(1, buf, 40000, false) == H_ACK, "sink");
    pump();
    CHECK(sh("dwc2") == 0 && strstr(tty_out, "test gadget") && strstr(tty_out, "high"), "status: %s", tty_out);
    CHECK(sh("dwc2 regs") == 0 && strstr(tty_out, "GSNPSID") && strstr(tty_out, "DIEPCTL"), "regs: %s", tty_out);
    CHECK(sh("dwc2 stop") == 0 && strstr(tty_out, "stopped") && !M.powered, "stop: %s", tty_out);
    CHECK(sh("dwc2 stop") == 0 && strstr(tty_out, "not running"), "stop twice");
    CHECK(sh("dwc2 bogus") == 1 && strstr(tty_out, "usage"), "usage");
    CHECK(sh("dwc2 bvalid on") == 0 && st().bvalid_override, "bvalid on");
    CHECK(sh("dwc2 bvalid off") == 0 && !st().bvalid_override, "bvalid off");
    free(buf);
    no_violations("shell");

    fresh();
    M.host_only = true;
    CHECK(sh("dwc2 start") == 1 && strstr(tty_out, "start failed") && strstr(tty_out, "device mode"),
          "QEMU start: %s", tty_out);
    CHECK(!M.powered && !irq_fn, "QEMU: off again");
    CHECK(sh("dwc2") == 0 && strstr(tty_out, "last start failed"), "status shows the failure: %s", tty_out);
    no_violations("shell qemu");
}

static void t_initcall(void)
{
    registered = NULL;
    platform = CZ_PLATFORM_EMU;
    CHECK(dwc2_test_initcall() == 0 && !registered, "emulator: pv driver instead");
    platform = CZ_PLATFORM_QEMU;
    CHECK(dwc2_test_initcall() == 0 && registered && !strcmp(registered->name, "dwc2"), "plain QEMU registers");
    registered = NULL;
    platform = CZ_PLATFORM_HW;
    CHECK(dwc2_test_initcall() == 0 && registered == D, "hardware registers");
    CHECK(!M.powered || st().started == false, "init does not power the controller");
}

/* The board's Host/Slave switch: on Host the controller belongs to the USB
 * host stack (ID pin low); the device driver must not take it. */
static void t_role(void)
{
    fresh();
    role_refuse = 1;
    CHECK(start() == -CZ_EBUSY, "start while the host stack owns the core");
    CHECK(!M.powered && !irq_fn && role_owner == 0, "role refused: powered %d", M.powered);
    no_violations("role refused");

    fresh();
    M.id_low = true;
    CHECK(start() == -CZ_EBUSY, "start with the switch on Host");
    CHECK(probes == 1, "switch probed once (%d)", probes);
    CHECK(!M.powered && !irq_fn && role_owner == 0, "switch on Host: powered %d owner %d", M.powered,
          role_owner);
    CHECK(id_events == 1, "host side told once (%d)", id_events);
    CHECK(st().last_start_error == -CZ_EBUSY && !strcmp(st().last_start_step, "switch"),
          "status step %s", st().last_start_step);
    CHECK(!(M.gusbcfg & GUSBCFG_FORCEDEVMODE), "device mode forced with the switch on Host");
    no_violations("switch on Host");

    /* flipped while the console runs: the PC is gone (suspend); the ID pin
     * is only logged (it is not reliable on the board) */
    fresh();
    enumerate(true);
    CHECK(role_owner == 1 && id_events == 0 && lost_events == 0, "device role while running");
    host_id(true);
    pump();
    CHECK(id_events == 0 && lost_events == 0, "ID change acted on (%d/%d)", id_events, lost_events);
    host_suspend();
    pump();
    CHECK(lost_events == 1 && id_events == 0, "PC gone reported once (%d)", lost_events);
    UDCV(D->stop());
    pump();
    CHECK(role_owner == 0 && !M.powered, "role given back at stop");
    host_id(false);
    CHECK(start() == 0 && role_owner == 1, "start again on Slave");
    no_violations("switch flip");
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    D = dwc2_driver();
    t_fifo_layout();
    t_initcall();
    t_start_failures();
    t_start_regs();
    t_enumeration();
    t_bulk_out();
    t_bulk_in();
    t_halt();
    t_dequeue();
    t_reset_during_transfer();
    t_bus_events();
    t_stop_restart();
    t_role();
    t_full_speed();
    t_shell();
    fresh();
    printf("usb_dwc2: %d checks, %d failed (model: %llu register reads, %llu writes)\n", n_checks, n_fail,
           (unsigned long long)total_rd, (unsigned long long)total_wr);
    return n_fail ? 1 : 0;
}
