/* TI TCA8418 keypad scan controller: the Cardputer Zero 5x10 key matrix.
 * Hardware only (CZ_PLATFORM_HW); written from the TCA8418 datasheet, with
 * the register setup cross-checked against M5Stack's Linux driver.
 *
 *   I2C1 @0x34 (100 kHz), INT -> GPIO27 (open drain, active low, SoC pull-up
 *   as in the v5 overlay), RESET <- m5ioe1 offset 2 (pinctrl "IO3", active low).
 *
 * Checked against the v5 overlay and tca8418_keypad_m5stack.c:
 *   KP_GPIO1..3 = 0x1F/0xFF/0x03 (ROW0-4, COL0-9), same as the vendor.
 *   Event key number K (1..80) = row*10 + col + 1 (datasheet Table 1); the
 *   vendor's MATRIX_SCAN_CODE(row, col) decode is the same, so (row, col)
 *   index the overlay's linux,keymap entries directly (kbd_core.c).
 *   CFG = INT_CFG|OVR_FLOW_M|OVR_FLOW_IEN|KE_IEN (0x39).  The vendor writes
 *   0x19 (no OVR_FLOW_M); per the datasheet's Overflow Errata the overflow
 *   interrupt only works with OVR_FLOW_M set, so we keep it.
 *   DEBOUNCE_DIS = 0 (row debounce on, the power-on default); the vendor sets
 *   the keypad bits (= debounce off) under an "Enable column debouncing"
 *   comment.  Column debounce is the fixed 25 ms scan either way.
 *
 * The chip scans the matrix and debounces on its own and only while a key is
 * down; each press/release becomes an entry in a 10-deep FIFO and pulls INT
 * low.  GPIO27 falling edge -> IRQ -> kbd thread -> tca8418_service() reads
 * KEY_EVENT_A until empty and clears INT_STAT.  No polling: an idle keyboard
 * costs no CPU wakeups.  With CFG.INT_CFG=1 the chip releases INT for 50 us
 * and asserts it again if events are still pending, so every new batch gives
 * a fresh falling edge.  Linux uses a low-level trigger instead; INT already
 * low at boot is covered by the forced first service after probe and by the
 * level check (+ back-off retry) at the end of every service. */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/services.h>
#include "kbd_core.h"
#include "input_priv.h"

#define TAG "tca8418"
#define ADDR CZ_I2C_ADDR_TCA8418

/* registers */
#define REG_CFG          0x01
#define REG_INT_STAT     0x02
#define REG_KEY_LCK_EC   0x03
#define REG_KEY_EVENT_A  0x04
#define REG_GPIO_INT_EN1 0x1A
#define REG_KP_GPIO1     0x1D   /* 1 = ROW0..7 in keypad mode */
#define REG_KP_GPIO2     0x1E   /* 1 = COL0..7 in keypad mode */
#define REG_KP_GPIO3     0x1F   /* 1 = COL8..9 in keypad mode */
#define REG_GPI_EM1      0x20
#define REG_DEBOUNCE_DIS1 0x29  /* 0 = debounce enabled */

/* CFG bits */
#define CFG_AI           0x80
#define CFG_GPI_E_CFG    0x40
#define CFG_OVR_FLOW_M   0x20   /* 1: on overflow the oldest event is dropped */
#define CFG_INT_CFG      0x10   /* 1: INT re-pulses while events remain */
#define CFG_OVR_FLOW_IEN 0x08
#define CFG_K_LCK_IEN    0x04
#define CFG_GPI_IEN      0x02
#define CFG_KE_IEN       0x01

/* INT_STAT bits (write 1 to clear) */
#define INT_CAD          0x10
#define INT_OVR_FLOW     0x08
#define INT_K_LCK        0x04
#define INT_GPI          0x02
#define INT_K            0x01
#define INT_ALL          0x1F

/* KEY_EVENT_x: bit 7 = pressed, 6:0 = key number; 1..80 = row*10 + col + 1 */
#define EV_PRESSED       0x80
#define EV_CODE          0x7F
#define FIFO_DEPTH       10

static volatile bool irq_pending;
static cz_timer_t retry_timer;
static int retries;
static u32 last_err_ms;

