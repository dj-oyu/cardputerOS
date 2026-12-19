/* PL011 UART0 for the Bluetooth HCI link (hardware only).
 *
 * GPIO30 CTS, 31 RTS, 32 TXD, 33 RXD (ALT3).  Baud from the UART reference
 * clock (mailbox CZ_CLK_UART, 48 MHz with current firmware; raised to 48 MHz
 * when too slow for the requested baud).  RX: IRQ (RX FIFO 1/2 + receive
 * timeout) into a 4 KiB ring.  When the ring is full the RX interrupts are
 * masked: the FIFO fills and, with flow control, RTS drops so the controller
 * stops sending (no data loss).  TX: written straight into the FIFO; when it
 * is full the writer sleeps until the TX interrupt (FIFO <= 1/8).
 *
 * In QEMU / the emulator the PL011 is the kernel console, so everything here
 * returns -CZ_ENODEV unless cz_platform() == CZ_PLATFORM_HW.             */
#include <cz/kernel.h>
#include <cz/soc.h>
#include "soc_priv.h"

#define U_BASE     SOC_PERIPH(0x201000)
#define U_DR       (U_BASE + 0x00)
#define U_RSRECR   (U_BASE + 0x04)
#define U_FR       (U_BASE + 0x18)
#define U_IBRD     (U_BASE + 0x24)
#define U_FBRD     (U_BASE + 0x28)
#define U_LCRH     (U_BASE + 0x2C)
#define U_CR       (U_BASE + 0x30)
#define U_IFLS     (U_BASE + 0x34)
#define U_IMSC     (U_BASE + 0x38)
#define U_MIS      (U_BASE + 0x40)
#define U_ICR      (U_BASE + 0x44)

#define FR_BUSY    (1u << 3)
#define FR_RXFE    (1u << 4)
#define FR_TXFF    (1u << 5)
#define FR_TXFE    (1u << 7)
#define LCRH_FEN   (1u << 4)
#define LCRH_WLEN8 (3u << 5)
#define CR_UARTEN  (1u << 0)
#define CR_TXE     (1u << 8)
#define CR_RXE     (1u << 9)
#define CR_RTS     (1u << 11)
#define CR_RTSEN   (1u << 14)
#define CR_CTSEN   (1u << 15)
#define INT_RX     (1u << 4)
#define INT_TX     (1u << 5)
#define INT_RT     (1u << 6)
#define INT_FE     (1u << 7)
#define INT_PE     (1u << 8)
#define INT_BE     (1u << 9)
#define INT_OE     (1u << 10)
#define INT_ALL    0x7FFu
#define INT_RXSET  (INT_RX | INT_RT | INT_OE)

#define RING 4096u

static struct {
    bool          inited;
    bool          flow;
    bool          rx_throttled;
    u32           baud, clk;
    u8            ring[RING];
    volatile u32  head, tail;       /* head = write (IRQ), tail = read */
    cz_waitq_t    rx_wq, tx_wq;
    cz_mutex_t    wlock;
    u32           overruns, errors, dropped;
} u = { .rx_wq = CZ_WAITQ_INIT(u.rx_wq), .tx_wq = CZ_WAITQ_INIT(u.tx_wq),
        .wlock = CZ_MUTEX_INIT(u.wlock) };

static bool hw(void) { return cz_platform() == CZ_PLATFORM_HW; }

static void uart_isr(int irq, void *arg)
{
    (void)irq; (void)arg;
    u32 mis = soc_rd(U_MIS);
    if (mis & (INT_RXSET | INT_FE | INT_PE | INT_BE)) {
        while (!(soc_rd(U_FR) & FR_RXFE)) {
            if (u.head - u.tail >= RING) {
                /* ring full: stop draining, let the FIFO + RTS throttle */
                soc_wr(U_IMSC, soc_rd(U_IMSC) & ~(INT_RX | INT_RT));
                u.rx_throttled = true;
                break;
            }
            u32 d = soc_rd(U_DR);
            if (d & 0xF00) {
                u.errors++;
                if (d & 0x800)
                    u.overruns++;
            }
            u.ring[u.head % RING] = (u8)d;
            u.head++;
        }
        soc_wr(U_ICR, INT_RXSET | INT_FE | INT_PE | INT_BE);
        cz_waitq_wake_all(&u.rx_wq);
    }
    if (mis & INT_TX) {
        soc_wr(U_IMSC, soc_rd(U_IMSC) & ~INT_TX);
        soc_wr(U_ICR, INT_TX);
        cz_waitq_wake_all(&u.tx_wq);
    }
}

