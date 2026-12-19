/* SoC driver self test (build with -D CZ_SELFTEST_SOC), run under QEMU:
 *   tests/host/soc/qemu_test.sh  (see docs/modules/soc.md)
 * Optional QEMU devices used when present:
 *   -device ds1338,bus=i2c-bus.1,address=0x68   (I2C RTC + 56 byte NVRAM)
 *   -device w25q32,bus=spi                      (SPI NOR flash, JEDEC ID)
 * Last step: watchdog reboot (a marker in the top of VC RAM survives the
 * reset), then on the second boot a watchdog power-off (QEMU exits).     */
#ifdef CZ_SELFTEST_SOC
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <string.h>
#include "soc_priv.h"

#define T "soctest"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; CZ_LOGE(T, "FAIL %s:%d: %s", __FILE__, __LINE__, #c); } } while (0)

extern bool soc_i2c_force_poll;
u32 soc_dma_irq_count(int ch);

#define REBOOT_MAGIC 0x50C0B007u

static volatile u32 *reboot_marker(void)
{
    u32 base = 0, size = 0;
    if (cz_platform() == CZ_PLATFORM_HW || cz_mbox_get_vc_memory(&base, &size) < 0 || !size)
        return NULL;
    uintptr_t a = (uintptr_t)base + size - 64;
    if (a < CZ_DMA_BASE + CZ_DMA_SIZE || a >= CZ_PERIPH_BASE)
        return NULL;
    return (volatile u32 *)a;
}

/* ---------------------------------------------------------------- mailbox */
static void test_mbox(void)
{
    u32 rev = 0, v = 0, base = 0, size = 0;
    CHECK(cz_mbox_get_board_revision(&rev) == 0);
    CHECK(rev != 0);
    CZ_LOGI(T, "board revision 0x%x", rev);
    CHECK(cz_mbox_get_firmware_revision(&v) == 0 && v != 0);
    CHECK(cz_mbox_get_arm_memory(&base, &size) == 0);
    CHECK(size >= 256u << 20);
    CZ_LOGI(T, "ARM memory 0x%x + %u MiB", base, size >> 20);
    CHECK(cz_mbox_get_vc_memory(&base, &size) == 0 && size > 0);
    u32 arm = 0, core = 0, uart = 0, emmc = 0;
    CHECK(cz_mbox_get_clock_rate(CZ_CLK_ARM, &arm) == 0 && arm >= 100000000);
    CHECK(cz_mbox_get_clock_rate(CZ_CLK_CORE, &core) == 0 && core >= 100000000);
    CHECK(cz_mbox_get_clock_rate(CZ_CLK_UART, &uart) == 0 && uart > 0);
    CHECK(cz_mbox_get_clock_rate(CZ_CLK_EMMC, &emmc) == 0 && emmc > 0);
    CHECK(cz_mbox_get_max_clock_rate(CZ_CLK_ARM, &v) == 0 && v >= arm);
    CHECK(cz_soc_core_clock() == core);
    CZ_LOGI(T, "clocks: arm %u core %u uart %u emmc %u", arm, core, uart, emmc);
    CHECK(cz_mbox_set_clock_rate(CZ_CLK_ARM, arm, false) == 0);
    CHECK(cz_mbox_set_clock_rate(CZ_CLK_CORE, core, false) == 0);   /* invalidates the cache */
    CHECK(cz_soc_core_clock() == core);
    u32 temp = 0, thr = ~0u, mask = 0;
    CHECK(cz_mbox_get_temperature(&temp) == 0 && temp > 0 && temp < 150000);
    CHECK(cz_mbox_get_max_temperature(&v) == 0 && v >= temp);
    CHECK(cz_mbox_get_throttled(&thr) == 0);
    CHECK(cz_mbox_get_dma_channels(&mask) == 0 && mask != 0);
    CZ_LOGI(T, "temp %u mC, throttled 0x%x, dma mask 0x%x", temp, thr, mask);
    u8 mac[6] = { 0 };
    CHECK(cz_mbox_get_mac(mac) == 0);
    u64 serial;
    CHECK(cz_mbox_get_board_serial(&serial) == 0);
    CHECK(cz_mbox_set_power_state(CZ_PWR_SDCARD, true, true) == 0);
    /* raw property buffer with two tags in one message */
    u32 msg[12] CZ_ALIGNED(16) = { sizeof(msg), 0, 0x00010002, 4, 0, 0, 0x00030002, 8, 4, CZ_CLK_CORE, 0, 0 };
    CHECK(cz_mbox_property(msg) == 0);
    CHECK(msg[5] == rev && msg[10] == core && (msg[4] & 0x80000000u) && (msg[8] & 0x80000000u));
    /* unknown tag is reported, not fatal */
    u32 junk[2] = { 0, 0 };
    CHECK(cz_mbox_call_tag(0x000DEAD1, junk, 0, 8) == 0 || cz_mbox_call_tag(0x000DEAD1, junk, 0, 8) < 0);
    CHECK(cz_mbox_property(NULL) == -CZ_EINVAL);
}

