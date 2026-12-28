/* Debug console + kernel log + panic.
 *   real hardware: mini UART (UART1) on GPIO14/15, 115200 8N1, IRQ = AUX (29)
 *   QEMU / emulator: PL011 (UART0) which QEMU connects to -serial stdio, IRQ 57
 *
 * TX: 16 KiB ring, drained into the UART FIFO by the TX interrupt (the TX
 *     interrupt is only enabled while the ring holds data).
 * RX: 4 KiB ring filled by the RX interrupt (and by the PV console channel
 *     in the emulator), read with cz_console_read()/cz_console_getc().
 * Before the IRQ is set up and after a panic all output is polled.
 */
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/board.h>
#include <cz/pv_guest.h>
#include <stdio.h>
#include <string.h>
#include "../arch/arch.h"

#define PL011_BASE   (CZ_PERIPH_BASE + 0x201000)
#define PL011_DR     (PL011_BASE + 0x00)
#define PL011_FR     (PL011_BASE + 0x18)
#define PL011_IBRD   (PL011_BASE + 0x24)
#define PL011_FBRD   (PL011_BASE + 0x28)
#define PL011_LCRH   (PL011_BASE + 0x2C)
#define PL011_CR     (PL011_BASE + 0x30)
#define PL011_IFLS   (PL011_BASE + 0x34)
#define PL011_IMSC   (PL011_BASE + 0x38)
#define PL011_MIS    (PL011_BASE + 0x40)
#define PL011_ICR    (PL011_BASE + 0x44)
#define FR_RXFE      (1u << 4)
#define FR_TXFF      (1u << 5)
#define INT_RX       (1u << 4)
#define INT_TX       (1u << 5)
#define INT_RT       (1u << 6)
#define INT_ERR      (0xFu << 7)

#define AUX_BASE     (CZ_PERIPH_BASE + 0x215000)
#define AUX_IRQ      (AUX_BASE + 0x00)
#define AUX_ENABLES  (AUX_BASE + 0x04)
#define MU_IO        (AUX_BASE + 0x40)
#define MU_IER       (AUX_BASE + 0x44)
#define MU_IIR       (AUX_BASE + 0x48)
#define MU_LCR       (AUX_BASE + 0x4C)
#define MU_MCR       (AUX_BASE + 0x50)
#define MU_LSR       (AUX_BASE + 0x54)
#define MU_CNTL      (AUX_BASE + 0x60)
#define MU_BAUD      (AUX_BASE + 0x68)
/* IER: bit0 RX, bit1 TX; bits 2/3 must be set for interrupts to be raised */
#define MU_IER_RX    0x0Du
#define MU_IER_TX    0x02u

#define GPIO_BASE    (CZ_PERIPH_BASE + 0x200000)
#define CONSOLE_BAUD 115200u

#define TX_SIZE 16384u
#define RX_SIZE 4096u

static bool use_mini_uart;
static bool console_ready;
static bool irq_mode;            /* UART interrupts enabled */
static volatile bool panic_mode;
static bool tx_irq_on;
static u32 mu_ier;
static bool pv_con;              /* mirror to the PV console channel */

static u8 tx_ring[TX_SIZE];
static u32 tx_head, tx_tail;
static u8 rx_ring[RX_SIZE];
static u32 rx_head, rx_tail;
static cz_waitq_t rx_wq = CZ_WAITQ_INIT(rx_wq);
extern void cz_console_rx_ready(void) __attribute__((weak));
static void signal_rx(void)
{
    cz_waitq_wake_all(&rx_wq);
    if (cz_console_rx_ready) cz_console_rx_ready();
}
static cz_waitq_t tx_wq = CZ_WAITQ_INIT(tx_wq);
static u32 tx_waiters;
static u32 rx_overruns, tx_dropped, tx_dropped_pending;

enum { TXM_BLOCK, TXM_POLL, TXM_DROP };

#ifdef CZ_SELFTEST_CONSOLE
static u32 tx_blocked_waits;
u32 cz__console_tx_blocked_waits(void) { return tx_blocked_waits; }
#endif

void cz_console_stats(u32 *rx_ovr, u32 *tx_drop)
{
    *rx_ovr = rx_overruns;
    *tx_drop = tx_dropped;
}