static void i2c_error(const char *what, int err)
{
    kbd_stats.i2c_errors++;
    u32 now = (u32)cz_time_ms();
    if (now - last_err_ms > 5000 || !last_err_ms) {      /* rate limited */
        last_err_ms = now ? now : 1;
        CZ_LOGW(TAG, "%s failed: %d", what, err);
    }
}

static int wr(u8 reg, u8 val)
{
    int r = cz_i2c_reg_write8(ADDR, reg, val);
    if (r < 0)
        i2c_error("write", r);
    return r;
}

static int rd(u8 reg, u8 *val)
{
    int r = cz_i2c_reg_read8(ADDR, reg, val);
    if (r < 0)
        i2c_error("read", r);
    return r;
}

static void tca_isr(unsigned pin, void *arg)
{
    (void)pin;
    (void)arg;
    irq_pending = true;
    kbd_stats.irqs++;
    kbd_notify();
}

static void retry_cb(cz_timer_t *t, void *arg)
{
    (void)t;
    (void)arg;
    irq_pending = true;
    kbd_notify();
}

/* Pop every queued key event. Returns <0 on I2C error. */
static int drain_fifo(void)
{
    for (int i = 0; i < FIFO_DEPTH + 2; i++) {
        u8 ev;
        int r = rd(REG_KEY_EVENT_A, &ev);
        if (r < 0)
            return r;
        if (!ev)
            return 0;                       /* FIFO empty */
        kbd_stats.hw_events++;
        unsigned code = ev & EV_CODE;
        if (code >= 1 && code <= 80) {
            unsigned row = (code - 1) / 10, col = (code - 1) % 10;
            if (row < KBD_ROWS && col < KBD_COLS)
                kbd_feed_matrix((int)row, (int)col, (ev & EV_PRESSED) != 0);
        }
        /* 97..114 would be GPI events: not enabled */
    }
    return 0;
}

void tca8418_service(void)
{
    if (!irq_pending)
        return;
    for (int pass = 0; pass < 4; pass++) {
        irq_pending = false;
        u8 st;
        if (rd(REG_INT_STAT, &st) < 0)
            break;
        bool overflow = (st & INT_OVR_FLOW) != 0;
        /* Drain even without K_INT: an event queued while configure() cleared
         * INT_STAT has no K_INT and would otherwise wait for the next key.
         * Costs one I2C read (0 = empty), only when an interrupt came in. */
        drain_fifo();
        if (st)
            wr(REG_INT_STAT, INT_ALL);
        if (overflow) {
            /* events were lost: never leave a key "held" (endless repeat) */
            kbd_stats.overflows++;
            CZ_LOGW(TAG, "event FIFO overflow");
            kbd_feed_reset();
        }
        if (cz_gpio_read(CZ_KBD_GPIO_INT)) {
            retries = 0;
            return;                         /* INT released: all done */
        }
    }
    /* INT still low (or I2C trouble): look again shortly.  This is a
     * back-stop for a stuck line, not a poll - it stops as soon as INT is
     * high, slows down and finally gives up (the next edge still works). */
    retries++;
    if (retries < 10) {
        cz_timer_start(&retry_timer, 20, 0, retry_cb, NULL);
    } else if (retries < 40) {
        cz_timer_start(&retry_timer, 500, 0, retry_cb, NULL);
    } else if (retries == 40) {
        CZ_LOGE(TAG, "INT stuck low, giving up until the next interrupt");
    }
}

static int configure(void)
{
    int err = 0;
    const u32 rows = (1u << KBD_ROWS) - 1, cols = (1u << KBD_COLS) - 1;

    err |= wr(REG_CFG, 0);                          /* interrupts off while configuring */
    err |= wr(REG_KP_GPIO1, (u8)rows);              /* ROW0-4 */
    err |= wr(REG_KP_GPIO2, (u8)cols);              /* COL0-7 */
    err |= wr(REG_KP_GPIO3, (u8)(cols >> 8));       /* COL8-9 */
    for (u8 i = 0; i < 3; i++) {
        err |= wr(REG_GPI_EM1 + i, 0);              /* no GPI events in the FIFO */
        err |= wr(REG_GPIO_INT_EN1 + i, 0);         /* no GPIO interrupts */
        err |= wr(REG_DEBOUNCE_DIS1 + i, 0);        /* debounce on for every pin */
    }
    if (err)
        return -CZ_EIO;
    /* throw away anything queued before we were ready */
    for (int i = 0; i < FIFO_DEPTH + 2; i++) {
        u8 ev;
        if (rd(REG_KEY_EVENT_A, &ev) < 0 || !ev)
            break;
    }
    err |= wr(REG_INT_STAT, INT_ALL);
    err |= wr(REG_CFG, CFG_INT_CFG | CFG_OVR_FLOW_M | CFG_OVR_FLOW_IEN | CFG_KE_IEN);
    return err ? -CZ_EIO : 0;
}