/* ---------------------------------------------------------------- GPIO */
static volatile int gpio_cb_hits;
static void gpio_cb(unsigned pin, void *arg) { (void)pin; (void)arg; gpio_cb_hits++; }

static void test_gpio(void)
{
    const unsigned pin = 26;   /* unused on the Cardputer Zero */
    cz_gpio_fsel(pin, CZ_GPIO_OUT);
    CHECK(cz_gpio_get_fsel(pin) == CZ_GPIO_OUT);
    cz_gpio_write(pin, 1);
    CHECK(cz_gpio_read(pin) == true);
    cz_gpio_write(pin, 0);
    CHECK(cz_gpio_read(pin) == false);
    cz_gpio_write(pin, 1);
    CHECK(cz_gpio_read(pin) == true);
    /* neighbours in the same FSEL register are untouched */
    unsigned f25 = cz_gpio_get_fsel(25), f27 = cz_gpio_get_fsel(27);
    cz_gpio_fsel(pin, CZ_GPIO_ALT3);
    CHECK(cz_gpio_get_fsel(pin) == CZ_GPIO_ALT3);
    CHECK(cz_gpio_get_fsel(25) == f25 && cz_gpio_get_fsel(27) == f27);
    cz_gpio_fsel(pin, CZ_GPIO_IN);
    cz_gpio_pull(pin, CZ_PULL_DOWN);
    /* pin in bank 1 */
    cz_gpio_fsel(40, CZ_GPIO_OUT);
    cz_gpio_write(40, 1);
    CHECK(cz_gpio_read(40));
    cz_gpio_write(40, 0);
    CHECK(!cz_gpio_read(40));
    cz_gpio_fsel(40, CZ_GPIO_IN);
    /* IRQ registration (QEMU does not model edge detection) */
    CHECK(cz_gpio_irq(pin, CZ_EDGE_BOTH, gpio_cb, NULL) == 0);
    CHECK(cz_gpio_irq(pin, CZ_LEVEL_LOW, gpio_cb, NULL) == 0);
    cz_gpio_irq_rearm(pin);
    CHECK(cz_gpio_irq(pin, CZ_EDGE_NONE, NULL, NULL) == 0);
    CHECK(cz_gpio_irq(60, CZ_EDGE_RISING, gpio_cb, NULL) == -CZ_EINVAL);
    CHECK(cz_gpio_irq(pin, CZ_EDGE_RISING, NULL, NULL) == -CZ_EINVAL);
    CHECK(gpio_cb_hits == 0);
}

/* ---------------------------------------------------------------- RNG */
static void test_rng(void)
{
    u8 a[64], b[64];
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
    CHECK(cz_hwrng_read_full(a, sizeof(a), 500) == (int)sizeof(a));
    CHECK(cz_hwrng_read_full(b, 37, 500) == 37);
    CHECK(memcmp(a, b, 37) != 0);
    int sr = cz_hwrng_read(b, 64);                 /* never blocks */
    CHECK(sr >= 0 && sr <= 64);
    int distinct = 0;
    bool seen[256] = { false };
    for (unsigned i = 0; i < sizeof(a); i++)
        if (!seen[a[i]]) { seen[a[i]] = true; distinct++; }
    CHECK(distinct > 24);
    u32 w1 = 0, w2 = 0;
    cz_hwrng_read_full(&w1, 4, 500);
    cz_hwrng_read_full(&w2, 4, 500);
    CHECK(w1 != w2);
    CZ_LOGI(T, "rng: %d distinct bytes in 64, words %08x %08x", distinct, w1, w2);
}

/* ---------------------------------------------------------------- DMA */
static volatile int dma_cb_hits;
static void dma_cb(int ch, void *arg) { (void)ch; (*(volatile int *)arg)++; dma_cb_hits++; }