static void gpio_alt(unsigned pin, unsigned fn)
{
    uintptr_t reg = GPIO_BASE + (pin / 10) * 4;
    unsigned shift = (pin % 10) * 3;
    mmio_mask32(reg, 7u << shift, fn << shift);
}

/* BCM2835/2837 pull sequence (GPPUD 0x94, GPPUDCLK0 0x98; the BCM2711
 * GPIO_PUP_PDN registers do not exist on this SoC).  Needs cz_time_init(). */
static void gpio_pull_up(unsigned pin)
{
    mmio_write32(GPIO_BASE + 0x94, 2);                    /* pull up */
    cz_delay_us(2);                                       /* >= 150 cycles */
    mmio_write32(GPIO_BASE + 0x98 + (pin / 32) * 4, 1u << (pin % 32));
    cz_delay_us(2);
    mmio_write32(GPIO_BASE + 0x94, 0);
    mmio_write32(GPIO_BASE + 0x98 + (pin / 32) * 4, 0);
}

/* ---- low level UART access (IRQs masked) ---------------------------------- */
static inline bool hw_tx_ready(void)
{
    if (use_mini_uart)
        return mmio_read32(MU_LSR) & 0x20;
    return !(mmio_read32(PL011_FR) & FR_TXFF);
}

static inline void hw_tx_byte(u8 c)
{
    mmio_write32(use_mini_uart ? MU_IO : PL011_DR, c);
}

static inline int hw_rx_byte(void)
{
    if (use_mini_uart) {
        if (mmio_read32(MU_LSR) & 1)
            return (int)(mmio_read32(MU_IO) & 0xFF);
        return -1;
    }
    if (mmio_read32(PL011_FR) & FR_RXFE)
        return -1;
    return (int)(mmio_read32(PL011_DR) & 0xFF);
}

static void hw_tx_irq(bool on)
{
    if (use_mini_uart) {
        mu_ier = on ? (mu_ier | MU_IER_TX) : (mu_ier & ~MU_IER_TX);
        mmio_write32(MU_IER, mu_ier);
    } else if (on) {
        mmio_set32(PL011_IMSC, INT_TX);
    } else {
        mmio_clr32(PL011_IMSC, INT_TX);
        mmio_write32(PL011_ICR, INT_TX);
    }
}

/* ---- rings (IRQs masked) ------------------------------------------------- */
static inline u32 tx_space(void) { return TX_SIZE - (tx_head - tx_tail); }

#ifdef CZ_SELFTEST_CONSOLE
/* Test build: behave like an 8-byte FIFO (QEMU's UART never back-pressures),
 * so the TX interrupt drain and the blocking writer path get exercised. */
#define KICK_LIMIT (!irq_mode || panic_mode ? ~0u : cz_in_irq() ? 8u : tx_irq_on ? 0u : 8u)
#else
#define KICK_LIMIT (~0u)
#endif

static void tx_kick(void)
{
    u32 budget = KICK_LIMIT;
    while (tx_head != tx_tail && budget-- && hw_tx_ready()) {
        hw_tx_byte(tx_ring[tx_tail % TX_SIZE]);
        tx_tail++;
    }
    bool want = irq_mode && !panic_mode && tx_head != tx_tail;
    if (want != tx_irq_on) {
        hw_tx_irq(want);
        tx_irq_on = want;
    }
}

static void tx_poll_one(void)
{
    while (!hw_tx_ready())
        ;
    hw_tx_byte(tx_ring[tx_tail % TX_SIZE]);
    tx_tail++;
}

static void tx_drain_polled(void)
{
    while (tx_head != tx_tail)
        tx_poll_one();
}

static void rx_push(u8 c)
{
    if (rx_head - rx_tail < RX_SIZE)
        rx_ring[rx_head++ % RX_SIZE] = c;
    else
        rx_overruns++;
}

#ifdef CZ_MAP_SD_TRIAL
/* Cap GNSS owns GPIO15 for the entire trial boot, including when Maps
 * is closed. No received byte from this pin may reach the command line. */
extern void cz_map_cap_rx_byte(u8 byte) __attribute__((weak));
#endif

