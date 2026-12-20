/* BSC I2C masters: BSC1 (0x3F804000) on GPIO2 (SDA) / GPIO3 (SCL), ALT0 =
 * the board bus (cz_i2c_*), and BSC0 (0x3F205000) on GPIO44 / GPIO45, ALT1 =
 * the camera connector's bus (cz_i2c_bus_* with CZ_I2C_BUS_CAM).  Each
 * controller has its own state, mutex and statistics; BSC0 is set up on its
 * first use only.
 *
 * Interrupt driven (IRQ 53, shared by the three BSC controllers) with the
 * Linux i2c-bcm2835 state machine:
 *   - the TX FIFO is NOT pre-filled; it is filled from the TXW interrupt
 *     (writing the FIFO before ST is also ignored by QEMU's model);
 *   - repeated START (write then read): as soon as the last byte of the write
 *     message is in the FIFO (the transfer is active, TA=1), the read message
 *     is started (A, DLEN, C=ST|READ).  The controller then issues Sr instead
 *     of STOP (BCM2835 datasheet: "poll TA, then start the next transfer");
 *   - DONE ends the transfer; ERR = NACK; CLKT = clock stretch timeout
 *     (CLKT.TOUT = 35 ms worth of SCL cycles);
 *   - one FIFO serves both directions and its level flags (TXD, RXD, TXE,
 *     RXF) do not say which: once the read is queued, the write's last bytes
 *     are still in the FIFO and set RXD.  Received data is therefore only
 *     taken on RXR (3/4 full while a read is underway) or DONE, and the
 *     write's last bytes go in at most RS_TAIL at a time, so that they alone
 *     can never reach the RXR level (12).  The handler also runs when another
 *     controller raised the shared IRQ, so it acts on the status alone.
 *     (Taking data on RXD once removed the register address of a write+read
 *     on the board bus while the camera bus was busy: the controller then
 *     read on, nobody emptied the FIFO, and RXR interrupts froze the device.)
 * Without the IRQ (registration failure / forced) the same state machine is
 * polled from the calling thread with short sleeps.  Never write C with
 * I2CEN unless starting a transfer (QEMU starts a transfer on I2CEN).      */
#include <cz/kernel.h>
#include <cz/soc.h>
#include "soc_priv.h"

#define BSC_C      (b->base + 0x00)
#define BSC_S      (b->base + 0x04)
#define BSC_DLEN   (b->base + 0x08)
#define BSC_A      (b->base + 0x0C)
#define BSC_FIFO   (b->base + 0x10)
#define BSC_DIV    (b->base + 0x14)
#define BSC_DEL    (b->base + 0x18)
#define BSC_CLKT   (b->base + 0x1C)

#define C_READ     (1u << 0)
#define C_CLEAR    (1u << 4)
#define C_ST       (1u << 7)
#define C_INTD     (1u << 8)
#define C_INTT     (1u << 9)
#define C_INTR     (1u << 10)
#define C_I2CEN    (1u << 15)

#define S_TA       (1u << 0)
#define S_DONE     (1u << 1)
#define S_TXW      (1u << 2)
#define S_RXR      (1u << 3)
#define S_TXD      (1u << 4)
#define S_RXD      (1u << 5)
#define S_TXE      (1u << 6)
#define S_RXF      (1u << 7)
#define S_ERR      (1u << 8)
#define S_CLKT     (1u << 9)
#define S_LEN      (1u << 31)     /* software: length mismatch */

typedef struct {
    u8    *buf;
    size_t len;
    bool   rd;
} i2c_msg_t;

typedef struct {
    uintptr_t   base;
    u8          sda, scl, alt, id;
    bool        inited, use_irq;
    u32         hz, actual_hz, core_hz;
    cz_mutex_t  lock;
    cz_waitq_t  wq;
    /* transfer state (shared with the IRQ handler) */
    i2c_msg_t   msgs[2];
    int         nmsgs, cur;
    u8          addr;
    u8         *ptr;
    size_t      remaining;
    volatile bool done;
    volatile u32  err;
    /* statistics */
    u32 xfers, nacks, timeouts, clkts, irqs;
} bsc_t;

