/* Sony IMX219 image sensor (Raspberry Pi Camera Module 2 class) on the CSI1
 * connector: I2C0 (BSC0, GPIO44/45) address 0x10, power / XCLR through
 * CAM_GPIO = GPIO40 (active high).  Hardware only; register settings from
 * the Linux imx219 driver (tools/cache/ref/rpi-linux/imx219.c, read only).
 *
 * Mode: centre crop 2560 x 1920 of the 3280 x 2464 array, 2 x 2 analogue
 * binning -> 1280 x 960 RAW8 RGGB on 2 lanes.  Line time (register units)
 * = 3448 pixel clocks; the pixel clock is the module's clock x 7.6.  Frame
 * length (VTS) sets the frame rate, exposure is in the same lines.
 *
 * Clock: the module has its own oscillator (the connector's clock pin is not
 * wired).  On the Cardputer Zero it is 20 MHz, not the usual 24 MHz
 * (measured with the sensor's frame counter, HW_BRINGUP run 25);
 * camera.clock_khz overrides it.  EXCK_FREQ stays at 24 MHz on purpose:
 * PREPLLCK_VT/OP_DIV = 3 means "auto", and the sensor picks the PLL
 * pre-divider from EXCK_FREQ.  At 24 it divides by 3, which keeps the PLL at
 * or below the Linux driver's 24 MHz operating point; writing 20 makes it
 * divide by 2 and runs the PLL 1.5x faster (measured: 1.5x the frame rate).
 *
 * The camera is probed once at boot (powered for ~20 ms) and is otherwise
 * powered only while open: GPIO40 low, I2C0 pins released, CSI1 power domain
 * off.  GPIO40 switches the module's supplies and XCLR together.  Powered
 * up again 0.7-1.0 ms after a power-off, the sensor does not answer on I2C
 * until the next power cycle; shorter (< 0.6 ms) and longer (1.1-50 ms) off
 * times were fine (HW_BRINGUP run 27).  power() keeps it off for at least
 * OFF_MIN_US. */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/services.h>
#include "cam_priv.h"
#include "unicam.h"

#define ADDR            CZ_I2C_ADDR_IMX219
#define BUS             CZ_I2C_BUS_CAM
#define CHIP_ID         0x0219

#define RAW_W           1280
#define RAW_H           960
#define CLOCK_KHZ_DEF   20000u        /* measured: see the top */
#define VTS_MIN         496u          /* (960 + 32) / 2 */
#define EXP_MARGIN      4u
#define AGAIN_MAX       232u          /* 256 / (256 - 232) = 10.67x */
#define DGAIN_MAX       0x0FFFu       /* 16x */
#define OFF_MIN_US      10000u        /* shortest power-off (see the top) */

typedef struct { u16 reg; u16 val; u8 wide; } reg_t;
#define R8(r, v)  { (r), (v), 0 }
#define R16(r, v) { (r), (v), 1 }

static const reg_t common_regs[] = {
    R8(0x0100, 0x00),                 /* standby */
    /* access to 0x3000-0x5fff */
    R8(0x30eb, 0x05), R8(0x30eb, 0x0c), R8(0x300a, 0xff), R8(0x300b, 0xff), R8(0x30eb, 0x05), R8(0x30eb, 0x09),
    /* undocumented, as in every IMX219 driver */
    R8(0x455e, 0x00), R8(0x471e, 0x4b), R8(0x4767, 0x0f), R8(0x4750, 0x14), R8(0x4540, 0x00), R8(0x47b4, 0x14),
    R8(0x4713, 0x30), R8(0x478b, 0x10), R8(0x478f, 0x10), R8(0x4793, 0x10), R8(0x4797, 0x0e), R8(0x479b, 0x0e),
    R16(0x0162, 3448),                /* LINE_LENGTH_A */
    R8(0x0170, 1), R8(0x0171, 1),     /* X / Y odd increment */
    R8(0x0128, 0),                    /* D-PHY timing: auto */
    R16(0x012a, 24 * 256),            /* EXCK_FREQ: selects pre-divider 3, see the top */
    /* 2-lane PLL: VT clock / 3 * 57, pixel clock VT / 5 * 2, OP clock / 3 * 114 */
    R8(0x0301, 5), R8(0x0303, 1), R8(0x0304, 3), R8(0x0305, 3), R16(0x0306, 57), R8(0x030b, 1), R16(0x030c, 114),
    R8(0x0114, 0x01),                 /* 2-lane CSI */
    /* mode: crop 2560 x 1920 at (360, 272), analogue binning, 1280 x 960 */
    R16(0x0164, 360), R16(0x0166, 360 + 2560 - 1), R16(0x0168, 272), R16(0x016a, 272 + 1920 - 1),
    R8(0x0174, 0x03), R8(0x0175, 0x03),
    R16(0x016c, RAW_W), R16(0x016e, RAW_H), R16(0x0624, RAW_W), R16(0x0626, RAW_H),
    R16(0x018c, 0x0808),              /* RAW8 */
    R8(0x0309, 8),                    /* OPPXCK_DIV = bpp */
    R8(0x0172, 0x00),                 /* no sensor flip: Bayer order stays RGGB */
};