static bool rx_poll_hw(void)
{
    bool got = false;
    int c;
    while ((c = hw_rx_byte()) >= 0) {
#ifdef CZ_MAP_SD_TRIAL
        if (use_mini_uart) {
            if (cz_map_cap_rx_byte)
                cz_map_cap_rx_byte((u8)c);
            continue;
        }
#endif
        rx_push((u8)c);
        got = true;
    }
    return got;
}

/* ---- PV console channel (emulator) --------------------------------------- */
static void pv_mirror(const char *s, size_t n)
{
    if (!pv_con)
        return;
    volatile struct czpv_console *pc = CZ_PV_CONSOLE;
    char tmp[128];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n')
            tmp[k++] = '\r';
        tmp[k++] = s[i];
        if (k >= sizeof(tmp) - 1 || i == n - 1) {
            if (cz_pv_ring_write(&pc->g2h, CZPV_OFF_CON_G2H, tmp, k) < k)
                return;   /* host not draining: drop */
            k = 0;
        }
    }
}

void cz_console_pv_init(void)
{
    if (!cz_pv_present() || !(CZ_PV_HDR->host_features & CZPV_F_CONSOLE))
        return;
    volatile struct czpv_console *pc = CZ_PV_CONSOLE;
    if (!pc->g2h.size)
        pc->g2h.size = CZPV_CON_RING_BYTES;
    if (!pc->h2g.size)
        pc->h2g.size = CZPV_CON_RING_BYTES;
    cz_pv_set_feature(CZPV_F_CONSOLE);
    pv_con = true;
}

void cz_console_pv_poll(void)
{
    if (!pv_con)
        return;
    volatile struct czpv_console *pc = CZ_PV_CONSOLE;
    if (!cz_pv_ring_avail(&pc->h2g))
        return;
    char tmp[256];
    size_t n;
    bool got = false;
    cz_irqflags_t f = cz_irq_save();
    while (RX_SIZE - (rx_head - rx_tail) > 0 &&
           (n = cz_pv_ring_read(&pc->h2g, CZPV_OFF_CON_H2G, tmp,
                                CZ_MIN(sizeof(tmp), RX_SIZE - (rx_head - rx_tail)))) > 0) {
        for (size_t i = 0; i < n; i++)
            rx_push((u8)tmp[i]);
        got = true;
    }
    cz_irq_restore(f);
    if (got)
        signal_rx();
}

/* ---- interrupt ------------------------------------------------------------ */
static void uart_irq(int irq, void *arg)
{
    if (use_mini_uart && !(mmio_read32(AUX_IRQ) & 1))
        return;   /* AUX interrupt from SPI1/SPI2, not ours */
    /* PL011: acknowledge BEFORE draining.  QEMU raises RX only when the FIFO
     * goes from empty to the trigger level; an ack after the drain could
     * clear the interrupt of a byte that arrived meanwhile and RX would stall
     * forever (bytes piling up behind it never re-trigger). */
    if (!use_mini_uart)
        mmio_write32(PL011_ICR, INT_RX | INT_RT | INT_ERR);
    bool got = rx_poll_hw();
    if (got)
        signal_rx();
    tx_kick();
    if (tx_waiters && tx_space() >= TX_SIZE / 4)
        cz_waitq_wake_all(&tx_wq);
}

/* ---- init ----------------------------------------------------------------- */
static u32 core_clock_hz(void)
{
    static u32 msg[16] CZ_ALIGNED(64);    /* one private cache line (cz_early_mbox_call) */
    msg[0] = 8 * 4;
    msg[1] = 0;
    msg[2] = 0x00030002;   /* get clock rate */
    msg[3] = 8;
    msg[4] = 0;
    msg[5] = 4;            /* CORE */
    msg[6] = 0;
    msg[7] = 0;
    if (cz_early_mbox_call(msg) == 0 && msg[6] >= 100000000u && msg[6] <= 1000000000u)
        return msg[6];
    return 250000000u;
}