static bsc_t buses[2] = {
    [CZ_I2C_BUS_CAM] = { .base = SOC_PERIPH(0x205000), .sda = SOC_GPIO_I2C0_SDA, .scl = SOC_GPIO_I2C0_SCL,
                         .alt = CZ_GPIO_ALT1, .id = 0, .hz = CZ_I2C_CAM_HZ,
                         .lock = CZ_MUTEX_INIT(buses[CZ_I2C_BUS_CAM].lock),
                         .wq = CZ_WAITQ_INIT(buses[CZ_I2C_BUS_CAM].wq) },
    [CZ_I2C_BUS_BOARD] = { .base = SOC_PERIPH(0x804000), .sda = SOC_GPIO_I2C1_SDA, .scl = SOC_GPIO_I2C1_SCL,
                           .alt = CZ_GPIO_ALT0, .id = 1, .hz = CZ_I2C_HZ,
                           .lock = CZ_MUTEX_INIT(buses[CZ_I2C_BUS_BOARD].lock),
                           .wq = CZ_WAITQ_INIT(buses[CZ_I2C_BUS_BOARD].wq) },
};
static bool isr_registered, isr_ok;

bool soc_i2c_force_poll;   /* selftest: exercise the polled path */

static void apply_timing(bsc_t *b)
{
    u32 div, del, clkt;
    b->core_hz = cz_soc_core_clock();
    soc_i2c_timing(b->core_hz, b->hz, &div, &del, &clkt, &b->actual_hz);
    soc_wr(BSC_DIV, div);
    soc_wr(BSC_DEL, del);
    soc_wr(BSC_CLKT, clkt);
}

/* ---- state machine (IRQs masked) -------------------------------------------- */
#define RS_TAIL 8   /* last bytes of a write before a repeated START: TXW (< 4) + 8 < 12 */

static void fill_tx(bsc_t *b)
{
    /* before a read, keep the last RS_TAIL bytes for the next TXW */
    size_t keep = b->cur + 1 < b->nmsgs && b->remaining > RS_TAIL ? RS_TAIL : 0;
    while (b->remaining > keep && (soc_rd(BSC_S) & S_TXD)) {
        soc_wr(BSC_FIFO, *b->ptr++);
        b->remaining--;
    }
}

static void drain_rx(bsc_t *b)
{
    while (b->remaining && (soc_rd(BSC_S) & S_RXD)) {
        *b->ptr++ = (u8)soc_rd(BSC_FIFO);
        b->remaining--;
    }
}

static void start_msg(bsc_t *b, int i)
{
    i2c_msg_t *m = &b->msgs[i];
    b->cur = i;
    b->ptr = m->buf;
    b->remaining = m->len;
    u32 c = C_I2CEN | C_ST;
    if (m->rd)
        c |= C_READ | C_INTR;
    else if (m->len)
        c |= C_INTT;
    if (i == b->nmsgs - 1)
        c |= C_INTD;
    soc_wr(BSC_S, S_DONE);                  /* stale DONE (QEMU ends each msg) */
    soc_wr(BSC_A, b->addr);
    soc_wr(BSC_DLEN, (u32)m->len);
    soc_wr(BSC_C, c);
}

static void complete(bsc_t *b, u32 err)
{
    soc_wr(BSC_C, C_CLEAR);                 /* disables the controller + INT enables */
    soc_wr(BSC_S, S_CLKT | S_ERR | S_DONE);
    b->err = err;
    b->done = true;
    cz_waitq_wake_all(&b->wq);
}

static void service(bsc_t *b)
{
    if (b->done)
        return;
    u32 s = soc_rd(BSC_S);
    if (s & (S_CLKT | S_ERR)) {
        complete(b, s & (S_CLKT | S_ERR));
        return;
    }
    i2c_msg_t *m = &b->msgs[b->cur];
    if (s & S_DONE) {
        if (m->rd) {
            drain_rx(b);
            s = soc_rd(BSC_S);
        }
        if (b->remaining || (m->rd && (s & S_RXD)) || b->cur != b->nmsgs - 1)
            complete(b, S_LEN);
        else
            complete(b, 0);
        return;
    }
    if (!m->rd && (s & S_TXW)) {
        if (!b->remaining) {
            if (b->cur == b->nmsgs - 1)
                return;                      /* all queued, waiting for DONE */
            complete(b, S_LEN);
            return;
        }
        fill_tx(b);
        if (!b->remaining && b->cur + 1 < b->nmsgs)
            start_msg(b, b->cur + 1);       /* repeated START */
        return;
    }
    if (m->rd && (s & S_RXR)) {
        if (!b->remaining) {
            complete(b, S_LEN);             /* more data than asked for: stop it */
            return;
        }
        drain_rx(b);
    }
}

