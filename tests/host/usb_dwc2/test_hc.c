/* Host test of the DWC2 host controller's channel logic (drivers/usb/dwc2_host.c,
 * built into this file): split transactions through a hub's transaction
 * translator, which QEMU cannot emulate (its hub is full speed).
 *
 * The register model only records what the driver programs; the test plays
 * the TT and the device: after each programmed split it sets the channel's
 * HCINT (ACK, NYET, NAK, XferCompl, errors), HCTSIZ and the data, and runs
 * the interrupt handler.  Timers and the clock are fakes the test advances.
 *   tests/host/usb_dwc2/run.sh   (builds and runs this too)
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dwc2_host.c"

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

/* ---- register model --------------------------------------------------------- */
static u32 regs[0x1000 / 4];
static int launches[DWC2_MAX_HOST_CH];

static int chan_reg(u32 off, u32 base)
{
    if (off < 0x500u || off >= 0x500u + DWC2_MAX_HOST_CH * 0x20u || (off - 0x500u) % 0x20u != base - 0x500u)
        return -1;
    return (int)((off - 0x500u) / 0x20u);
}

u32 dwc2_rd(u32 off) { return regs[off / 4]; }

void dwc2_wr(u32 off, u32 v)
{
    int n;
    if ((n = chan_reg(off, 0x508u)) >= 0) {          /* HCINT: write 1 to clear */
        regs[off / 4] &= ~v;
        return;
    }
    if ((n = chan_reg(off, 0x500u)) >= 0) {          /* HCCHAR */
        if (v & HCCHAR_CHDIS) {
            regs[off / 4] = v & ~(HCCHAR_CHENA | HCCHAR_CHDIS);
            return;
        }
        if (v & HCCHAR_CHENA)
            launches[n]++;
        regs[off / 4] = v;
        return;
    }
    regs[off / 4] = v;
}

/* ---- kernel stubs ------------------------------------------------------------- */
static u64 now_us;
u64 cz_time_us(void) { return now_us; }
u64 cz_time_ms(void) { return now_us / 1000; }
void cz_sleep_ms(u32 ms) { now_us += (u64)ms * 1000; }

static struct {
    cz_timer_t *t;
    u32 delay;
    void (*fn)(cz_timer_t *, void *);
    void *arg;
    bool on;
} tm[32];

void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg)
{
    (void)period_ms;
    int free = -1;
    for (int i = 0; i < 32; i++) {
        if (tm[i].t == t) {
            free = i;
            break;
        }
        if (free < 0 && !tm[i].t)
            free = i;
    }
    tm[free].t = t;
    tm[free].delay = delay_ms;
    tm[free].fn = fn;
    tm[free].arg = arg;
    tm[free].on = true;
}

void cz_timer_stop(cz_timer_t *t)
{
    for (int i = 0; i < 32; i++)
        if (tm[i].t == t)
            tm[i].on = false;
}

/* the pending delay of channel n's timer, or of the next poll if it gave the
 * channel back; -1 if none */
static int timer_of(unsigned n)
{
    for (int i = 0; i < 32; i++)
        if ((tm[i].t == &h.ch[n].timer || (tm[i].t == &h.poll_timer && !h.ch[n].x)) && tm[i].on)
            return (int)tm[i].delay;
    return -1;
}

/* the timer fires: its callback, then the worker's pass */
static void fire(unsigned n)
{
    for (int i = 0; i < 32; i++)
        if ((tm[i].t == &h.ch[n].timer || (tm[i].t == &h.poll_timer && !h.ch[n].x)) && tm[i].on) {
            tm[i].on = false;
            now_us += (u64)tm[i].delay * 1000;
            tm[i].fn(tm[i].t, tm[i].arg);
        }
    split_run_due();
    flush_done();
    schedule();
}