static u32 vts = 1763;
static u32 line_ns = 22684;           /* 3448 / (20 MHz x 7.6) */
static bool powered;
static bool was_on;                   /* powered at least once: off_at is valid */
static u64 off_at;                    /* cz_time_us() of the last power-off */

static int wreg(u16 reg, u16 val, bool wide)
{
    u8 b[4] = { (u8)(reg >> 8), (u8)reg, 0, 0 };
    size_t n = 3;
    if (wide) {
        b[2] = (u8)(val >> 8);
        b[3] = (u8)val;
        n = 4;
    } else {
        b[2] = (u8)val;
    }
    return cz_i2c_bus_write(BUS, ADDR, b, n);
}

static int rreg16(u16 reg, u16 *val)
{
    u8 a[2] = { (u8)(reg >> 8), (u8)reg }, d[2];
    int r = cz_i2c_bus_write_read(BUS, ADDR, a, 2, d, 2);
    if (r == 0)
        *val = (u16)(d[0] << 8 | d[1]);
    return r;
}

static void power(bool on)
{
    if (on) {
        u64 off = cz_time_us() - off_at;
        if (was_on && off < OFF_MIN_US)
            cz_sleep_us(OFF_MIN_US - off);   /* closed and opened again at once */
        cz_gpio_fsel(CZ_GPIO_CAM_EN, CZ_GPIO_OUT);
        cz_gpio_write(CZ_GPIO_CAM_EN, true);
        cz_sleep_ms(10);              /* XCLR -> I2C: >= 6.2 ms (t4 + t5) */
    } else {
        cz_gpio_write(CZ_GPIO_CAM_EN, false);
        cz_gpio_fsel(CZ_GPIO_CAM_EN, CZ_GPIO_OUT);
        cz_i2c_bus_release(BUS);
        off_at = cz_time_us();
        was_on = true;
    }
    powered = on;
}

static int read_id(u16 *id)
{
    int r = -CZ_EIO;
    for (int i = 0; i < 2 && r < 0; i++)
        r = rreg16(0x0000, id);
    return r;
}

/* ---- backend --------------------------------------------------------------- */
static u32 frame_time_us(void)
{
    return (u32)(((u64)vts * line_ns) / 1000u) - EXP_MARGIN * line_ns / 1000u;
}

static void set_exposure(u32 exp_us, u32 gain_x256, u32 *eo, u32 *go)
{
    u32 lines = (u32)(((u64)exp_us * 1000u + line_ns / 2) / line_ns);
    lines = CZ_CLAMP(lines, 1u, vts - EXP_MARGIN);
    if (gain_x256 < 256)
        gain_x256 = 256;
    /* analogue first: gain = 256 / (256 - code) */
    u32 code = 256u - (65536u + gain_x256 / 2) / gain_x256;   /* gain >= 1x: code >= 0 */
    if (code > AGAIN_MAX)
        code = AGAIN_MAX;
    u32 again = 65536u / (256u - code);                    /* x256 */
    u32 dgain = (u32)(((u64)gain_x256 * 256u + again / 2) / again);   /* x256 */
    dgain = CZ_CLAMP(dgain, 256u, DGAIN_MAX);
    if (powered) {
        wreg(0x015a, (u16)lines, true);
        wreg(0x0157, (u16)code, false);
        wreg(0x0158, (u16)dgain, true);
    }
    *eo = (u32)(((u64)lines * line_ns) / 1000u);
    *go = (u32)(((u64)again * dgain) / 256u);
}