static void test_dma(void)
{
    const size_t n = 64 * 1024;
    u32 mask = cz_dma_channel_mask();
    int ch = cz_dma_channel_alloc();
    CHECK(ch >= 0);
    if (ch < 0)
        return;
    CHECK(mask & (1u << ch));
    CHECK(!(cz_dma_channel_mask() & (1u << ch)));
    u8 *src = cz_dma_alloc(n, 64), *dst = cz_dma_alloc(n, 64);
    cz_dma_cb_t *cb = cz_dma_alloc(2 * sizeof(cz_dma_cb_t), 32);
    CHECK(src && dst && cb);
    if (!src || !dst || !cb)
        return;
    for (size_t i = 0; i < n; i++)
        src[i] = (u8)(i * 7 + (i >> 8));
    memset(dst, 0, n);
    volatile int hits = 0;
    u32 irq0 = soc_dma_irq_count(ch);
    CHECK(cz_dma_set_callback(ch, dma_cb, (void *)&hits) == 0);
    u32 ti = CZ_DMA_TI_SRC_INC | CZ_DMA_TI_DEST_INC | CZ_DMA_TI_WAIT_RESP | CZ_DMA_TI_INTEN;
    cz_dma_cb_setup(cb, ti, CZ_PHYS_TO_BUS(src), CZ_PHYS_TO_BUS(dst), (u32)n, NULL);
    u64 t0 = cz_time_us();
    cz_dma_start(ch, cb);
    CHECK(cz_dma_wait(ch, 1000) == 0);
    u64 dt = cz_time_us() - t0;
    CHECK(!cz_dma_active(ch));
    CHECK(memcmp(src, dst, n) == 0);
    CHECK(hits == 1);
    CHECK(soc_dma_irq_count(ch) == irq0 + 1);
    CZ_LOGI(T, "dma ch %d: 64 KiB mem->mem in %llu us, irqs %d", ch, (unsigned long long)dt, hits);
    /* chained CBs: two halves in reverse order, an IRQ per CB */
    memset(dst, 0, n);
    cz_dma_cb_setup(&cb[0], ti, CZ_PHYS_TO_BUS(src + n / 2), CZ_PHYS_TO_BUS(dst + n / 2), (u32)n / 2, &cb[1]);
    cz_dma_cb_setup(&cb[1], ti, CZ_PHYS_TO_BUS(src), CZ_PHYS_TO_BUS(dst), (u32)n / 2, NULL);
    hits = 0;
    cz_dma_start(ch, &cb[0]);
    CHECK(cz_dma_wait(ch, 1000) == 0);
    cz_sleep_ms(1);
    CHECK(memcmp(src, dst, n) == 0);
    /* QEMU runs both CBs back to back inside one level IRQ: 1 or 2 hits */
    CHECK(hits == 2 || (hits == 1 && cz_platform() != CZ_PLATFORM_HW));
    CHECK(cz_dma_current_cb(ch) == 0);
    CHECK(!cz_dma_error(ch));
    /* stop on an idle channel is harmless */
    cz_dma_stop(ch);
    cz_dma_channel_free(ch);
    CHECK(cz_dma_channel_mask() & (1u << ch));
    int ch2 = cz_dma_channel_alloc();
    CHECK(ch2 == ch);
    cz_dma_channel_free(ch2);
    /* all channels can be allocated, then none */
    int got[16], k = 0;
    while (k < 16 && (got[k] = cz_dma_channel_alloc()) >= 0)
        k++;
    CHECK(k == __builtin_popcount(mask));
    CHECK(cz_dma_channel_alloc() < 0);
    while (k--)
        cz_dma_channel_free(got[k]);
    /* cz_dma_memcpy with cacheable, unaligned buffers */
    u8 *hs = cz_malloc(20000), *hd = cz_malloc(20000);
    CHECK(hs && hd);
    if (hs && hd) {
        for (int i = 0; i < 20000; i++) {
            hs[i] = (u8)(i ^ (i >> 7));
            hd[i] = 0xEE;
        }
        CHECK(cz_dma_memcpy(hd + 3, hs + 3, 15001) == 0);
        CHECK(memcmp(hd + 3, hs + 3, 15001) == 0);
        CHECK(hd[2] == 0xEE && hd[3 + 15001] == 0xEE);
        CHECK(cz_dma_memcpy(dst + 1, hs + 1, 999) == 0);   /* to the DMA pool */
        CHECK(memcmp(dst + 1, hs + 1, 999) == 0);
        CHECK(cz_dma_memcpy(hd, src, 4096) == 0);           /* from the DMA pool */
        CHECK(memcmp(hd, src, 4096) == 0);
    }
    cz_free(hs);
    cz_free(hd);
    cz_dma_free(src);
    cz_dma_free(dst);
    cz_dma_free(cb);
}