/* IRQ 53 is shared by BSC0, BSC1 and BSC2. */
static void i2c_isr(int irq, void *arg)
{
    (void)irq; (void)arg;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(buses); i++) {
        bsc_t *b = &buses[i];
        if (!b->inited)
            continue;
        if (!b->nmsgs) {
            /* not ours or spurious: keep this controller quiet */
            if (soc_rd(BSC_C) & (C_INTD | C_INTT | C_INTR))
                soc_wr(BSC_C, C_CLEAR);
            continue;
        }
        b->irqs++;
        service(b);
    }
}

static void i2c_init_hw(bsc_t *b)
{
    if (b->inited)
        return;
    cz_gpio_fsel(b->sda, b->alt);
    cz_gpio_fsel(b->scl, b->alt);
    cz_gpio_pull(b->sda, CZ_PULL_UP);
    cz_gpio_pull(b->scl, CZ_PULL_UP);
    soc_wr(BSC_C, C_CLEAR);
    soc_wr(BSC_S, S_CLKT | S_ERR | S_DONE);
    apply_timing(b);
    cz_irqflags_t f = cz_irq_save();
    if (!isr_registered) {
        isr_registered = true;
        isr_ok = cz_irq_register(CZ_IRQ_I2C, i2c_isr, NULL) == 0;
    }
    b->use_irq = isr_ok;
    b->inited = true;
    cz_irq_restore(f);
}

/* 9 SCL pulses + STOP by bit-banging, for a slave holding SDA low. HW only. */
static void bus_recover(bsc_t *b)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return;
    cz_gpio_fsel(b->sda, CZ_GPIO_IN);
    if (cz_gpio_read(b->sda)) {
        cz_gpio_fsel(b->sda, b->alt);
        return;
    }
    CZ_LOGW("i2c", "i2c%u: SDA stuck low, recovering bus", b->id);
    cz_gpio_write(b->scl, 1);
    cz_gpio_fsel(b->scl, CZ_GPIO_OUT);
    for (int i = 0; i < 9 && !cz_gpio_read(b->sda); i++) {
        cz_gpio_write(b->scl, 0);
        cz_delay_us(5);
        cz_gpio_write(b->scl, 1);
        cz_delay_us(5);
    }
    /* STOP: SDA low -> high while SCL high */
    cz_gpio_write(b->sda, 0);
    cz_gpio_fsel(b->sda, CZ_GPIO_OUT);
    cz_delay_us(5);
    cz_gpio_write(b->sda, 1);
    cz_delay_us(5);
    cz_gpio_fsel(b->sda, b->alt);
    cz_gpio_fsel(b->scl, b->alt);
}

static bsc_t *bus_get(int bus)
{
    return bus >= 0 && bus < (int)CZ_ARRAY_SIZE(buses) ? &buses[bus] : NULL;
}

