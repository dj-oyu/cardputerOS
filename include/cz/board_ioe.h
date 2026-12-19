/* M5Stack "m5ioe1" IO expander (I2C1 @0x4F) — extras (owner: drivers/board).
 * The basic API is in cz/services.h:
 *   cz_ioe_gpio_dir(pin, output)  cz_ioe_gpio_write(pin, v)  cz_ioe_gpio_read(pin, &v)
 *   cz_ioe_pwm_set(ch, duty_permille)
 * Pins are the 0-based GPIO offsets used by the Linux device tree (pinctrl
 * names "IO1".."IO14" are offset+1).  Levels are RAW (no active-low
 * inversion): e.g. the keyboard reset, offset 2 (pinctrl "IO3",
 * <&m5ioe1 2 GPIO_ACTIVE_LOW>), is released by driving it high.  Keyboard
 * LEDs: use cz_ioe_led_mode() below (MCU-driven), not the LED GPIOs.
 * Writes are paced (>= 1 ms before the next transfer, see m5ioe1.c), so a
 * call costs ~1-3 ms of (sleeping) thread time on hardware.
 * PWM channels 0..3 (= registers PWM1..PWM4) share one frequency; the
 * backlight is channel 3 at 20 kHz (50 us period).  duty 0 disables the
 * channel (output off), like Linux' pwm-backlight at brightness 0.
 * On non-hardware platforms the driver keeps a shadow register model so the
 * API behaves identically (writes succeed, reads return the written state).
 * All functions: thread context (they block on I2C). Return 0 or -CZ_E*.  */
#pragma once
#include <cz/types.h>

#define CZ_IOE_NPINS        14
#define CZ_IOE_NPWM         4
#define CZ_IOE_PWM_BL       3          /* backlight channel (= CZ_LCD_BL_IOE_PWM) */
#define CZ_IOE_PWM_BL_HZ    20000      /* 50 us period                            */

enum { CZ_IOE_PULL_NONE = 0, CZ_IOE_PULL_UP = 1, CZ_IOE_PULL_DOWN = 2 };

int  cz_ioe_gpio_pull(int pin, int pull);
int  cz_ioe_gpio_open_drain(int pin, bool open_drain);
int  cz_ioe_pwm_set_freq(u32 hz);              /* global PWM frequency            */
int  cz_ioe_pwm_get(int ch);                   /* duty permille (0 = off) or <0   */
bool cz_ioe_present(void);                     /* the real chip answered on I2C   */

typedef struct {
    bool hw;                 /* real chip (false = shadow model) */
    bool ready;              /* driver initialised */
    u16  dir;                /* bit n = 1: pin n is an output */
    u16  out;                /* output latch */
    u16  in;                 /* input levels (read now) */
    u16  pull_up, pull_down, open_drain;
    u16  pwm_duty[CZ_IOE_NPWM];   /* 0..4095 */
    u8   pwm_on;             /* bit n = channel n enabled */
    u32  pwm_hz;
    u8   rev, hw_version, fw_version;
    u32  i2c_errors;
    u8   led_mode[3];        /* CZ_IOE_LED_* per CZ_IOE_KLED_* (see below) */
} cz_ioe_state_t;
int  cz_ioe_get_state(cz_ioe_state_t *st);

/* Keyboard LEDs driven by the expander's MCU (vendor DT "*-led-mode"
 * registers 0xBD Caps, 0xBE Fn, 0xBF Sym).  The MCU blinks them by itself,
 * so one-shot (BLINK) / locked (FAST) modifier states need no CPU wake-ups.
 * This is how M5Stack's v5 Linux keyboard driver drives the LEDs (it never
 * touches the LED GPIOs IO7/IO8/IO10), so prefer it over cz_ioe_gpio_write.
 * Writes of an unchanged mode are skipped. All LEDs are OFF after boot. */
enum { CZ_IOE_KLED_CAPS = 0, CZ_IOE_KLED_FN = 1, CZ_IOE_KLED_SYM = 2, CZ_IOE_NKLEDS = 3 };
enum { CZ_IOE_LED_OFF = 0, CZ_IOE_LED_BLINK = 1, CZ_IOE_LED_FAST = 2, CZ_IOE_LED_ON = 3 };
int  cz_ioe_led_mode(int led, int mode);       /* 0 or -CZ_E*                     */
int  cz_ioe_led_get_mode(int led);             /* last mode set, <0 on error      */

/* Raw register access (debugging / future features: ADC, temperature). */
int  cz_ioe_reg_read(u8 reg, u8 *val);
int  cz_ioe_reg_write(u8 reg, u8 val);