void cz_sem_init(cz_sem_t *s, int count) { (void)s; (void)count; }
void cz_sem_post(cz_sem_t *s) { (void)s; }
int cz_sem_wait(cz_sem_t *s, int timeout_ms) { (void)s; (void)timeout_ms; return -CZ_ETIMEDOUT; }
cz_thread_t *cz_thread_create(const char *name, void (*fn)(void *), void *arg, size_t stack, int prio)
{
    (void)name; (void)fn; (void)arg; (void)stack; (void)prio;
    return NULL;
}
cz_platform_t cz_platform(void) { return CZ_PLATFORM_EMU; }
int cz_setting_get_int(const char *key, int def) { (void)key; return def; }
int cz_irq_register(int irq, cz_irq_handler_t fn, void *arg) { (void)irq; (void)fn; (void)arg; return 0; }
void cz_irq_unregister(int irq) { (void)irq; }
void cz_irq_enable(int irq) { (void)irq; }
void cz_irq_disable(int irq) { (void)irq; }
int cz_mbox_set_power_state(u32 dev, bool on, bool wait) { (void)dev; (void)on; (void)wait; return 0; }
void *cz_dma_alloc(size_t size, size_t align) { (void)align; return calloc(1, size); }
void cz_dma_free(void *p) { free(p); }
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    if (!verbose)
        return;
    va_list ap;
    va_start(ap, fmt);
    printf("[%s] ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
int cz_tty_printf(cz_tty_t *t, const char *fmt, ...) { (void)t; (void)fmt; return 0; }
void dwc2_get_status(dwc2_status_t *st) { memset(st, 0, sizeof(*st)); }
void cz_usbh_root_event(bool connected) { (void)connected; }
void cz_usbh_host_stopped(void) {}
int cz_usb_console_start(void) { return 0; }
void cz_usb_console_stop(void) {}
int cz_usb_console_info(cz_usb_console_info_t *out) { (void)out; return -1; }
void cz_usb_msc_stop(void) {}
int cz_usb_msc_info(cz_msc_info_t *out) { (void)out; return -1; }

/* ---- harness -------------------------------------------------------------------- */
static cz_usbh_dev_t hub = { .addr = 1, .speed = CZ_USB_SPEED_HIGH };
static cz_usbh_dev_t fsdev = { .addr = 2, .speed = CZ_USB_SPEED_FULL, .port = 3, .parent = &hub, .ep_mps0 = 8 };
static cz_usbh_dev_t lsdev = { .addr = 3, .speed = CZ_USB_SPEED_LOW, .port = 4, .parent = &hub, .ep_mps0 = 8 };
static cz_usbh_dev_t hsdev = { .addr = 4, .speed = CZ_USB_SPEED_HIGH, .port = 1, .parent = &hub, .ep_mps0 = 64 };
static cz_usbh_dev_t fshub = { .addr = 5, .speed = CZ_USB_SPEED_FULL, .port = 2, .parent = &hub };
static cz_usbh_dev_t deep = { .addr = 6, .speed = CZ_USB_SPEED_LOW, .port = 1, .parent = &fshub };

static int done_n, done_status;
static u32 done_actual;
static void done_cb(cz_usbh_xfer_t *x)
{
    done_n++;
    done_status = x->status;
    done_actual = x->actual;
}

static void hc_setup(void)
{
    memset(regs, 0, sizeof(regs));
    memset(launches, 0, sizeof(launches));
    memset(tm, 0, sizeof(tm));
    for (unsigned n = 0; n < DWC2_MAX_HOST_CH; n++) {
        u8 *b = h.ch[n].bounce;
        memset(&h.ch[n], 0, sizeof(h.ch[n]));
        h.ch[n].bounce = b ? b : calloc(1, BOUNCE_SIZE);
    }
    h.q_head = h.q_tail = h.done_head = h.done_tail = NULL;
    h.poll_at = 0;
    h.started = h.powered = true;
    h.n_ch = 8;
    h.max_pkts = 1023;
    done_n = 0;
    now_us = 1000000;
}

static unsigned chan(const cz_usbh_xfer_t *x) { return (unsigned)x->hc_priv[XP_CHAN] - 1u; }
static u32 R(u32 off) { return regs[off / 4]; }
static bool csplit_set(unsigned n) { return (R(DWC2_HCSPLT(n)) & HCSPLT_COMPSPLT) != 0; }
static u32 xfersize(unsigned n) { return HCTSIZ_GET_XFERSIZE(R(DWC2_HCTSIZ(n))); }
static u32 pid(unsigned n) { return HCTSIZ_GET_PID(R(DWC2_HCTSIZ(n))); }
static bool dir_in(unsigned n) { return (R(DWC2_HCCHAR(n)) & HCCHAR_EPDIR_IN) != 0; }

/* the TT / device answers the programmed split: the core halts the channel */
static void answer(unsigned n, u32 hcint, u32 left, u32 next_pid)
{
    regs[DWC2_HCINT(n) / 4] = hcint | HCINT_CHHLTD;
    u32 ts = R(DWC2_HCTSIZ(n)) & ~(0x7FFFFu | (0x3FFu << 19) | (3u << 29));
    regs[DWC2_HCTSIZ(n) / 4] = ts | HCTSIZ_XFERSIZE(left) | HCTSIZ_PKTCNT(left ? 1 : 0) | HCTSIZ_PID(next_pid);
    regs[DWC2_HCCHAR(n) / 4] &= ~HCCHAR_CHENA;
    chan_irq(n);
    flush_done();
    schedule();
}

/* ---- tests -------------------------------------------------------------------------- */
static void t_tt_address(void)
{
    hc_setup();
    CHECK(!cz_hcd_needs_split(&hub) && !cz_hcd_needs_split(&hsdev), "high speed: no split");
    CHECK(tt_of(&fsdev) == (HCSPLT_SPLTENA | HCSPLT_XACTPOS_ALL | HCSPLT_HUBADDR(1) | HCSPLT_PRTADDR(3)),
          "full-speed device on hub port 3: %08x", tt_of(&fsdev));
    /* low speed behind a full-speed hub behind the high-speed one: the TT is the
     * high-speed hub, the port the one the full-speed hub hangs on */
    CHECK(tt_of(&deep) == (HCSPLT_SPLTENA | HCSPLT_XACTPOS_ALL | HCSPLT_HUBADDR(1) | HCSPLT_PRTADDR(2)),
          "deep: %08x", tt_of(&deep));
    cz_usbh_dev_t root_fs = { .addr = 7, .speed = CZ_USB_SPEED_FULL };
    CHECK(!cz_hcd_needs_split(&root_fs), "full speed on the root port: no split");
}

static void t_interrupt_poll(void)
{
    hc_setup();
    u8 buf[8] = { 0 };
    cz_usbh_xfer_t x = { .dev = &fsdev, .ep = 0x81, .type = CZ_USB_EP_INTR, .mps = 8, .buf = buf, .length = 8,
                         .complete = done_cb, .interval_ms = 10, .interval_max_ms = 64 };
    fsdev.toggle[1][1] = 0;
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    unsigned n = chan(&x);
    CHECK(launches[n] == 1, "start split programmed");
    CHECK(R(DWC2_HCSPLT(n)) == tt_of(&fsdev), "HCSPLT %08x", R(DWC2_HCSPLT(n)));
    u32 cc = R(DWC2_HCCHAR(n));
    CHECK(((cc >> 18) & 3u) == CZ_USB_EP_BULK && dir_in(n) && ((cc >> 22) & 0x7Fu) == 2 && !(cc & HCCHAR_LSPDDEV),
          "HCCHAR %08x: bulk IN to address 2", cc);
    CHECK(xfersize(n) == 8 && HCTSIZ_GET_PKTCNT(R(DWC2_HCTSIZ(n))) == 1 && pid(n) == HC_PID_DATA0, "one packet DATA0");

    answer(n, HCINT_ACK, 8, HC_PID_DATA0);              /* TT took the start split */
    CHECK(launches[n] == 2 && csplit_set(n) && xfersize(n) == 8 && pid(n) == HC_PID_DATA0, "complete split");
    for (int i = 0; i < (int)NYET_FAST; i++)
        answer(n, HCINT_NYET, 8, HC_PID_DATA0);
    CHECK(launches[n] == 2 + NYET_FAST && csplit_set(n) && timer_of(n) < 0, "NYETs: CSPLIT again at once");
    answer(n, HCINT_NYET, 8, HC_PID_DATA0);
    CHECK(launches[n] == 2 + NYET_FAST && timer_of(n) == 1, "more NYETs: wait 1 ms (timer %d)", timer_of(n));
    fire(n);
    CHECK(launches[n] == 3 + NYET_FAST && csplit_set(n), "CSPLIT after the wait");

    answer(n, HCINT_NAK, 8, HC_PID_DATA0);              /* the mouse has nothing */
    CHECK(timer_of(n) == 10 && launches[n] == 3 + NYET_FAST, "NAK: next poll in interval_ms (%d)", timer_of(n));
    fire(n);
    CHECK(launches[n] == 4 + NYET_FAST && !csplit_set(n), "poll: a new start split");
    /* NAKing for 2.5 s: interval doubled twice; for long: interval_max_ms */
    now_us += 2500000;
    answer(n, HCINT_ACK, 8, HC_PID_DATA0);
    answer(n, HCINT_NAK, 8, HC_PID_DATA0);
    CHECK(timer_of(n) == 40, "idle 2.5 s: poll every 40 ms (%d)", timer_of(n));
    fire(n);
    now_us += 10000000;
    answer(n, HCINT_ACK, 8, HC_PID_DATA0);
    answer(n, HCINT_NAK, 8, HC_PID_DATA0);
    CHECK(timer_of(n) == 64, "idle: interval_max_ms (%d)", timer_of(n));
    fire(n);

    /* a report: 4 bytes in the complete split */
    answer(n, HCINT_ACK, 8, HC_PID_DATA0);
    memcpy(h.ch[n].bounce, "\x01\x02\x03\x04", 4);
    int launched = launches[n];
    answer(n, HCINT_XFERCOMPL, 4, HC_PID_DATA1);
    CHECK(done_n == 1 && done_status == 0 && done_actual == 4 && !memcmp(buf, "\x01\x02\x03\x04", 4),
          "report delivered (n %d status %d actual %u)", done_n, done_status, done_actual);
    CHECK(fsdev.toggle[1][1] == 1, "data toggle now DATA1");
    CHECK(!h.ch[n].x && timer_of(n) < 0 && launches[n] == launched, "channel free, nothing pending");

    /* the next poll starts at interval_ms again and uses DATA1 */
    CHECK(cz_usbh_submit(&x) == 0, "resubmit");
    n = chan(&x);
    CHECK(pid(n) == HC_PID_DATA1 && !csplit_set(n), "DATA1 start split");
    answer(n, HCINT_ACK, 8, HC_PID_DATA1);
    answer(n, HCINT_NAK, 8, HC_PID_DATA1);
    CHECK(timer_of(n) == 10, "fresh transfer: interval_ms (%d)", timer_of(n));
    /* cancel while waiting for the timer */
    CHECK(cz_usbh_cancel(&x) == 0, "cancel");
    flush_done();
    CHECK(done_n == 2 && done_status == -CZ_ECANCELED && timer_of(n) < 0 && !h.ch[n].x,
          "cancelled: timer stopped (status %d, timer %d)", done_status, timer_of(n));
}

static void t_low_speed(void)
{
    hc_setup();
    u8 buf[8];
    cz_usbh_xfer_t x = { .dev = &lsdev, .ep = 0x81, .type = CZ_USB_EP_INTR, .mps = 8, .buf = buf, .length = 8,
                         .complete = done_cb };
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    unsigned n = chan(&x);
    u32 cc = R(DWC2_HCCHAR(n));
    CHECK(((cc >> 18) & 3u) == CZ_USB_EP_CONTROL && (cc & HCCHAR_LSPDDEV), "low speed: 'control' to the TT, LS");
    CHECK(R(DWC2_HCSPLT(n)) == tt_of(&lsdev), "port 4");
    answer(n, HCINT_ACK, 8, HC_PID_DATA0);
    answer(n, HCINT_NAK, 8, HC_PID_DATA0);
    CHECK(timer_of(n) == (int)SPLIT_POLL_MS, "default interval %d", timer_of(n));
    fire(n);
    /* transaction errors: start over after 1 ms, give up after MAX_XACT_ERRS */
    for (unsigned i = 0; i < MAX_XACT_ERRS; i++) {
        answer(n, HCINT_XACTERR, 8, HC_PID_DATA0);
        CHECK(timer_of(n) == 1 && done_n == 0, "error %u: retry in 1 ms", i + 1);
        fire(n);
        CHECK(!csplit_set(n), "retry with a start split");
    }
    answer(n, HCINT_XACTERR, 8, HC_PID_DATA0);
    CHECK(done_n == 1 && done_status == -CZ_EIO && !h.ch[n].x, "too many errors: -EIO (%d)", done_status);
    /* a stall */
    done_n = 0;
    lsdev.toggle[1][1] = 1;
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    n = chan(&x);
    answer(n, HCINT_ACK, 8, HC_PID_DATA1);
    answer(n, HCINT_STALL, 8, HC_PID_DATA1);
    CHECK(done_n == 1 && done_status == -CZ_EPIPE && lsdev.toggle[1][1] == 0, "stall: -EPIPE, toggle reset");
}

static void t_control(void)
{
    hc_setup();
    u8 desc[18];
    memset(desc, 0, sizeof(desc));
    cz_usbh_xfer_t x = { .dev = &fsdev, .type = CZ_USB_EP_CONTROL, .buf = desc, .length = sizeof(desc),
                         .complete = done_cb };
    x.setup.bmRequestType = 0x80;
    x.setup.bRequest = 6;
    x.setup.wValue = 0x0100;
    x.setup.wLength = 18;
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    unsigned n = chan(&x);
    CHECK(!dir_in(n) && pid(n) == HC_PID_SETUP && xfersize(n) == 8 && !csplit_set(n) &&
              !memcmp(h.ch[n].bounce, "\x80\x06\x00\x01\x00\x00\x12\x00", 8),
          "SETUP start split");
    CHECK(((R(DWC2_HCCHAR(n)) >> 18) & 3u) == CZ_USB_EP_CONTROL && (R(DWC2_HCCHAR(n)) & 0x7FFu) == 8, "control, mps 8");
    answer(n, HCINT_ACK, 8, HC_PID_SETUP);
    CHECK(csplit_set(n) && xfersize(n) == 0 && !dir_in(n), "SETUP complete split carries no data");
    answer(n, HCINT_XFERCOMPL, 0, HC_PID_SETUP);
    CHECK(dir_in(n) && pid(n) == HC_PID_DATA1 && xfersize(n) == 8 && !csplit_set(n), "data stage: DATA1 IN split");
    answer(n, HCINT_ACK, 8, HC_PID_DATA1);
    int l = launches[n];
    answer(n, HCINT_NAK, 8, HC_PID_DATA1);              /* control IN NAK: again at once */
    CHECK(launches[n] == l + 1 && !csplit_set(n) && timer_of(n) < 0, "control IN NAK: no wait");
    static const u8 dd[18] = { 18, 1, 0x00, 0x02, 0, 0, 0, 8, 0x27, 0x06, 0x01, 0x00, 0, 1, 1, 2, 3, 1 };
    u32 next = HC_PID_DATA1;
    for (int off = 0; off < 18; off += 8) {
        int len = 18 - off < 8 ? 18 - off : 8;
        answer(n, HCINT_ACK, 8, next);
        CHECK(csplit_set(n), "CSPLIT for bytes %d", off);
        memcpy(h.ch[n].bounce, dd + off, (size_t)len);
        next = next == HC_PID_DATA1 ? HC_PID_DATA0 : HC_PID_DATA1;
        answer(n, HCINT_XFERCOMPL, 8 - (u32)len, next);
        if (off + 8 < 18)
            CHECK(dir_in(n) && pid(n) == next && !csplit_set(n), "next packet %s", next == HC_PID_DATA0 ? "DATA0" : "DATA1");
    }
    CHECK(!dir_in(n) && pid(n) == HC_PID_DATA1 && xfersize(n) == 0 && !csplit_set(n), "status stage: OUT ZLP split");
    answer(n, HCINT_ACK, 0, HC_PID_DATA1);
    answer(n, HCINT_XFERCOMPL, 0, HC_PID_DATA0);
    CHECK(done_n == 1 && done_status == 0 && done_actual == 18 && !memcmp(desc, dd, 18),
          "descriptor read through the TT (status %d, %u bytes)", done_status, done_actual);
}

static void t_nyet_forever(void)
{
    hc_setup();
    u8 buf[8];
    cz_usbh_xfer_t x = { .dev = &fsdev, .ep = 0x82, .type = CZ_USB_EP_BULK, .mps = 8, .buf = buf, .length = 8,
                         .complete = done_cb };
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    unsigned n = chan(&x);
    answer(n, HCINT_ACK, 8, HC_PID_DATA0);
    for (unsigned i = 0; i < NYET_MAX; i++) {
        answer(n, HCINT_NYET, 8, HC_PID_DATA0);
        if (timer_of(n) >= 0)
            fire(n);
    }
    CHECK(csplit_set(n) && done_n == 0, "still asking after %u NYETs", NYET_MAX);
    answer(n, HCINT_NYET, 8, HC_PID_DATA0);
    CHECK(timer_of(n) == 1 && h.ch[n].errs == 1, "a stuck TT counts as an error and starts over");
    fire(n);
    CHECK(!csplit_set(n), "start split again");
}

static void t_split_out(void)
{
    hc_setup();
    u8 data[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
    cz_usbh_xfer_t x = { .dev = &fsdev, .ep = 0x02, .type = CZ_USB_EP_BULK, .mps = 8, .buf = data, .length = 10,
                         .complete = done_cb };
    fsdev.toggle[0][2] = 0;
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    unsigned n = chan(&x);
    CHECK(!dir_in(n) && xfersize(n) == 8 && !memcmp(h.ch[n].bounce, data, 8), "first packet in the start split");
    for (unsigned i = 0; i < SPLIT_NAK_FAST; i++)
        answer(n, HCINT_NAK, 8, HC_PID_DATA0);         /* TT buffers full */
    CHECK(timer_of(n) < 0 && launches[n] == 1 + (int)SPLIT_NAK_FAST, "NAKed OUT: again at once");
    answer(n, HCINT_NAK, 8, HC_PID_DATA0);
    CHECK(timer_of(n) == 1, "then 1 ms apart");
    fire(n);
    answer(n, HCINT_ACK, 8, HC_PID_DATA0);
    CHECK(csplit_set(n) && xfersize(n) == 0, "OUT complete split: no data");
    answer(n, HCINT_XFERCOMPL, 0, HC_PID_DATA1);
    CHECK(!csplit_set(n) && xfersize(n) == 2 && pid(n) == HC_PID_DATA1 && !memcmp(h.ch[n].bounce, data + 8, 2),
          "second packet, DATA1");
    answer(n, HCINT_ACK, 2, HC_PID_DATA1);
    answer(n, HCINT_XFERCOMPL, 0, HC_PID_DATA0);
    CHECK(done_n == 1 && done_status == 0 && done_actual == 10 && fsdev.toggle[0][2] == 0, "10 bytes out");
}

static void t_high_speed_unchanged(void)
{
    hc_setup();
    u8 *buf = calloc(1, 2048);
    cz_usbh_xfer_t x = { .dev = &hsdev, .ep = 0x81, .type = CZ_USB_EP_INTR, .mps = 512, .buf = buf, .length = 2048,
                         .complete = done_cb };
    CHECK(cz_usbh_submit(&x) == 0, "submit");
    unsigned n = chan(&x);
    CHECK(R(DWC2_HCSPLT(n)) == 0 && xfersize(n) == 2048 && ((R(DWC2_HCCHAR(n)) >> 18) & 3u) == CZ_USB_EP_BULK,
          "high speed: no split, the whole transfer, interrupt as bulk");
    cz_usbh_cancel(&x);
    flush_done();
    free(buf);
}

/* The device with two hubs, the LAN chip, a mouse receiver (3 endpoints) and a
 * keyboard (2): 8 endpoints that wait for ever, 8 channels.  Every split one is
 * asked again and again, and a control transfer still finds a channel. */
static void t_many_endpoints(void)
{
    hc_setup();
    static cz_usbh_dev_t hub2 = { .addr = 3, .speed = CZ_USB_SPEED_HIGH, .port = 2, .parent = &hub };
    static cz_usbh_dev_t mouse = { .addr = 8, .speed = CZ_USB_SPEED_FULL, .port = 1, .parent = &hub2, .ep_mps0 = 64 };
    static cz_usbh_dev_t kbd = { .addr = 9, .speed = CZ_USB_SPEED_FULL, .port = 2, .parent = &hub2, .ep_mps0 = 8 };
    static u8 buf[8][64];
    cz_usbh_xfer_t x[8];
    memset(x, 0, sizeof(x));
    static const struct { cz_usbh_dev_t *dev; u8 ep; } e[8] = {
        { &hub, 0x81 }, { &hsdev, 0x81 }, { &hub2, 0x81 },
        { &mouse, 0x82 }, { &mouse, 0x83 }, { &kbd, 0x81 }, { &kbd, 0x82 }, { &mouse, 0x81 } };
    for (int i = 0; i < 8; i++) {
        x[i] = (cz_usbh_xfer_t){ .dev = e[i].dev, .ep = e[i].ep, .type = CZ_USB_EP_INTR, .mps = 64, .buf = buf[i],
                                 .length = 64, .complete = done_cb, .interval_ms = 4, .interval_max_ms = 64 };
        CHECK(cz_usbh_submit(&x[i]) == 0, "submit %d", i);
    }
    int asked[8] = { 0 };
    for (int round = 0; round < 400; round++) {
        bool any = false;
        for (unsigned n = 0; n < 8; n++) {
            cz_usbh_xfer_t *o = h.ch[n].x;
            if (!o || !h.ch[n].split || !(R(DWC2_HCCHAR(n)) & HCCHAR_CHENA))
                continue;
            any = true;
            if (csplit_set(n)) {
                asked[o - x]++;
                answer(n, HCINT_NAK, 64, HC_PID_DATA0);
            } else {
                answer(n, HCINT_ACK, 64, HC_PID_DATA0);
            }
        }
        if (!any) {
            unsigned free = 0;
            for (unsigned n = 0; n < 8; n++)
                free += !h.ch[n].x;
            CHECK(free == 5, "between polls only the high-speed INs hold channels (%u free)", free);
            for (unsigned n = 0; n < 8; n++)
                if (!h.ch[n].x) {
                    CHECK(timer_of(n) > 0, "a poll is due");
                    fire(n);
                    break;
                }
        }
    }
    for (int i = 3; i < 8; i++)
        CHECK(asked[i] > 20, "endpoint %d asked %d times", i, asked[i]);

    /* the mouse moves: its report arrives */
    unsigned n = 0;
    for (int k = 0; k < 50 && !x[7].hc_priv[XP_CHAN]; k++) {
        for (n = 0; n < 8 && h.ch[n].x; n++) {}
        fire(n);
        for (n = 0; n < 8; n++)
            if (h.ch[n].x && h.ch[n].split && h.ch[n].x != &x[7])
                answer(n, HCINT_NAK, 64, HC_PID_DATA0);
    }
    CHECK(x[7].hc_priv[XP_CHAN] != 0, "the mouse is asked");
    n = chan(&x[7]);
    if (!csplit_set(n))
        answer(n, HCINT_ACK, 64, HC_PID_DATA0);
    memcpy(h.ch[n].bounce, "\x00\x05", 2);
    done_n = 0;
    answer(n, HCINT_XFERCOMPL, 56, HC_PID_DATA1);
    CHECK(done_n == 1 && done_status == 0 && done_actual == 8 && buf[7][1] == 5, "report delivered");

    /* two transfers for one endpoint stay in order while the first is between polls */
    cz_usbh_xfer_t second = x[3];
    second.hc_next = NULL;
    memset(second.hc_priv, 0, sizeof(second.hc_priv));
    CHECK(cz_usbh_submit(&second) == 0 && !second.hc_priv[XP_CHAN], "the second one waits");

    cz_hcd_abort_dev(&mouse);
    cz_hcd_abort_dev(&kbd);
    CHECK(!h.poll_at && !h.q_head, "devices gone: no timer, nothing queued");
    abort_all();
    flush_done();
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    t_tt_address();
    t_interrupt_poll();
    t_low_speed();
    t_control();
    t_nyet_forever();
    t_split_out();
    t_high_speed_unchanged();
    t_many_endpoints();
    printf("usb_dwc2 host channels (splits): %d checks, %d failed\n", n_checks, n_fail);
    return n_fail ? 1 : 0;
}
