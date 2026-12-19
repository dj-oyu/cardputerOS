/* Host test of drivers/input/tca8418.c against a fake TCA8418 + fake kernel:
 * reset pulse, reset-line fallbacks (released / inverted wiring), register
 * setup, interrupt -> FIFO drain -> matrix events, INT_STAT clearing, events
 * without K_INT, FIFO overflow handling, stuck-INT back-off.              */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/services.h>
#include "input_priv.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- fake TCA8418 ------------------------------------------------------------ */
static u8 regs[0x30];
static u8 fifo[16];
static int fifo_n;
static bool int_low;          /* INT line level (true = asserted) */
static bool i2c_fail;
static int stuck_int;         /* keep INT low after clearing this many times */
static int ioe_reset_log[8], ioe_reset_n;
/* the keyboard reset line on the IO expander and how the fake chip reacts */
static bool rst_out = true, rst_level = true;
enum { RST_ACTIVE_LOW, RST_RELEASED_ONLY, RST_ACTIVE_HIGH };
static int rst_wiring = RST_ACTIVE_LOW;
static bool chip_answers(void)
{
    switch (rst_wiring) {
    case RST_ACTIVE_LOW:    return !rst_out || rst_level;   /* input = pulled up */
    case RST_RELEASED_ONLY: return !rst_out;
    default:                return rst_out && !rst_level;
    }
}

static void tca_push(int row, int col, bool pressed)
{
    u8 ev = (u8)((row * 10 + col + 1) | (pressed ? 0x80 : 0));
    if (fifo_n < 10) {
        fifo[fifo_n++] = ev;
    } else {                                  /* OVR_FLOW_M=1: drop the oldest */
        memmove(fifo, fifo + 1, 9);
        fifo[9] = ev;
        regs[0x02] |= 0x08;
    }
    regs[0x02] |= 0x01;
    int_low = true;
}

int cz_i2c_reg_read8(u8 addr, u8 reg, u8 *val)
{
    if (addr != CZ_I2C_ADDR_TCA8418 || i2c_fail || !chip_answers())
        return -CZ_EIO;
    if (reg == 0x04) {
        *val = fifo_n ? fifo[0] : 0;
        if (fifo_n)
            memmove(fifo, fifo + 1, (size_t)--fifo_n);
        return 0;
    }
    if (reg == 0x03) {
        *val = (u8)fifo_n;
        return 0;
    }
    *val = regs[reg];
    return 0;
}

int cz_i2c_reg_write8(u8 addr, u8 reg, u8 val)
{
    if (addr != CZ_I2C_ADDR_TCA8418 || i2c_fail || !chip_answers())
        return -CZ_EIO;
    if (reg == 0x02) {                        /* write 1 to clear */
        regs[reg] &= (u8)~val;
        if (stuck_int > 0)
            stuck_int--;
        else if (!fifo_n)
            int_low = false;
        return 0;
    }
    regs[reg] = val;
    return 0;
}