static int imx_start(int fps)
{
    power(true);
    u16 id = 0;
    int r = read_id(&id);
    if (r == 0 && id != CHIP_ID)
        r = -CZ_ENODEV;
    if (r < 0) {
        CZ_LOGE(CAM_TAG, "imx219 not answering (%d, id 0x%04x)", r, id);
        power(false);
        return r;
    }
    /* line time from the module's clock (pre-divider 3, see the top) */
    u32 clk_khz = (u32)CZ_CLAMP(cz_setting_get_int("camera.clock_khz", CLOCK_KHZ_DEF), 6000, 27000);
    line_ns = (u32)(3448ull * 15000000u / ((u64)clk_khz * 114u));
    vts = 1000000000u / ((u32)CZ_CLAMP(fps, 1, 30) * line_ns);
    if (vts < VTS_MIN)
        vts = VTS_MIN;
    for (size_t i = 0; i < CZ_ARRAY_SIZE(common_regs) && r == 0; i++)
        r = wreg(common_regs[i].reg, common_regs[i].val, common_regs[i].wide);
    if (r == 0)
        r = wreg(0x0160, (u16)vts, true);
    int tp = cz_setting_get_int("camera.test_pattern", 0);   /* 2 = colour bars */
    if (r == 0)
        r = wreg(0x0600, (u16)CZ_CLAMP(tp, 0, 4), true);
    if (r < 0) {
        CZ_LOGE(CAM_TAG, "imx219 setup failed (%d)", r);
        power(false);
        return r;
    }
    unicam_cfg_t uc = { .width = RAW_W, .height = RAW_H, .stride = RAW_W, .data_type = 0x2A,
                        .lanes = CZ_CAM_CSI_LANES };
    if ((r = unicam_start(&uc)) < 0) {
        power(false);
        return r;
    }
    if ((r = wreg(0x0100, 0x01, false)) < 0) {   /* streaming */
        unicam_stop();
        power(false);
        return r;
    }
    return 0;
}

static void imx_stop(void)
{
    wreg(0x0100, 0x00, false);
    unicam_stop();
    power(false);
}

static cam_backend_t imx_backend = {
    .name = "imx219", .raw_w = RAW_W, .raw_h = RAW_H, .bayer = ISP_RGGB, .black = 16,
    .wb_r_x256 = 410, .wb_b_x256 = 384,              /* ~daylight for the IMX219 */
    .gain_max_x256 = 16 * 256,
    .start = imx_start, .stop = imx_stop, .get = unicam_get, .put = unicam_put,
    .set_exposure = set_exposure, .frame_time_us = frame_time_us, .stats = unicam_stats,
};

/* After the settings are loaded (camera.probe=0 skips it). */
static int imx219_probe(void)
{
    if (cz_platform() != CZ_PLATFORM_HW || !cz_setting_get_int("camera.probe", 1))
        return 0;
    power(true);
    u16 id = 0;
    int r = read_id(&id);
    power(false);
    if (r < 0 || id != CHIP_ID) {
        CZ_LOGI(CAM_TAG, "no camera on I2C0 0x%02x (%s): a Cardputer Zero Lite?", ADDR,
                r < 0 ? "no answer" : "unknown chip id");
        return 0;
    }
    CZ_LOGI(CAM_TAG, "imx219 found (I2C0 0x%02x, CSI1)", ADDR);
    cam_register_backend(&imx_backend);
    return 0;
}
CZ_INIT(imx219_probe, CZ_INIT_SERVICE);
