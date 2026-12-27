/* Infrared on the Cardputer Zero (CZ_PLATFORM_HW).
 *
 * TX: GPIO12 = PWM0 channel 1 (ALT0), high = LED on (N-MOSFET, 100k pull-down).
 * The PWM runs as a serializer: one FIFO word is one period of the carrier, 32
 * bits long, ones for its on-time.  DMA paced by the PWM's DREQ feeds it, one
 * control block per mark or space, from a run of equal words.  So the whole
 * signal is timed by the PWM clock and the CPU sleeps meanwhile.  The clock
 * runs only while sending.
 * The runs are real memory: a control block that reads one word again and
 * again (no SRC_INC) sent garbage after the first word on the device.
 * RX: GPIO13, the output of the receiver module (low = carrier seen; R99, the
 * pull-up, is not fitted), interrupt on both edges while the receiver is open.
 * BCM2835 ARM peripherals, chapter 9 (PWM). */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/mmio.h>
#include <cz/soc.h>
#include "ir_priv.h"

#define PIN_TX 12
#define PIN_RX 13

#define PWM_OFF  0x20C000u
#define PWM(r)   (CZ_PERIPH_BASE + PWM_OFF + (r))
#define PWM_CTL  PWM(0x00)
#define PWM_STA  PWM(0x04)
#define PWM_DMAC PWM(0x08)
#define PWM_RNG1 PWM(0x10)
#define PWM_FIF1 0x18u
#define CTL_PWEN1 (1u << 0)
#define CTL_MODE1 (1u << 1)        /* serializer */
#define CTL_USEF1 (1u << 5)
#define CTL_CLRF1 (1u << 6)
#define STA_ERRS  ((1u << 2) | (1u << 3) | (1u << 4) | (1u << 8))   /* W1C: WERR RERR GAPO1 BERR */
#define DMAC_ON   ((1u << 31) | (7u << 8) | 7u)                      /* ENAB, PANIC, DREQ thresholds */

#define CM_PWMCTL (CZ_PERIPH_BASE + 0x1010A0u)
#define CM_BUSY   (1u << 7)

#define BITS      32               /* per carrier period */
#define FIFO_WORDS 16
#define RUN       1024             /* words in a run = periods per control block at most */
#define MAX_SEGS  (CZ_IR_MAX_RAW + 1536)     /* 3 s of spaces at 500 kHz */

static cz_sem_t tx_done;
static ir_seg_t segs[MAX_SEGS];    /* one sender at a time: ir.c's tx_lock */

static void on_dma(int ch, void *arg)
{
    (void)ch; (void)arg;
    cz_sem_post(&tx_done);
}

static int bcm_tx(const u32 *d, int n, u32 hz, int duty)
{
    if (hz < 10000 || hz > 500000)
        return -CZ_EINVAL;
    int ns = ir_plan(d, n, hz, RUN, segs, MAX_SEGS);
    if (ns < 0)
        return ns;
    /* control blocks (the last one: zeros that push the signal out of the
     * FIFO), then the two runs */
    size_t cbs = (size_t)(ns + 1) * sizeof(cz_dma_cb_t);
    cz_dma_cb_t *cb = cz_dma_alloc(cbs + 2 * RUN * 4, 32);
    if (!cb)
        return -CZ_ENOMEM;
    int ch = cz_dma_channel_alloc();
    if (ch < 0) {
        cz_dma_free(cb);
        return ch;
    }
    u32 *space = (u32 *)((u8 *)cb + cbs), *mark = space + RUN;
    int on = CZ_CLAMP((duty * BITS + 50) / 100, 1, BITS - 1);
    for (int i = 0; i < RUN; i++) {
        space[i] = 0;
        mark[i] = ~0u << (BITS - on);          /* the first bit out is the highest */
    }
    const u32 ti = CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_DREQ | CZ_DMA_TI_PERMAP(CZ_DREQ_PWM) | CZ_DMA_TI_WAIT_RESP;
    u64 periods = 0;
    for (int i = 0; i < ns; i++) {
        cz_dma_cb_setup(&cb[i], ti, CZ_PHYS_TO_BUS(segs[i].mark ? mark : space), CZ_PERIPH_BUS(PWM_OFF + PWM_FIF1),
                        segs[i].periods * 4, &cb[i + 1]);
        periods += segs[i].periods;
    }
    cz_dma_cb_setup(&cb[ns], ti | CZ_DMA_TI_INTEN, CZ_PHYS_TO_BUS(space), CZ_PERIPH_BUS(PWM_OFF + PWM_FIF1),
                    2 * FIFO_WORDS * 4, NULL);

    int r = cz_clk_set(CZ_CM_PWM, hz * BITS, NULL);
    /* without its clock the PWM does not answer (QEMU has neither) */
    bool clocked = r == 0 && (mmio_read32(CM_PWMCTL) & CM_BUSY);
    if (r == 0 && !clocked)
        r = -CZ_EIO;
    if (r == 0) {
        cz_sem_init(&tx_done, 0);
        cz_dma_set_callback(ch, on_dma, NULL);
        mmio_write32(PWM_CTL, CTL_CLRF1);
        cz_delay_us(10);                       /* the registers live in the PWM clock domain */
        mmio_write32(PWM_STA, STA_ERRS);
        mmio_write32(PWM_RNG1, BITS);
        cz_delay_us(10);
        mmio_write32(PWM_DMAC, DMAC_ON);
        mmio_write32(PWM_CTL, CTL_MODE1 | CTL_USEF1 | CTL_PWEN1);
        cz_delay_us(10);
        cz_gpio_fsel(PIN_TX, CZ_GPIO_ALT0);
        cz_dma_start(ch, cb);
        r = cz_sem_wait(&tx_done, (int)(periods * 1000 / hz) + 200);
        if (r == 0 && cz_dma_error(ch))
            r = -CZ_EIO;
    }
    /* LED off first, whatever happened */
    cz_gpio_write(PIN_TX, false);
    cz_gpio_fsel(PIN_TX, CZ_GPIO_OUT);
    cz_dma_channel_free(ch);                   /* stops it */
    if (clocked) {
        mmio_write32(PWM_CTL, 0);
        mmio_write32(PWM_DMAC, 0);
    }
    cz_clk_stop(CZ_CM_PWM);
    cz_dma_free(cb);
    return r;
}

static void rx_irq(unsigned pin, void *arg)
{
    (void)arg;
    ir_rx_edge(!cz_gpio_read(pin), cz_time_us());
}

static int bcm_rx_start(void) { return cz_gpio_irq(PIN_RX, CZ_EDGE_BOTH, rx_irq, NULL); }
static void bcm_rx_stop(void) { cz_gpio_irq(PIN_RX, CZ_EDGE_NONE, NULL, NULL); }

static const cz_ir_backend_t bcm_backend = {
    .name = "pwm", .rx_start = bcm_rx_start, .rx_stop = bcm_rx_stop, .tx = bcm_tx,
};

static int bcm_ir_init(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return 0;
    cz_gpio_write(PIN_TX, false);
    cz_gpio_fsel(PIN_TX, CZ_GPIO_OUT);
    cz_gpio_fsel(PIN_RX, CZ_GPIO_IN);
    cz_gpio_pull(PIN_RX, CZ_PULL_UP);
    cz_ir_register_backend(&bcm_backend);
    CZ_LOGI(IR_TAG, "transmitter GPIO%d, receiver GPIO%d", PIN_TX, PIN_RX);
    return 0;
}
CZ_INIT(bcm_ir_init, CZ_INIT_DRIVER);