static int wait_idle(int timeout_ms)
{
    u64 dl = cz_time_us() + (u64)timeout_ms * 1000;
    while ((soc_rd(U_FR) & FR_BUSY) || !(soc_rd(U_FR) & FR_TXFE)) {
        if (cz_time_us() > dl)
            return -CZ_ETIMEDOUT;
        if (cz_thread_self() && !cz_in_irq())
            cz_sleep_us(100);
        else
            cz_delay_us(10);
    }
    return 0;
}

static int program(u32 baud)
{
    u32 ibrd, fbrd, actual;
    if (soc_uart_divisor(u.clk, baud, &ibrd, &fbrd, &actual) < 0)
        return -CZ_EINVAL;
    u32 cr = soc_rd(U_CR);
    soc_wr(U_CR, 0);                       /* disable while reprogramming */
    soc_wr(U_IBRD, ibrd);
    soc_wr(U_FBRD, fbrd);
    soc_wr(U_LCRH, LCRH_WLEN8 | LCRH_FEN); /* LCRH write latches IBRD/FBRD */
    soc_wr(U_CR, cr);
    u.baud = baud;
    CZ_LOGD("uart0", "%u baud (clk %u, ibrd %u fbrd %u, actual %u)", baud, u.clk, ibrd, fbrd, actual);
    return 0;
}

int cz_uart0_init(u32 baud, bool flow_control)
{
    if (!hw())
        return -CZ_ENODEV;
    if (!baud)
        baud = 115200;
    u32 clk = 0;
    if (cz_mbox_get_clock_rate(CZ_CLK_UART, &clk) < 0 || !clk)
        clk = 48000000;
    if (clk < 16 * baud) {
        cz_mbox_set_clock_rate(CZ_CLK_UART, 48000000, false);
        if (cz_mbox_get_clock_rate(CZ_CLK_UART, &clk) < 0 || !clk)
            clk = 48000000;
    }
    if (clk < 16 * baud)
        return -CZ_EINVAL;
    u.clk = clk;

    if (u.inited)
        wait_idle(100);
    soc_wr(U_CR, 0);
    soc_wr(U_IMSC, 0);
    soc_wr(U_LCRH, 0);                     /* flush FIFOs */
    soc_wr(U_ICR, INT_ALL);
    soc_wr(U_RSRECR, 0);

    /* pins: CTS (pull-up), RTS, TXD, RXD (pull-up) on ALT3 */
    cz_gpio_pull(SOC_GPIO_BT_CTS, CZ_PULL_UP);
    cz_gpio_pull(SOC_GPIO_BT_RTS, CZ_PULL_NONE);
    cz_gpio_pull(SOC_GPIO_BT_TXD, CZ_PULL_NONE);
    cz_gpio_pull(SOC_GPIO_BT_RXD, CZ_PULL_UP);
    for (unsigned p = SOC_GPIO_BT_CTS; p <= SOC_GPIO_BT_RXD; p++)
        cz_gpio_fsel(p, CZ_GPIO_ALT3);

    cz_irqflags_t f = cz_irq_save();
    u.head = u.tail = 0;
    u.rx_throttled = false;
    cz_irq_restore(f);
    u.flow = flow_control;
    soc_wr(U_IFLS, (2u << 3) | 0u);        /* RX at 1/2, TX at 1/8 */
    soc_wr(U_CR, 0);
    int r = program(baud);
    if (r < 0)
        return r;
    soc_wr(U_IMSC, INT_RXSET | INT_FE | INT_PE | INT_BE);
    u32 cr = CR_UARTEN | CR_TXE | CR_RXE | (flow_control ? (CR_RTSEN | CR_CTSEN) : CR_RTS);
    soc_wr(U_CR, cr);
    if (!u.inited) {
        cz_irq_register(CZ_IRQ_UART0, uart_isr, NULL);
        u.inited = true;
    } else {
        cz_irq_enable(CZ_IRQ_UART0);
    }
    return 0;
}