/* Is the chip answering?  (The vendor driver reads KEY_LCK_EC the same way.) */
static bool present(void)
{
    u8 v;
    return cz_i2c_reg_read8(ADDR, REG_KEY_LCK_EC, &v) == 0;
}

/* Reset through the IO expander and find the chip.
 *
 * The v5 overlay says `rest-gpios = <&m5ioe1 2 GPIO_ACTIVE_LOW>` (sic), but
 * M5Stack's Linux driver never reads that property: on Linux the line keeps
 * whatever state the expander MCU powers up with.  The TCA8418 RESET is
 * active low (datasheet: tW >= 120 us, tREC 120 us), so we pulse it low and
 * drive it high.  Should the chip then stay silent, the wiring differs from
 * the DT: try the line released (expander input = the Linux situation), then
 * driven low (inverted reset), and report what worked.  Returns 0 if found. */
static int reset_and_find(void)
{
    int ioe = cz_ioe_gpio_dir(CZ_IOE_KBD_RESET, true);
    if (ioe == 0) {
        cz_ioe_gpio_write(CZ_IOE_KBD_RESET, false);
        cz_sleep_ms(2);
        cz_ioe_gpio_write(CZ_IOE_KBD_RESET, true);
        cz_sleep_ms(5);
    } else {
        CZ_LOGW(TAG, "IO expander unavailable, no reset pulse");
    }
    if (present())
        return 0;
    if (ioe != 0)
        return -CZ_ENODEV;

    /* fallback 1: reset line released (expander pin as input, like Linux) */
    cz_ioe_gpio_dir(CZ_IOE_KBD_RESET, false);
    cz_sleep_ms(5);
    if (present()) {
        CZ_LOGW(TAG, "found only with the reset line released (IOE pin %d input)", CZ_IOE_KBD_RESET);
        return 0;
    }
    /* fallback 2: the reset is active high after all */
    cz_ioe_gpio_write(CZ_IOE_KBD_RESET, false);
    cz_ioe_gpio_dir(CZ_IOE_KBD_RESET, true);
    cz_sleep_ms(5);
    if (present()) {
        CZ_LOGW(TAG, "found with the reset line LOW: reset is not active low (IOE pin %d)",
                CZ_IOE_KBD_RESET);
        return 0;
    }
    cz_ioe_gpio_write(CZ_IOE_KBD_RESET, true);   /* back to the DT's idea */
    return -CZ_ENODEV;
}

int tca8418_probe(void)
{
    /* INT is open drain, active low, no external pull-up assumed: the v5
     * overlay asks for the SoC pull-up (brcm,pull = 2).  GPIO27's reset
     * default is a pull-DOWN, so set this first. */
    cz_gpio_fsel(CZ_KBD_GPIO_INT, CZ_GPIO_IN);
    cz_gpio_pull(CZ_KBD_GPIO_INT, CZ_PULL_UP);

    int r = reset_and_find();
    if (r < 0) {
        CZ_LOGE(TAG, "not found at 0x%02x", ADDR);
        return -CZ_ENODEV;
    }
    r = configure();
    if (r < 0) {
        CZ_LOGE(TAG, "configuration failed");
        return r;
    }

    r = cz_gpio_irq(CZ_KBD_GPIO_INT, CZ_EDGE_FALLING, tca_isr, NULL);
    if (r < 0) {
        CZ_LOGE(TAG, "GPIO%d interrupt: %d", CZ_KBD_GPIO_INT, r);
        return r;
    }
    /* catch an edge that happened before the handler was installed */
    irq_pending = true;
    kbd_notify();
    CZ_LOGI(TAG, "%dx%d keypad, INT on GPIO%d", KBD_ROWS, KBD_COLS, CZ_KBD_GPIO_INT);
    return 0;
}