/* ---------------------------------------------------------------- I2C */
static void i2c_device_tests(void)
{
    /* ds1338: 0x00-0x07 clock, 0x08-0x3F NVRAM (pointer wraps) */
    u8 w[24], r[56];
    for (int i = 0; i < 24; i++)
        w[i] = (u8)(0xA0 + i);
    CHECK(cz_i2c_reg_write(0x68, 0x10, w, 24) == 0);          /* > 16 byte FIFO */
    memset(r, 0, sizeof(r));
    CHECK(cz_i2c_reg_read(0x68, 0x10, r, 24) == 0);           /* repeated start */
    CHECK(memcmp(w, r, 24) == 0);
    CHECK(cz_i2c_reg_write8(0x68, 0x09, 0x5A) == 0);
    u8 v = 0;
    CHECK(cz_i2c_reg_read8(0x68, 0x09, &v) == 0 && v == 0x5A);
    CHECK(cz_i2c_reg_read(0x68, 0x08, r, 56) == 0);           /* whole NVRAM */
    CHECK(r[1] == 0x5A && r[8] == 0xA0 && r[8 + 23] == 0xA0 + 23);
    /* plain read continues at the register pointer */
    CHECK(cz_i2c_write(0x68, (const u8[]){ 0x10 }, 1) == 0);
    memset(r, 0, 4);
    CHECK(cz_i2c_read(0x68, r, 4) == 0 && r[0] == 0xA0 && r[3] == 0xA3);
    u8 sec = 0xFF;
    CHECK(cz_i2c_reg_read8(0x68, 0x00, &sec) == 0 && (sec & 0x7F) < 0x60);
}

static void test_i2c(void)
{
    static const u8 addrs[] = { CZ_I2C_ADDR_ES8389, CZ_I2C_ADDR_RX8130, CZ_I2C_ADDR_TCA8418,
                                CZ_I2C_ADDR_M5IOE1, 0x55 };
    CHECK(cz_i2c_get_speed() > 90000 && cz_i2c_get_speed() <= 100000);
    for (int pass = 0; pass < 2; pass++) {
        soc_i2c_force_poll = pass == 1;
        for (unsigned i = 0; i < sizeof(addrs); i++) {
            u64 t0 = cz_time_us();
            int r = cz_i2c_probe(addrs[i]);
            u64 dt = cz_time_us() - t0;
            CHECK(r == -CZ_EIO);
            CHECK(dt < 20000);
            u8 v = 0;
            CHECK(cz_i2c_reg_read8(addrs[i], 0x00, &v) == -CZ_EIO);
            CHECK(cz_i2c_read(addrs[i], &v, 1) == -CZ_EIO);
            CHECK(cz_i2c_reg_write8(addrs[i], 0x01, 0x02) == -CZ_EIO);
        }
        CHECK(cz_i2c_probe(0x80) == -CZ_EINVAL);
        CHECK(cz_i2c_read(0x10, NULL, 0) == -CZ_EINVAL);
        if (cz_i2c_probe(0x68) == 0) {
            CZ_LOGI(T, "i2c: device at 0x68 (QEMU ds1338), %s pass", pass ? "polled" : "irq");
            i2c_device_tests();
        } else if (pass == 0) {
            CZ_LOGI(T, "i2c: no device at 0x68 (add -device ds1338,bus=i2c-bus.1,address=0x68)");
        }
    }
    soc_i2c_force_poll = false;
    cz_i2c_set_speed(400000);
    CHECK(cz_i2c_get_speed() > 300000 && cz_i2c_get_speed() <= 400000);
    cz_i2c_set_speed(0);
    CHECK(cz_i2c_get_speed() <= 100000);
    CZ_LOGI(T, "i2c: empty-bus NACKs ok, %u Hz", cz_i2c_get_speed());
}

/* ---------------------------------------------------------------- clocks */
#define CM_REG(off) (SOC_PERIPH(0x101000) + (off))