/* ---- fake board / soc / kernel ---------------------------------------------- */
int cz_ioe_gpio_dir(int pin, bool output)
{
    if (pin == CZ_IOE_KBD_RESET)
        rst_out = output;
    return 0;
}
int cz_ioe_gpio_write(int pin, bool v)
{
    if (pin == CZ_IOE_KBD_RESET) {
        rst_level = v;
        if (ioe_reset_n < 8)
            ioe_reset_log[ioe_reset_n++] = v;
    }
    return 0;
}
static cz_gpio_cb_t irq_cb;
static unsigned irq_pin, irq_edge, gpio_pull_set;
void cz_gpio_fsel(unsigned pin, unsigned fn) { (void)pin; (void)fn; }
void cz_gpio_pull(unsigned pin, unsigned pull) { if (pin == CZ_KBD_GPIO_INT) gpio_pull_set = pull; }
bool cz_gpio_read(unsigned pin) { return pin == CZ_KBD_GPIO_INT ? !int_low : true; }
int cz_gpio_irq(unsigned pin, unsigned edge, cz_gpio_cb_t cb, void *arg)
{
    (void)arg;
    irq_pin = pin;
    irq_edge = edge;
    irq_cb = cb;
    return 0;
}
static int timer_armed_ms = -1;
void cz_timer_start(cz_timer_t *t, u32 delay_ms, u32 period_ms, void (*fn)(cz_timer_t *, void *), void *arg)
{
    t->fn = fn;
    t->arg = arg;
    (void)period_ms;
    timer_armed_ms = (int)delay_ms;
}
void cz_timer_stop(cz_timer_t *t) { (void)t; timer_armed_ms = -1; }
void cz_sleep_ms(u32 ms) { (void)ms; }
u64 cz_time_ms(void) { static u64 t; return t += 7; }
void cz_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    printf("  [%s] ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

/* ---- fake keyboard glue -------------------------------------------------------- */
cz_kbd_stats_t kbd_stats;
static int notified, resets;
static struct { int r, c, p; } fed[64];
static int nfed;
void kbd_notify(void) { notified++; }
void kbd_feed_matrix(int row, int col, bool pressed)
{
    if (nfed < 64) {
        fed[nfed].r = row;
        fed[nfed].c = col;
        fed[nfed].p = pressed;
        nfed++;
    }
}
void kbd_feed_reset(void) { resets++; }

static void interrupt(void)
{
    if (int_low && irq_cb)
        irq_cb(irq_pin, NULL);
}

int main(void)
{
    /* probe */
    CHECK(tca8418_probe() == 0, "probe");
    CHECK(ioe_reset_n == 2 && ioe_reset_log[0] == 0 && ioe_reset_log[1] == 1, "reset pulse low->high");
    CHECK(regs[0x1D] == 0x1F && regs[0x1E] == 0xFF && regs[0x1F] == 0x03, "keypad rows 0-4 / cols 0-9");
    CHECK(regs[0x29] == 0 && regs[0x2A] == 0 && regs[0x2B] == 0, "debounce enabled");
    CHECK(regs[0x01] == 0x39, "CFG = INT_CFG|OVR_FLOW_M|OVR_FLOW_IEN|KE_IEN (0x%02x)", regs[0x01]);
    CHECK(irq_pin == CZ_KBD_GPIO_INT && irq_edge == CZ_EDGE_FALLING && gpio_pull_set == CZ_PULL_UP,
          "GPIO27 falling edge, pull-up");
    tca8418_service();                 /* boot-time pending check: nothing queued */
    CHECK(nfed == 0 && timer_armed_ms == -1, "idle after probe");

    /* nothing pending: service without an interrupt does no I2C */
    tca8418_service();

    /* key press + release */
    tca_push(2, 0, true);
    tca_push(2, 0, false);
    interrupt();
    CHECK(kbd_stats.irqs == 1 && notified >= 2, "irq -> notify");
    tca8418_service();
    CHECK(nfed == 2 && fed[0].r == 2 && fed[0].c == 0 && fed[0].p == 1 && fed[1].p == 0,
          "press/release decoded (nfed=%d)", nfed);
    CHECK(!int_low && regs[0x02] == 0, "INT_STAT cleared, INT released");
    CHECK(timer_armed_ms == -1, "no polling when idle");

    /* every matrix position decodes */
    nfed = 0;
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 10; c++) {
            tca_push(r, c, true);
            interrupt();
            tca8418_service();
            CHECK(nfed && fed[nfed - 1].r == r && fed[nfed - 1].c == c, "decode (%d,%d)", r, c);
        }
    CHECK(nfed == 50, "50 keys");

    /* FIFO overflow: newest 10 kept, keyboard state reset */
    nfed = 0;
    for (int i = 0; i < 12; i++)
        tca_push(1, i % 10, (i & 1) == 0);
    interrupt();
    tca8418_service();
    CHECK(nfed == 10 && resets == 1 && kbd_stats.overflows == 1, "overflow: %d events, %d resets", nfed, resets);

    /* INT stuck low after clearing -> short retries, then back off, then give up */
    nfed = 0;
    tca_push(0, 0, true);
    stuck_int = 1000;
    interrupt();
    tca8418_service();
    CHECK(timer_armed_ms == 20, "retry armed (%d)", timer_armed_ms);
    for (int i = 0; i < 12; i++) {
        /* the retry timer callback sets irq_pending: simulate it with an interrupt */
        timer_armed_ms = -1;
        interrupt();
        tca8418_service();
    }
    CHECK(timer_armed_ms == 500, "backed off to 500 ms (%d)", timer_armed_ms);
    for (int i = 0; i < 40; i++) {
        timer_armed_ms = -1;
        interrupt();
        tca8418_service();
    }
    CHECK(timer_armed_ms == -1, "gave up retrying");
    stuck_int = 0;
    tca_push(0, 1, true);
    interrupt();
    tca8418_service();
    CHECK(!int_low && timer_armed_ms == -1, "recovers on next interrupt");

    /* I2C failure during service -> error counted, retry scheduled */
    i2c_fail = true;
    tca_push(0, 2, true);
    interrupt();
    tca8418_service();
    CHECK(kbd_stats.i2c_errors > 0 && timer_armed_ms == 20, "i2c error -> retry");
    i2c_fail = false;
    interrupt();
    tca8418_service();
    CHECK(!int_low, "recovered after i2c error");

    /* an event that is queued without K_INT (cleared by configure) is still drained */
    nfed = 0;
    fifo[fifo_n++] = (u8)(0x80 | (3 * 10 + 4 + 1));
    regs[0x02] = 0;
    int_low = false;
    irq_cb(irq_pin, NULL);             /* e.g. the forced service after probe */
    tca8418_service();
    CHECK(nfed == 1 && fed[0].r == 3 && fed[0].c == 4 && fed[0].p == 1, "event without K_INT drained (nfed=%d)", nfed);

    /* reset wiring different from the DT: the probe still finds the chip */
    rst_wiring = RST_RELEASED_ONLY;
    rst_out = true;
    rst_level = true;
    CHECK(tca8418_probe() == 0 && !rst_out, "found with the reset line released");
    rst_wiring = RST_ACTIVE_HIGH;
    rst_out = true;
    rst_level = true;
    CHECK(tca8418_probe() == 0 && rst_out && !rst_level, "found with an active-high reset");
    rst_wiring = RST_ACTIVE_LOW;
    i2c_fail = true;
    rst_out = true;
    rst_level = true;
    CHECK(tca8418_probe() == -CZ_ENODEV && rst_out && rst_level, "absent: reset line back to released-high");
    i2c_fail = false;

    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "OK", checks, fails);
    return fails ? 1 : 0;
}
