/* M5Stack "m5ioe1" IO expander (I2C1 @0x4F): 14 GPIOs + 4 PWM channels.
 *
 * Register map and sequences follow M5Stack's Linux driver
 * (tools/cache/ref/m5stack-linux-dtoverlays/modules/m5ioe1-1.0/m5ioe1.c):
 *   0x03/0x04 GPIO_M  direction (1 = output)   0x05/0x06 GPIO_O output latch
 *   0x07/0x08 GPIO_I  input level              0x09/0x0A PU, 0x0B/0x0C PD
 *   0x13/0x14 DRV     1 = open drain           0x1B..0x22 PWM1..4 L/H
 *   PWMn_H: bit7 enable, bit6 polarity, bits3..0 = duty[11:8] (12-bit duty)
 *   0x25/0x26 PWM_FREQ (Hz, shared by all channels)
 *   0x02 REV (0x5A -> write 1 to READY 0xB0), 0xB8 HW_VERSION, 0xBA VERSION
 *   0xBD/0xBE/0xBF Caps/Fn/Sym keyboard LED mode (0 off, 1 blink, 2 fast, 3 on),
 *   from the v5 overlay "*-led-mode" + tca8418_keypad_m5stack.c (the vendor
 *   keyboard driver uses only these registers, never the LED GPIOs).
 * Bank L = pins 0..7, bank H = pins 8..13.  Pin numbers are the 0-based
 * offsets of the Linux DT (`<&m5ioe1 N flags>`); the vendor pinctrl names are
 * offset + 1 ("IO1".."IO14"), e.g. the keyboard reset <&m5ioe1 2 1> is "IO3".
 * Every access is a single byte register write/read (like the Linux regmap),
 * retried up to 5 times since the MCU may NAK while it wakes up.  Shadow
 * copies of the direction/output/PWM registers avoid read-modify-write bus
 * traffic.
 *
 * Pacing: the expander is a small MCU (PY32, the "py32io16" of older DTs).
 * M5Stack's bare-metal splash (Circle app cardputerzero-splash, py32io16.cpp,
 * run on the real board) waits 1 ms after every register write ("needs
 * processing time"); Linux gets natural gaps between transfers.  We keep at
 * least IOE_WRITE_GAP_US between a write and the next transfer (sleeping, not
 * spinning).  Writes are rare (init, backlight, LED modes) so this is cheap.
 *
 * On non-hardware platforms the same code runs against the shadow registers
 * only (no I2C), so callers behave identically in the emulator. */
#include "board_priv.h"
#include <cz/services.h>
#include <cz/board_ioe.h>
#include <string.h>

#define IOE_ADDR       CZ_I2C_ADDR_M5IOE1
#define R_REV          0x02
#define R_GPIO_M_L     0x03
#define R_GPIO_O_L     0x05
#define R_GPIO_I_L     0x07
#define R_GPIO_PU_L    0x09
#define R_GPIO_PD_L    0x0B
#define R_GPIO_DRV_L   0x13
#define R_PWM1_L       0x1B
#define R_PWM_FREQ_L   0x25
#define R_PWM_FREQ_H   0x26
#define R_READY        0xB0
#define R_HW_VERSION   0xB8
#define R_VERSION      0xBA
#define R_LED_MODE     0xBD           /* + CZ_IOE_KLED_* */
#define PWM_EN         0x80
#define PWM_DUTY_HMASK 0x0F
#define REV_NEEDS_READY 0x5A
#ifndef IOE_WRITE_GAP_US
#define IOE_WRITE_GAP_US 1000          /* see "Pacing" above */
#endif

static struct {
    cz_mutex_t lock;
    bool ready, hw;
    u16  dir, out, pu, pd, od;
    u16  duty[CZ_IOE_NPWM];
    u8   pwm_on;
    u32  pwm_hz;
    u8   rev, hwver, fwver;
    u8   led_mode[CZ_IOE_NKLEDS];
    u32  errors;
    u64  last_wr_us;                   /* end of the last register write */
} ioe = { .lock = CZ_MUTEX_INIT(ioe.lock) };