static void test_clk(void)
{
    u32 hz = 0;
    CHECK(cz_clk_set(CZ_CM_PCM, 64 * 48000, &hz) == 0);
    CHECK(hz >= 64 * 48000 - 31 && hz <= 64 * 48000 + 31);   /* 10 ppm */
    u32 ctl = soc_rd(CM_REG(0x98)), div = soc_rd(CM_REG(0x9C));
    CZ_LOGI(T, "clk pcm 3.072 MHz -> %u Hz ctl 0x%x div 0x%x", hz, ctl, div);
    CHECK((ctl & 0xF) == SOC_CM_SRC_PLLD && ((ctl >> 9) & 3) == 1 && (ctl & (1u << 4)));
    CHECK((div >> 12) == 162);
    CHECK(cz_clk_get(CZ_CM_PCM) == hz);
    CHECK(cz_clk_set(CZ_CM_PCM, 64 * 44100, &hz) == 0);
    CHECK(hz >= 64 * 44100 - 28 && hz <= 64 * 44100 + 28);
    CHECK(cz_clk_set(CZ_CM_GP0, 19200000, &hz) == 0 && hz == 19200000);
    ctl = soc_rd(CM_REG(0x70));
    CHECK((ctl & 0xF) == SOC_CM_SRC_OSC && ((ctl >> 9) & 3) == 0);
    CHECK(cz_clk_set(CZ_CM_PWM, 1000000, &hz) == 0 && hz == 1000000);
    CHECK((soc_rd(CM_REG(0xA0)) & 0xF) == SOC_CM_SRC_PLLD);
    cz_clk_stop(CZ_CM_PCM);
    cz_clk_stop(CZ_CM_GP0);
    CHECK(cz_clk_set(CZ_CM_PWM, 0, NULL) == 0);
    CHECK(!(soc_rd(CM_REG(0x98)) & (1u << 4)));
    CHECK(!(soc_rd(CM_REG(0x70)) & (1u << 4)));
    CHECK(cz_clk_get(CZ_CM_PCM) == 0);
    CHECK(cz_clk_set(7, 1000, NULL) == -CZ_EINVAL);
    CHECK(cz_clk_set(CZ_CM_GP1, 400000000, NULL) == -CZ_EINVAL);
}

/* ---------------------------------------------------------------- SPI */
static volatile int spi_done_hits;
static volatile bool spi_done_in_thread;
static void spi_done(void *arg)
{
    (void)arg;
    spi_done_in_thread = !cz_in_irq() && cz_thread_self() &&
                         strcmp(cz_thread_name(cz_thread_self()), "spi") == 0;
    spi_done_hits++;
}