static int xfer(bsc_t *b, u8 addr, i2c_msg_t *msgs, int n)
{
    if (!b || addr > 0x7F)
        return -CZ_EINVAL;
    for (int i = 0; i < n; i++)
        if (msgs[i].len > 0xFFFF || (msgs[i].len && !msgs[i].buf) || (msgs[i].rd && !msgs[i].len))
            return -CZ_EINVAL;
    if (cz_in_irq())
        return -CZ_EPERM;
    cz_mutex_lock(&b->lock);
    i2c_init_hw(b);
    if (b->core_hz != cz_soc_core_clock())
        apply_timing(b);
    /* time budget: bits on the wire x2 + two clock-stretch timeouts + slack */
    size_t bytes = 0;
    for (int i = 0; i < n; i++)
        bytes += msgs[i].len + 1;
    u32 hz = b->actual_hz ? b->actual_hz : 100000;
    u32 budget_ms = (u32)((u64)bytes * 9 * 2000 / hz) + 2 * 35 + 30;
    bool poll = !b->use_irq || soc_i2c_force_poll;

    cz_irqflags_t f = cz_irq_save();
    b->msgs[0] = msgs[0];
    if (n > 1)
        b->msgs[1] = msgs[1];
    b->nmsgs = n;
    b->addr = addr;
    b->done = false;
    b->err = 0;
    soc_wr(BSC_C, C_CLEAR);
    soc_wr(BSC_S, S_CLKT | S_ERR | S_DONE);
    start_msg(b, 0);
    if (poll)
        service(b);
    cz_irq_restore(f);

    int r = 0;
    if (!poll) {
        r = cz_wait_event(&b->wq, b->done, (int)budget_ms);
    } else {
        u64 dl = cz_time_us() + (u64)budget_ms * 1000;
        for (;;) {
            f = cz_irq_save();
            service(b);
            bool d = b->done;
            cz_irq_restore(f);
            if (d)
                break;
            if (cz_time_us() >= dl) {
                r = -CZ_ETIMEDOUT;
                break;
            }
            cz_sleep_us(50);
        }
    }
    f = cz_irq_save();
    if (r < 0 && !b->done) {
        soc_wr(BSC_C, C_CLEAR);
        soc_wr(BSC_S, S_CLKT | S_ERR | S_DONE);
        b->done = true;
    }
    u32 err = b->err;
    b->nmsgs = 0;
    cz_irq_restore(f);

    b->xfers++;
    if (r < 0) {
        b->timeouts++;
        CZ_LOGW("i2c", "i2c%u: transfer to 0x%02x timed out", b->id, addr);
        bus_recover(b);
    } else if (err & S_ERR) {
        b->nacks++;
        r = -CZ_EIO;
    } else if (err & S_CLKT) {
        b->clkts++;
        r = -CZ_ETIMEDOUT;
    } else if (err) {
        r = -CZ_EIO;
    }
    cz_mutex_unlock(&b->lock);
    return r;
}

#ifdef CZ_STALLCHECK
#include <stdio.h>

/* For the stall check's record (kernel/core/stallcheck.c), from its FIQ. */
int cz__stall_dump_i2c(char *buf, size_t n)
{
    int k = 0;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(buses) && k < (int)n; i++) {
        bsc_t *b = &buses[i];
        if (!b->inited)
            continue;
        k += snprintf(buf + k, n - (size_t)k, "i2c%u C %04x S %08x DLEN %u A %02x n%d cur%d rem%u done%d irqs%u; ",
                      b->id, (unsigned)soc_rd(BSC_C), (unsigned)soc_rd(BSC_S), (unsigned)soc_rd(BSC_DLEN),
                      (unsigned)soc_rd(BSC_A), b->nmsgs, b->cur, (unsigned)b->remaining, b->done ? 1 : 0, b->irqs);
    }
    return k;
}
#endif

#define BOARD (&buses[CZ_I2C_BUS_BOARD])

int cz_i2c_bus_write(int bus, u8 addr, const u8 *data, size_t len)
{
    i2c_msg_t m = { (u8 *)data, len, false };
    return xfer(bus_get(bus), addr, &m, 1);
}

int cz_i2c_bus_read(int bus, u8 addr, u8 *data, size_t len)
{
    if (!len)
        return -CZ_EINVAL;
    i2c_msg_t m = { data, len, true };
    return xfer(bus_get(bus), addr, &m, 1);
}

int cz_i2c_bus_write_read(int bus, u8 addr, const u8 *wdata, size_t wlen, u8 *rdata, size_t rlen)
{
    if (!rlen)
        return cz_i2c_bus_write(bus, addr, wdata, wlen);
    if (!wlen)
        return cz_i2c_bus_read(bus, addr, rdata, rlen);
    i2c_msg_t m[2] = { { (u8 *)wdata, wlen, false }, { rdata, rlen, true } };
    return xfer(bus_get(bus), addr, m, 2);
}