/* Give the MCU time to process the previous write before the next transfer. */
static void pace(void)
{
    if (!ioe.last_wr_us)
        return;
    u64 dt = cz_time_us() - ioe.last_wr_us;
    if (dt < IOE_WRITE_GAP_US)
        cz_sleep_us(IOE_WRITE_GAP_US - dt);
}

static int wr(u8 reg, u8 v)
{
    if (!ioe.hw)
        return 0;
    pace();
    int r = board_i2c_wr8(IOE_ADDR, reg, v);
    ioe.last_wr_us = cz_time_us();
    if (r)
        ioe.errors++;
    return r;
}

static int rd(u8 reg, u8 *v)
{
    if (!ioe.hw)
        return -CZ_ENODEV;
    pace();
    int r = board_i2c_rd(IOE_ADDR, reg, v, 1);
    if (r)
        ioe.errors++;
    return r;
}

/* Write the bank (L/H register) that contains pin. */
static int wr_bank(u8 reg_l, u16 val, int pin)
{
    return pin < 8 ? wr(reg_l, val & 0xFF) : wr(reg_l + 1, val >> 8);
}

static int wr16(u8 reg_l, u16 val)
{
    int r = wr(reg_l, val & 0xFF);
    return r ? r : wr(reg_l + 1, val >> 8);
}

static int rd16(u8 reg_l, u16 *val)
{
    u8 lo, hi;
    int r = rd(reg_l, &lo);
    if (!r)
        r = rd(reg_l + 1, &hi);
    if (!r)
        *val = lo | (u16)hi << 8;
    return r;
}

static bool pin_ok(int pin) { return pin >= 0 && pin < CZ_IOE_NPINS; }

/* Optional on builds without the LCD backend. */
extern int cz_st7789_recover(void) __attribute__((weak));

/* Update one bit of a shadowed bank register pair. */
static int update_bit(u8 reg_l, u16 *shadow, int pin, bool set)
{
    if (!pin_ok(pin))
        return -CZ_EINVAL;
    if (!ioe.ready)
        return -CZ_ENODEV;
    cz_mutex_lock(&ioe.lock);
    u16 bit = (u16)(1u << pin);
    u16 nv = set ? (*shadow | bit) : (*shadow & ~bit);
    int r = 0;
    bool rising_ext = shadow == &ioe.out && pin == CZ_IOE_EXT_5V_OUT && set && nv != *shadow;
    if (nv != *shadow) {
        r = wr_bank(reg_l, nv, pin);
        if (!r)
            *shadow = nv;
    }
    cz_mutex_unlock(&ioe.lock);
    /* EXT inrush can disturb the panel. Recovery uses this same IOE for
     * backlight PWM, so it must run after releasing the expander lock. */
    if (!r && rising_ext && cz_st7789_recover)
        (void)cz_st7789_recover();
    return r;
}

int cz_ioe_gpio_dir(int pin, bool output) { return update_bit(R_GPIO_M_L, &ioe.dir, pin, output); }
int cz_ioe_gpio_write(int pin, bool v) { return update_bit(R_GPIO_O_L, &ioe.out, pin, v); }
int cz_ioe_gpio_open_drain(int pin, bool od) { return update_bit(R_GPIO_DRV_L, &ioe.od, pin, od); }

int cz_ioe_gpio_pull(int pin, int pull)
{
    int r = update_bit(R_GPIO_PU_L, &ioe.pu, pin, pull == CZ_IOE_PULL_UP);
    if (!r)
        r = update_bit(R_GPIO_PD_L, &ioe.pd, pin, pull == CZ_IOE_PULL_DOWN);
    return r;
}