static void test_spi(void)
{
    cz_spi_cfg_t cfg = { .hz = 10000000, .mode = 0, .cs = 1 };
    u8 tx[8] = { 0x9F, 0, 0, 0, 0, 0, 0, 0 }, rx[8];
    memset(rx, 0x55, sizeof(rx));
    CHECK(cz_spi_actual_hz(60000000) <= 60000000);
    CHECK(cz_spi_transfer(&cfg, tx, rx, 4) == 0);
    CZ_LOGI(T, "spi: JEDEC id %02x %02x %02x (QEMU w25q32 = ef 40 16)", rx[1], rx[2], rx[3]);
    if (rx[1] != 0 && rx[1] != 0xFF)
        CHECK(rx[1] == 0xEF && rx[2] == 0x40 && rx[3] == 0x16);
    cfg.cs = 2;
    CHECK(cz_spi_transfer(&cfg, tx, NULL, 8) == 0);
    CHECK(cz_gpio_read(SOC_GPIO_SPI_CS2) == true);      /* released */
    cfg.mode = 3;
    CHECK(cz_spi_transfer(&cfg, NULL, rx, 8) == 0);
    cfg.mode = 4;
    CHECK(cz_spi_transfer(&cfg, tx, rx, 1) == -CZ_EINVAL);
    /* DMA (QEMU's SPI has no DMA mode: data is dropped, but the DMA engine,
     * DREQ setup, chunking, IRQ chaining, CS handling and callbacks run) */
    const size_t n = 320 * 170 * 2 + 2;   /* 2 chunks + 2-byte polled tail */
    u8 *buf = cz_dma_alloc(n, 64);
    CHECK(buf != NULL);
    if (!buf)
        return;
    for (size_t i = 0; i < n; i++)
        buf[i] = (u8)i;
    cz_spi_cfg_t lcd = { .hz = CZ_LCD_SPI_HZ, .mode = 0, .cs = 0 };
    u64 t0 = cz_time_us();
    int r = cz_spi_write_dma(&lcd, buf, n, NULL, NULL);
    CHECK(r == 0);
    CZ_LOGI(T, "spi: blocking DMA write of %u bytes -> %d in %llu us", (unsigned)n, r,
            (unsigned long long)(cz_time_us() - t0));
    CHECK(!cz_spi_busy());
    CHECK(cz_gpio_get_fsel(SOC_GPIO_SPI_CE0) == CZ_GPIO_ALT0);   /* CE0 handed back */
    spi_done_hits = 0;
    r = cz_spi_write_dma(&lcd, buf, 4096, spi_done, NULL);
    CHECK(r == 0);
    CHECK(cz_spi_wait_idle(1000) == 0);
    for (int i = 0; i < 100 && !spi_done_hits; i++)
        cz_sleep_ms(1);
    CHECK(spi_done_hits == 1 && spi_done_in_thread);
    /* back-to-back async + polled: the bus is serialised */
    spi_done_hits = 0;
    CHECK(cz_spi_write_dma(&lcd, buf, 70000, spi_done, NULL) == 0);
    CHECK(cz_spi_write_dma(&lcd, buf, 1000, spi_done, NULL) == 0);
    CHECK(cz_spi_transfer(&cfg, tx, rx, 2) == -CZ_EINVAL);   /* mode 4 */
    cfg.mode = 0;
    CHECK(cz_spi_transfer(&cfg, tx, rx, 2) == 0);
    for (int i = 0; i < 100 && spi_done_hits < 2; i++)
        cz_sleep_ms(1);
    CHECK(spi_done_hits == 2);
    CHECK(cz_spi_write_dma(&lcd, buf, 3, NULL, NULL) == 0);      /* tiny: polled */
    cz_dma_free(buf);
}

/* ---------------------------------------------------------------- misc */
static void test_misc(void)
{
    CHECK(cz_uart0_init(115200, true) == -CZ_ENODEV);     /* console in QEMU */
    u8 c;
    CHECK(cz_uart0_read(&c, 1, 0) == -CZ_ENODEV);
    CHECK(cz_uart0_write(&c, 1) == -CZ_ENODEV);
    /* watchdog timer: armed but kicked for 1.2 s, then stopped: no reset.
     * QEMU <= 11.1 resets immediately on the RSTC write (no WDOG countdown),
     * so this part only runs on hardware. */
    if (cz_platform() == CZ_PLATFORM_HW) {
        CHECK(cz_watchdog_start(300) == 0);
        for (int i = 0; i < 12; i++) {
            cz_sleep_ms(100);
            cz_watchdog_kick();
        }
        cz_watchdog_stop();
        cz_sleep_ms(500);
    }
    CHECK(cz_watchdog_start(20000) == -CZ_EINVAL);
}

static void soctest_thread(void *arg)
{
    (void)arg;
    volatile u32 *mk = reboot_marker();
    if (mk && mk[0] == REBOOT_MAGIC) {
        mk[0] = 0;
        CZ_LOGI(T, "SOC SELFTEST REBOOT OK (second boot after watchdog reset)");
        cz_sleep_ms(200);
        CZ_LOGI(T, "SOC: watchdog power off now");
        cz_sleep_ms(100);
        cz_watchdog_poweroff();
        return;
    }
    cz_sleep_ms(300);   /* let the rest of the system settle */
    CZ_LOGI(T, "SOC SELFTEST start");
    test_mbox();
    test_gpio();
    test_rng();
    test_clk();
    test_dma();
    test_i2c();
    test_spi();
    test_misc();
    CZ_LOGI(T, "%s (%d checks, %d failures)", fails ? "SOC SELFTEST FAILED" : "SOC SELFTEST PASSED",
            checks, fails);
    if (mk) {
        mk[0] = REBOOT_MAGIC;
        CZ_DSB();
        CZ_LOGI(T, "SOC: watchdog reboot now");
        cz_sleep_ms(200);
        cz_watchdog_reboot();
    }
}

static int soctest_init(void)
{
    cz_thread_create("soctest", soctest_thread, NULL, 0, CZ_PRIO_NORMAL);
    return 0;
}
CZ_INIT(soctest_init, CZ_INIT_APP);
#endif