void cz_console_init(void)
{
    use_mini_uart = (cz_platform() == CZ_PLATFORM_HW);
    if (use_mini_uart) {
        /* The firmware (enable_uart=1 fixes core_freq at 250 MHz) normally
         * has configured it already; redo it with the actual core clock. */
        u32 div = core_clock_hz() / (8 * CONSOLE_BAUD) - 1;
        mmio_set32(AUX_ENABLES, 1);
        mmio_write32(MU_CNTL, 0);
        mmio_write32(MU_IER, 0);
        mmio_write32(MU_LCR, 3);          /* 8 bit */
        mmio_write32(MU_MCR, 0);
        mmio_write32(MU_IIR, 0xC6);       /* clear FIFOs */
        mmio_write32(MU_BAUD, div);
#ifdef CZ_MAP_SD_TRIAL
        gpio_alt(14, 0);                  /* Input. Keep debug TX off the Cap. */
#else
        gpio_alt(14, 2);                  /* ALT5 */
#endif
        gpio_alt(15, 2);
        /* RX pull-up (as Linux uart1_pins: brcm,pull = <0 2>).  GPIO15 resets
         * with a pull-DOWN; with nothing attached to the console pad the
         * mini UART would see a permanent break: garbage bytes and an RX
         * interrupt storm that keeps the CPU out of WFI. */
        gpio_pull_up(15);
        mmio_write32(MU_IIR, 0xC6);       /* drop anything received meanwhile */
        mmio_write32(MU_CNTL, 3);
    } else {
        /* PL011: 115200 8N1 with FIFOs (UARTCLK 48 MHz; QEMU ignores the
         * divisor). */
        mmio_write32(PL011_CR, 0);
        mmio_write32(PL011_IMSC, 0);
        mmio_write32(PL011_ICR, 0x7FF);
        mmio_write32(PL011_IBRD, 26);
        mmio_write32(PL011_FBRD, 3);
        mmio_write32(PL011_LCRH, 0x70);   /* WLEN 8, FEN */
        mmio_write32(PL011_IFLS, 0);      /* RX/TX trigger 1/8 */
        mmio_write32(PL011_CR, 0x301);    /* RXE | TXE | UARTEN */
    }
    console_ready = true;
}

void cz_console_irq_init(void)
{
    if (!console_ready)
        return;
    cz_irqflags_t f = cz_irq_save();
    rx_poll_hw();
    if (use_mini_uart) {
        cz_irq_register(CZ_IRQ_AUX, uart_irq, NULL);
        mu_ier = MU_IER_RX;
        mmio_write32(MU_IER, mu_ier);
    } else {
        cz_irq_register(CZ_IRQ_UART0, uart_irq, NULL);
        mmio_write32(PL011_IMSC, INT_RX | INT_RT);
    }
    irq_mode = true;
    tx_kick();
    cz_irq_restore(f);
}

void cz_console_panic_mode(void)
{
    cz_irqflags_t f = cz_irq_save();
    panic_mode = true;
    if (console_ready) {
        if (tx_irq_on) {
            hw_tx_irq(false);
            tx_irq_on = false;
        }
        tx_drain_polled();
    }
    cz_irq_restore(f);
}

/* ---- output --------------------------------------------------------------- */
static void tx_put_str(const char *s)
{
    while (*s && tx_space() >= 2) {
        if (*s == '\n')
            tx_ring[tx_head++ % TX_SIZE] = '\r';
        tx_ring[tx_head++ % TX_SIZE] = (u8)*s++;
    }
}

static void console_out(const char *s, size_t n, int mode)
{
    if (!console_ready || !n)
        return;
    cz_irqflags_t f = cz_irq_save();
    if (panic_mode || !irq_mode)
        mode = TXM_POLL;
    else if (mode == TXM_BLOCK && (cz_in_irq() || (f & (1u << 7)) || !cz_thread_self()))
        mode = TXM_POLL;     /* IRQ context / IRQs masked: cannot sleep */
    if (CZ_UNLIKELY(tx_dropped_pending) && tx_space() > 64) {
        char m[48];
        snprintf(m, sizeof(m), "\n[console: %u bytes dropped]\n", (unsigned)tx_dropped_pending);
        tx_put_str(m);
        tx_dropped_pending = 0;
    }
    pv_mirror(s, n);
    size_t i = 0;
    while (i < n) {
        u8 c = (u8)s[i];
        u32 need = c == '\n' ? 2 : 1;
        if (tx_space() < need) {
            tx_kick();
            if (tx_space() >= need)
                continue;
            if (mode == TXM_DROP) {
                tx_dropped += (u32)(n - i);
                tx_dropped_pending += (u32)(n - i);
                break;
            }
            if (mode == TXM_POLL) {
                tx_poll_one();
                continue;
            }
            /* TXM_BLOCK: sleep until the TX interrupt frees a quarter of
             * the ring (20 ms safety timeout, then push a byte by hand) */
            tx_waiters++;
#ifdef CZ_SELFTEST_CONSOLE
            tx_blocked_waits++;
#endif
            int r = cz_waitq_wait_until(&tx_wq, cz_time_us() + 20000);
            tx_waiters--;
            if (r < 0)   /* TX interrupt not working? make real progress by polling */
                while (tx_space() < TX_SIZE / 4 && tx_head != tx_tail)
                    tx_poll_one();
            continue;
        }
        if (c == '\n')
            tx_ring[tx_head++ % TX_SIZE] = '\r';
        tx_ring[tx_head++ % TX_SIZE] = c;
        i++;
    }
    tx_kick();
    if (panic_mode || !irq_mode)
        tx_drain_polled();
    cz_irq_restore(f);
}