int cz_ioe_gpio_read(int pin, bool *v)
{
    if (!pin_ok(pin) || !v)
        return -CZ_EINVAL;
    if (!ioe.ready)
        return -CZ_ENODEV;
    u16 bit = (u16)(1u << pin);
    if (!ioe.hw) {
        /* shadow model: outputs read back their latch, inputs their pull */
        *v = (ioe.dir & bit) ? (ioe.out & bit) != 0 : (ioe.pu & bit) != 0;
        return 0;
    }
    cz_mutex_lock(&ioe.lock);
    u8 val;
    int r = rd(pin < 8 ? R_GPIO_I_L : R_GPIO_I_L + 1, &val);
    cz_mutex_unlock(&ioe.lock);
    if (!r)
        *v = (val >> (pin & 7)) & 1;
    return r;
}

int cz_ioe_pwm_set_freq(u32 hz)
{
    if (!ioe.ready)
        return -CZ_ENODEV;
    if (hz == 0 || hz > 0xFFFF)
        return -CZ_EINVAL;
    cz_mutex_lock(&ioe.lock);
    int r = 0;
    if (hz != ioe.pwm_hz) {
        r = wr(R_PWM_FREQ_L, hz & 0xFF);
        if (!r)
            r = wr(R_PWM_FREQ_H, (hz >> 8) & 0xFF);
        if (!r)
            ioe.pwm_hz = hz;
    }
    cz_mutex_unlock(&ioe.lock);
    return r;
}

int cz_ioe_pwm_set(int ch, int duty_permille)
{
    if (ch < 0 || ch >= CZ_IOE_NPWM)
        return -CZ_EINVAL;
    if (!ioe.ready)
        return -CZ_ENODEV;
    duty_permille = CZ_CLAMP(duty_permille, 0, 1000);
    u16 duty = (u16)((duty_permille * 4095 + 500) / 1000);
    u8 bit = (u8)(1u << ch);
    u8 reg_l = (u8)(R_PWM1_L + ch * 2);
    int r = 0;
    cz_mutex_lock(&ioe.lock);
    if (duty_permille == 0) {
        if (ioe.pwm_on & bit) {
            /* like Linux: clear only the enable bit */
            r = wr(reg_l + 1, (ioe.duty[ch] >> 8) & PWM_DUTY_HMASK);
            if (!r)
                ioe.pwm_on &= ~bit;
        }
    } else if (!(ioe.pwm_on & bit) || ioe.duty[ch] != duty) {
        r = wr(reg_l, duty & 0xFF);
        if (!r)
            r = wr(reg_l + 1, PWM_EN | ((duty >> 8) & PWM_DUTY_HMASK));
        if (!r) {
            ioe.duty[ch] = duty;
            ioe.pwm_on |= bit;
        }
    }
    cz_mutex_unlock(&ioe.lock);
    return r;
}

int cz_ioe_pwm_get(int ch)
{
    if (ch < 0 || ch >= CZ_IOE_NPWM)
        return -CZ_EINVAL;
    if (!ioe.ready)
        return -CZ_ENODEV;
    if (!(ioe.pwm_on & (1u << ch)))
        return 0;
    return (ioe.duty[ch] * 1000 + 2047) / 4095;
}

bool cz_ioe_present(void) { return ioe.ready && ioe.hw; }

int cz_ioe_led_mode(int led, int mode)
{
    if (led < 0 || led >= CZ_IOE_NKLEDS || mode < CZ_IOE_LED_OFF || mode > CZ_IOE_LED_ON)
        return -CZ_EINVAL;
    if (!ioe.ready)
        return -CZ_ENODEV;
    if (ioe.led_mode[led] == mode)
        return 0;
    cz_mutex_lock(&ioe.lock);
    int r = wr((u8)(R_LED_MODE + led), (u8)mode);
    if (!r)
        ioe.led_mode[led] = (u8)mode;
    cz_mutex_unlock(&ioe.lock);
    return r;
}

int cz_ioe_led_get_mode(int led)
{
    if (led < 0 || led >= CZ_IOE_NKLEDS)
        return -CZ_EINVAL;
    if (!ioe.ready)
        return -CZ_ENODEV;
    return ioe.led_mode[led] == 0xFF ? -CZ_EIO : ioe.led_mode[led];
}