int cz_uart0_set_baud(u32 baud)
{
    if (!hw() || !u.inited)
        return -CZ_ENODEV;
    if (!baud)
        return -CZ_EINVAL;
    if (u.clk < 16 * baud) {
        u32 clk = 0;
        cz_mbox_set_clock_rate(CZ_CLK_UART, 48000000, false);
        if (cz_mbox_get_clock_rate(CZ_CLK_UART, &clk) == 0 && clk)
            u.clk = clk;
        if (u.clk < 16 * baud)
            return -CZ_EINVAL;
    }
    wait_idle(100);
    return program(baud);
}

int cz_uart0_write(const u8 *data, size_t len)
{
    if (!hw() || !u.inited)
        return -CZ_ENODEV;
    if (cz_in_irq())
        return -CZ_EPERM;
    if (!len)
        return 0;
    cz_mutex_lock(&u.wlock);
    size_t n = 0;
    int r = 0;
    while (n < len) {
        while (n < len && !(soc_rd(U_FR) & FR_TXFF))
            soc_wr(U_DR, data[n++]);
        if (n == len)
            break;
        cz_irqflags_t f = cz_irq_save();
        soc_wr(U_IMSC, soc_rd(U_IMSC) | INT_TX);
        cz_irq_restore(f);
        /* with CTS flow control the peer may hold us off for a while */
        if (cz_wait_event(&u.tx_wq, !(soc_rd(U_FR) & FR_TXFF), 1000) < 0) {
            r = -CZ_ETIMEDOUT;
            break;
        }
    }
    cz_mutex_unlock(&u.wlock);
    return n ? (int)n : r;
}

int cz_uart0_read(u8 *buf, size_t len, int timeout_ms)
{
    if (!hw() || !u.inited)
        return -CZ_ENODEV;
    if (!len)
        return 0;
    if (cz_wait_event(&u.rx_wq, u.head != u.tail, timeout_ms) < 0)
        return 0;
    cz_irqflags_t f = cz_irq_save();
    size_t n = 0;
    while (n < len && u.tail != u.head) {
        buf[n++] = u.ring[u.tail % RING];
        u.tail++;
    }
    if (u.rx_throttled && u.head - u.tail <= RING / 2) {
        u.rx_throttled = false;
        soc_wr(U_IMSC, soc_rd(U_IMSC) | INT_RX | INT_RT);   /* fires at once if data waits */
    }
    cz_irq_restore(f);
    return (int)n;
}

size_t cz_uart0_rx_avail(void)
{
    return u.inited ? (size_t)(u.head - u.tail) : 0;
}

int cz_uart0_drain(int timeout_ms)
{
    if (!hw() || !u.inited)
        return -CZ_ENODEV;
    return wait_idle(timeout_ms < 0 ? 1000000 : timeout_ms);
}

void cz_uart0_close(void)
{
    if (!hw() || !u.inited)
        return;
    wait_idle(50);
    cz_irq_disable(CZ_IRQ_UART0);
    soc_wr(U_IMSC, 0);
    soc_wr(U_CR, 0);
    soc_wr(U_ICR, INT_ALL);
    cz_waitq_wake_all(&u.rx_wq);
    cz_waitq_wake_all(&u.tx_wq);
}

void soc_uart0_stats(u32 *baud, u32 *errors, u32 *overruns)
{
    *baud = u.inited ? u.baud : 0;
    *errors = u.errors;
    *overruns = u.overruns;
}