void cz_console_putc(char c) { console_out(&c, 1, TXM_BLOCK); }
void cz_console_write(const char *s, size_t n) { console_out(s, n, TXM_BLOCK); }

void cz_console_flush(int timeout_ms)
{
    if (!console_ready)
        return;
    u64 dl = timeout_ms < 0 ? ~0ULL : cz_time_us() + (u64)timeout_ms * 1000;
    for (;;) {
        cz_irqflags_t f = cz_irq_save();
        tx_kick();
        bool empty = tx_head == tx_tail;
        bool can_sleep = irq_mode && !panic_mode && !cz_in_irq() && !(f & (1u << 7)) && cz_thread_self();
        if (!empty && !can_sleep)
            tx_drain_polled();
        cz_irq_restore(f);
        if (empty || !can_sleep || cz_time_us() >= dl)
            return;
        cz_sleep_ms(1);
    }
}

/* ---- input ---------------------------------------------------------------- */
int cz_console_getc(void)
{
    if (!console_ready)
        return -1;
    cz_irqflags_t f = cz_irq_save();
    rx_poll_hw();
    int c = -1;
    if (rx_head != rx_tail)
        c = rx_ring[rx_tail++ % RX_SIZE];
    cz_irq_restore(f);
    return c;
}

size_t cz_console_rx_avail(void)
{
    cz_irqflags_t f = cz_irq_save();
    if (console_ready)
        rx_poll_hw();
    size_t n = rx_head - rx_tail;
    cz_irq_restore(f);
    return n;
}

int cz_console_read(char *buf, size_t n, int timeout_ms)
{
    if (!console_ready)
        return -CZ_ENODEV;
    if (!n)
        return 0;
    u64 dl = timeout_ms < 0 ? ~0ULL : cz_time_us() + (u64)timeout_ms * 1000;
    cz_irqflags_t f = cz_irq_save();
    for (;;) {
        rx_poll_hw();      /* cheap; also a safety net against a lost RX interrupt */
        u32 avail = rx_head - rx_tail;
        if (avail) {
            size_t k = CZ_MIN((size_t)avail, n);
            for (size_t i = 0; i < k; i++)
                buf[i] = (char)rx_ring[rx_tail++ % RX_SIZE];
            cz_irq_restore(f);
            return (int)k;
        }
        if (timeout_ms == 0 || cz_in_irq() || !cz_thread_self() || cz_time_us() >= dl)
            break;
        if (!irq_mode) {
            cz_irq_restore(f);
            cz_sleep_ms(10);
            f = cz_irq_save();
            continue;
        }
        cz_waitq_wait_until(&rx_wq, dl);
    }
    cz_irq_restore(f);
    return 0;
}

int cz_printk(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return n;
    if (n > (int)sizeof(buf) - 1)
        n = sizeof(buf) - 1;
    console_out(buf, (size_t)n, TXM_POLL);
    return n;
}

/* ---- log ring ---------------------------------------------------------------- */
#define LOG_RING_SIZE (64 * 1024)
static char log_ring[LOG_RING_SIZE];
static size_t log_head;      /* total bytes written */
static int log_level = CZ_LOG_INFO;

void cz_log_set_level(int level) { log_level = level; }
void cz_log_init(void) { log_head = 0; }