int cz_ioe_reg_read(u8 reg, u8 *val)
{
    if (!ioe.ready)
        return -CZ_ENODEV;
    cz_mutex_lock(&ioe.lock);
    int r = rd(reg, val);
    cz_mutex_unlock(&ioe.lock);
    return r;
}

int cz_ioe_reg_write(u8 reg, u8 val)
{
    if (!ioe.ready)
        return -CZ_ENODEV;
    cz_mutex_lock(&ioe.lock);
    int r = ioe.hw ? wr(reg, val) : -CZ_ENODEV;
    cz_mutex_unlock(&ioe.lock);
    return r;
}

int cz_ioe_get_state(cz_ioe_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->hw = ioe.hw;
    st->ready = ioe.ready;
    if (!ioe.ready)
        return -CZ_ENODEV;
    st->dir = ioe.dir;
    st->out = ioe.out;
    st->pull_up = ioe.pu;
    st->pull_down = ioe.pd;
    st->open_drain = ioe.od;
    for (int i = 0; i < CZ_IOE_NPWM; i++)
        st->pwm_duty[i] = ioe.duty[i];
    st->pwm_on = ioe.pwm_on;
    st->pwm_hz = ioe.pwm_hz;
    st->rev = ioe.rev;
    st->hw_version = ioe.hwver;
    st->fw_version = ioe.fwver;
    st->i2c_errors = ioe.errors;
    for (int i = 0; i < CZ_IOE_NKLEDS; i++)
        st->led_mode[i] = ioe.led_mode[i];
    if (ioe.hw) {
        cz_mutex_lock(&ioe.lock);
        u16 in;
        if (rd16(R_GPIO_I_L, &in) == 0)
            st->in = in;
        cz_mutex_unlock(&ioe.lock);
    } else {
        st->in = (ioe.out & ioe.dir) | (ioe.pu & ~ioe.dir);
    }
    return 0;
}

/* Read the chip's current configuration into the shadows. */
static int ioe_read_config(void)
{
    int r = rd16(R_GPIO_M_L, &ioe.dir);
    if (!r) r = rd16(R_GPIO_O_L, &ioe.out);
    if (!r) r = rd16(R_GPIO_PU_L, &ioe.pu);
    if (!r) r = rd16(R_GPIO_PD_L, &ioe.pd);
    if (!r) r = rd16(R_GPIO_DRV_L, &ioe.od);
    for (int ch = 0; !r && ch < CZ_IOE_NPWM; ch++) {
        u16 v;
        r = rd16((u8)(R_PWM1_L + ch * 2), &v);
        if (!r) {
            ioe.duty[ch] = (v & 0xFF) | (((v >> 8) & PWM_DUTY_HMASK) << 8);
            if (v & (PWM_EN << 8))
                ioe.pwm_on |= 1u << ch;
        }
    }
    u16 hz;
    if (!r && rd16(R_PWM_FREQ_L, &hz) == 0)
        ioe.pwm_hz = hz;
    return r;
}