void cz_i2c_bus_release(int bus)
{
    bsc_t *b = bus_get(bus);
    if (!b || bus == CZ_I2C_BUS_BOARD)
        return;
    cz_mutex_lock(&b->lock);
    if (b->inited) {
        soc_wr(BSC_C, C_CLEAR);
        soc_wr(BSC_S, S_CLKT | S_ERR | S_DONE);
        cz_gpio_fsel(b->sda, CZ_GPIO_IN);
        cz_gpio_fsel(b->scl, CZ_GPIO_IN);
        cz_gpio_pull(b->sda, CZ_PULL_NONE);
        cz_gpio_pull(b->scl, CZ_PULL_NONE);
        b->inited = false;
    }
    cz_mutex_unlock(&b->lock);
}

void cz_i2c_bus_stats(int bus, u32 *xfers, u32 *nacks, u32 *timeouts)
{
    bsc_t *b = bus_get(bus);
    if (!b)
        return;
    if (xfers)
        *xfers = b->xfers;
    if (nacks)
        *nacks = b->nacks;
    if (timeouts)
        *timeouts = b->timeouts + b->clkts;
}

int cz_i2c_write(u8 addr, const u8 *data, size_t len)
{
    return cz_i2c_bus_write(CZ_I2C_BUS_BOARD, addr, data, len);
}

int cz_i2c_read(u8 addr, u8 *data, size_t len)
{
    return cz_i2c_bus_read(CZ_I2C_BUS_BOARD, addr, data, len);
}

int cz_i2c_write_read(u8 addr, const u8 *wdata, size_t wlen, u8 *rdata, size_t rlen)
{
    return cz_i2c_bus_write_read(CZ_I2C_BUS_BOARD, addr, wdata, wlen, rdata, rlen);
}

int cz_i2c_reg_write8(u8 addr, u8 reg, u8 val)
{
    u8 buf[2] = { reg, val };
    return cz_i2c_write(addr, buf, 2);
}

int cz_i2c_reg_read8(u8 addr, u8 reg, u8 *val)
{
    return cz_i2c_write_read(addr, &reg, 1, val, 1);
}

int cz_i2c_reg_read(u8 addr, u8 reg, u8 *buf, size_t len)
{
    return cz_i2c_write_read(addr, &reg, 1, buf, len);
}

int cz_i2c_reg_write(u8 addr, u8 reg, const u8 *buf, size_t len)
{
    u8 tmp[65];
    if (len > 64 || (len && !buf))
        return -CZ_EINVAL;
    tmp[0] = reg;
    for (size_t i = 0; i < len; i++)
        tmp[1 + i] = buf[i];
    return cz_i2c_write(addr, tmp, len + 1);
}

int cz_i2c_probe(u8 addr)
{
    return cz_i2c_write(addr, NULL, 0);
}

void cz_i2c_set_speed(u32 hz)
{
    bsc_t *b = BOARD;
    if (!hz)
        hz = CZ_I2C_HZ;
    cz_mutex_lock(&b->lock);
    b->hz = hz;
    if (b->inited)
        apply_timing(b);
    cz_mutex_unlock(&b->lock);
}

u32 cz_i2c_get_speed(void)
{
    bsc_t *b = BOARD;
    if (!b->actual_hz) {
        u32 a;
        soc_i2c_timing(cz_soc_core_clock(), b->hz, NULL, NULL, NULL, &a);
        return a;
    }
    return b->actual_hz;
}

void soc_i2c_stats(u32 *xfers, u32 *nacks, u32 *timeouts, u32 *irqs)
{
    bsc_t *b = BOARD;
    *xfers = b->xfers;
    *nacks = b->nacks;
    *timeouts = b->timeouts + b->clkts;
    *irqs = b->irqs;
}

static int i2c_init(void)
{
    bsc_t *b = BOARD;
    cz_mutex_lock(&b->lock);
    i2c_init_hw(b);
    cz_mutex_unlock(&b->lock);
    CZ_LOGD("i2c", "BSC1 %u Hz (core %u Hz), %s", b->actual_hz, b->core_hz, b->use_irq ? "irq" : "polled");
    return 0;
}
CZ_INIT(i2c_init, CZ_INIT_BUS);