static void ring_put(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        log_ring[(log_head + i) % LOG_RING_SIZE] = s[i];
    log_head += n;
}

size_t cz_log_read(char *buf, size_t len)
{
    cz_irqflags_t f = cz_irq_save();
    size_t avail = log_head < LOG_RING_SIZE ? log_head : LOG_RING_SIZE;
    if (len > avail)
        len = avail;
    size_t start = log_head - len;
    for (size_t i = 0; i < len; i++)
        buf[i] = log_ring[(start + i) % LOG_RING_SIZE];
    cz_irq_restore(f);
    return len;
}

size_t cz_log_read_from(u64 *pos, char *buf, size_t len, u64 *lost)
{
    cz_irqflags_t f = cz_irq_save();
    u64 head = log_head, oldest = head > LOG_RING_SIZE ? head - LOG_RING_SIZE : 0;
    u64 p = *pos;
    if (lost)
        *lost = p < oldest ? oldest - p : 0;
    if (p < oldest)
        p = oldest;
    if (p > head)
        p = head;
    size_t n = head - p < len ? (size_t)(head - p) : len;
    for (size_t i = 0; i < n; i++)
        buf[i] = log_ring[(p + i) % LOG_RING_SIZE];
    *pos = p + n;
    cz_irq_restore(f);
    return n;
}

void cz_log(int level, const char *tag, const char *fmt, ...)
{
    cz__core0_only("cz_log()");
    static const char lv[] = "EWID";
    char buf[384];
    u64 us = cz_time_us();
    int n = snprintf(buf, sizeof(buf), "[%5u.%06u] %c %s: ", (unsigned)(us / 1000000),
                     (unsigned)(us % 1000000), lv[level & 3], tag ? tag : "-");
    if (n < 0)
        n = 0;
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    if (m > 0)
        n += m;
    if (n > (int)sizeof(buf) - 2)
        n = sizeof(buf) - 2;
    if (n > 0 && buf[n - 1] != '\n')
        buf[n++] = '\n';
    cz_irqflags_t f = cz_irq_save();
    ring_put(buf, (size_t)n);
    cz_irq_restore(f);
    if (level <= log_level)
        console_out(buf, (size_t)n, TXM_DROP);
}

/* ---- panic -------------------------------------------------------------------- */
void cz_panic(const char *fmt, ...)
{
    cz_irq_save();
    __asm__ volatile("msr daifset, #1" ::: "memory");   /* and FIQs (stall check) */
    va_list ap;
    va_start(ap, fmt);
    cz__smp_panic(fmt, ap);              /* on a worker core: does not return */
    va_end(ap);
    cz__smp_stop();
    static int depth;
    if (depth++ > 0) {
        /* panic while panicking (e.g. fault in the display driver while
         * drawing the panic screen): print the raw format and stop. */
        if (depth == 2) {
            cz_console_panic_mode();
            cz_printk("\n!!! NESTED PANIC: %s\n", fmt);
        }
        for (;;)
            __asm__ volatile("wfi");
    }
    cz_console_panic_mode();
    char buf[256];
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    cz_thread_t *t = cz_thread_self();
    const char *tn = t ? cz_thread_name(t) : "boot";
    u64 ms = cz_time_ms();
    char line[384];
    int n = snprintf(line, sizeof(line), "\n!!! KERNEL PANIC: %s\n!!! thread '%s', uptime %u.%03u s\n",
                     buf, tn, (unsigned)(ms / 1000), (unsigned)(ms % 1000));
    if (n > (int)sizeof(line) - 1)
        n = sizeof(line) - 1;
    ring_put(line + 1, (size_t)n - 1);
    console_out(line, (size_t)n, TXM_POLL);
    if (cz_pv_present())
        CZ_PV_HDR->guest_state = CZPV_STATE_PANIC;
    extern void cz__panic_hook(const char *msg);
    extern void cz__panic_record(const char *msg, const char *thread);
    extern void cz__panic_restart(void);
    cz__panic_hook(buf);
    cz__panic_record(buf, tn);           /* kept across the restart (panicrec.c) */
    cz__panic_screen(buf, tn);
    cz__panic_restart();                 /* returns if the system stays here */
    console_out("!!! system halted\n", 18, TXM_POLL);
    for (;;)
        __asm__ volatile("wfi");
}