static int board1_ioe_init(void)
{
    bool cfg_ok = true;
    ioe.hw = false;
    if (cz_platform() == CZ_PLATFORM_HW) {
        if (!board_i2c_available()) {
            CZ_LOGW("ioe", "no I2C driver: m5ioe1 unavailable");
            return -CZ_ENODEV;
        }
        u8 rev = 0;
        ioe.hw = true;
        if (rd(R_REV, &rev) != 0) {
            ioe.hw = false;
            CZ_LOGE("ioe", "m5ioe1 @0x%02x not responding", IOE_ADDR);
            return -CZ_ENODEV;
        }
        ioe.rev = rev;
        if (rev == REV_NEEDS_READY)
            wr(R_READY, 1);                    /* as the vendor driver does */
        rd(R_HW_VERSION, &ioe.hwver);
        rd(R_VERSION, &ioe.fwver);
        for (int tries = 0; tries < 3; tries++) {
            cfg_ok = ioe_read_config() == 0;
            if (cfg_ok)
                break;
            cz_sleep_ms(5);
        }
        /* All push-pull, as the vendor driver's probe does.  The MCU's reset
         * default is open drain (0xFF): the backlight PWM (PWM4) cannot drive
         * its MOSFET gate high until this is written (Circle splash notes). */
        wr16(R_GPIO_DRV_L, 0);
        ioe.od = 0;
    } else {
        ioe.dir = ioe.out = ioe.pu = ioe.pd = ioe.od = 0;
        ioe.pwm_on = 0;
        ioe.pwm_hz = 500;                      /* chip default */
    }

    /* Boot state (battery life first), Linux DT offsets (pinctrl name = +1):
     *  - keyboard reset <&m5ioe1 2 ACTIVE_LOW> released (driven high)
     *  - power-disable <&m5ioe1 11 ACTIVE_LOW> inactive (high), like the
     *    vendor powerfail driver's GPIOD_OUT_LOW request
     *  - Grove 5V (3), external 5V (12) and ext-USB function (0) off (low),
     *    pull-ups/downs off ("bias-disable" in the v5 overlay's pinctrl), as
     *    gpio-leds default-state = "off" does
     *  - keyboard LEDs off through the MCU's LED mode registers (the LED pins
     *    7/8/10 are left to the MCU, as on Linux)
     * The latch is written before the direction so no pin glitches.  If the
     * current configuration could not be read, the banks are not rewritten
     * (we would clobber pins we do not own, e.g. the PWM pin); the chip then
     * stays in its reset state, which is what Linux relies on as well. */
    u16 hi = (1u << CZ_IOE_KBD_RESET) | (1u << CZ_IOE_LCD_RST);
    u16 lo = (1u << CZ_IOE_GROVE_5V_OUT) | (1u << CZ_IOE_EXT_5V_OUT) | (1u << CZ_IOE_EXT_USB_FUN);
    int r = 0;
    if (cfg_ok) {
        ioe.out = (ioe.out | hi) & ~lo;
        ioe.dir |= hi | lo;
        r = wr16(R_GPIO_O_L, ioe.out);
        if (!r)
            r = wr16(R_GPIO_M_L, ioe.dir);
        if (!r && ((ioe.pu | ioe.pd) & lo)) {
            ioe.pu &= ~lo;
            ioe.pd &= ~lo;
            r = wr16(R_GPIO_PU_L, ioe.pu);
            if (!r)
                r = wr16(R_GPIO_PD_L, ioe.pd);
        }
        if (r)
            CZ_LOGE("ioe", "pin setup failed: %d", r);
    } else {
        CZ_LOGW("ioe", "could not read the pin configuration, leaving pins as they are");
    }
    for (int i = 0; i < CZ_IOE_NKLEDS; i++) {
        if (wr((u8)(R_LED_MODE + i), CZ_IOE_LED_OFF) == 0)
            ioe.led_mode[i] = CZ_IOE_LED_OFF;
        else
            ioe.led_mode[i] = 0xFF;            /* unknown: the next set writes */
    }

    /* Backlight PWM: 50 us period.  Channel states are left as they are (the
     * display driver sets the brightness) to avoid a flash at boot. */
    if (ioe.pwm_hz != CZ_IOE_PWM_BL_HZ && wr16(R_PWM_FREQ_L, CZ_IOE_PWM_BL_HZ) == 0)
        ioe.pwm_hz = CZ_IOE_PWM_BL_HZ;

    ioe.ready = true;
    if (ioe.hw)
        CZ_LOGI("ioe", "m5ioe1 rev %02x hw %02x fw %02x, dir %04x out %04x pwm %x@%uHz",
                ioe.rev, ioe.hwver, ioe.fwver, ioe.dir, ioe.out, ioe.pwm_on, (unsigned)ioe.pwm_hz);
    else
        CZ_LOGD("ioe", "m5ioe1 shadow model (not on hardware)");
    return r;
}
CZ_INIT(board1_ioe_init, CZ_INIT_BOARD);
