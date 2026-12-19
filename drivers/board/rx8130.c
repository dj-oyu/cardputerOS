/* Epson RX8130CE real-time clock (I2C1 @0x32) -> cz_rtc backend (hardware).
 *
 * Registers (RX8130CE application manual ETM50E-10, table 12; Linux
 * rtc-ds1307 "rx_8130" uses the same map at offset 0x10):
 *   0x10 sec 0x11 min 0x12 hour (24 h) 0x13 week (one-hot, bit0 = Sunday)
 *   0x14 day 0x15 month 0x16 year (00..99 = 2000..2099), all BCD
 *   0x1C extension (bit4 TE)  0x1D flag (bit1 VLF = voltage low / oscillator stopped)
 *   0x1E control0 (bit7 TEST, bit6 STOP, bit5 UIE, bit4 TIE, bit3 AIE)
 *   0x1F control1 (bit5 CHGEN, bit4 INIEN)  0x30 digital offset (bit7 DTE)
 *
 * INIEN: after a power-on reset control1 is 0 and the VDD -> VBAT power
 * switchover is NOT operating (manual 13.3.6 / table 35: "If this bit is set
 * to 1 even once, the power switching function will start operating").
 * Without it the RTC loses the time at every power-off.  Linux (rtc-ds1307
 * do_trickle_setup_rx8130, vendor DT without aux-voltage-chargeable) writes
 * control1 = INIEN (0x10, CHGEN = 0) at every probe; we do the same.
 *
 * VLF set => the time was lost (power loss): reads fail until the time is
 * set again (cz_rtc_set clears VLF, like Linux).  At boot with VLF = 1 the
 * remaining control registers are initialised as in the manual's flow 18.3
 * (digital offset off, wakeup timer off, interrupts off, TEST = 0, STOP = 0).
 * Time is written with STOP set so the divider chain restarts exactly on the
 * written second (manual 18.5). */
#include "board_priv.h"
#include "rtc_util.h"
#include <cz/hal.h>
#include <cz/board_power.h>

#define RTC_ADDR      CZ_I2C_ADDR_RX8130
#define R_SEC         0x10
#define R_EXT         0x1C
#define R_FLAG        0x1D
#define R_CTRL0       0x1E
#define R_CTRL1       0x1F
#define R_DOFFSET     0x30
#define EXT_TE        0x10
#define FLAG_VLF      0x02
#define CTRL0_TEST    0x80
#define CTRL0_STOP    0x40
#define CTRL1_INIEN   0x10
#define CTRL1_VALUE   CTRL1_INIEN     /* = Linux rx8130 trickle setup without CHGEN */

static cz_rtc_info_t info = { .name = "rx8130" };
static cz_mutex_t rtc_lock = CZ_MUTEX_INIT(rtc_lock);

static int rx_get(i64 *t)
{
    cz_mutex_lock(&rtc_lock);
    u8 flag, ctrl0, regs[7];
    int r = board_i2c_rd(RTC_ADDR, R_FLAG, &flag, 1);
    if (!r)
        r = board_i2c_rd(RTC_ADDR, R_CTRL0, &ctrl0, 1);
    if (!r && ((flag & FLAG_VLF) || (ctrl0 & CTRL0_STOP))) {
        info.valid = false;
        r = -CZ_EINVAL;                       /* time lost: set it first */
    }
    if (!r)
        r = board_i2c_rd(RTC_ADDR, R_SEC, regs, sizeof(regs));
    if (!r) {
        int64_t v;
        if (rtcu_rx8130_decode(regs, &v) == 0) {
            *t = v;
            info.valid = true;
        } else {
            info.valid = false;
            r = -CZ_EINVAL;
        }
    }
    cz_mutex_unlock(&rtc_lock);
    cz_rtc_set_info(&info);
    return r;
}

static int rx_set(i64 t)
{
    if (t < 946684800 || t >= 4102444800LL)   /* RX8130 holds 2000..2099 */
        return -CZ_EINVAL;
    u8 buf[8];
    buf[0] = R_SEC;
    rtcu_rx8130_encode(t, buf + 1);
    cz_mutex_lock(&rtc_lock);
    u8 ctrl0 = 0;
    int r = board_i2c_rd(RTC_ADDR, R_CTRL0, &ctrl0, 1);
    ctrl0 &= (u8)~(CTRL0_TEST | CTRL0_STOP);  /* TEST must always be written 0 */
    if (!r)
        r = board_i2c_wr8(RTC_ADDR, R_CTRL0, ctrl0 | CTRL0_STOP);
    if (!r)
        r = board_i2c_wr(RTC_ADDR, buf, sizeof(buf));
    /* always try to restart the clock: with STOP = 1 the switchover to the
     * backup supply does not work either (manual 13.3.5 7) */
    int r2 = board_i2c_wr8(RTC_ADDR, R_CTRL0, ctrl0);
    if (!r)
        r = r2;
    if (!r)   /* clear VLF; writing 1 to the other flag bits leaves them alone */
        r = board_i2c_wr8(RTC_ADDR, R_FLAG, (u8)~FLAG_VLF);
    if (!r) {
        info.valid = true;
        info.writes++;
    }
    cz_mutex_unlock(&rtc_lock);
    cz_rtc_set_info(&info);
    if (r)
        CZ_LOGE("rtc", "rx8130 write failed: %d", r);
    return r;
}

static const cz_rtc_ops_t rx_ops = { .get = rx_get, .set = rx_set };

/* Manual flow 18.3 for the registers we do not use (VLF = 1: contents undefined). */
static void rx_init_after_vlf(void)
{
    u8 ext;
    board_i2c_wr8(RTC_ADDR, R_DOFFSET, 0x00);                   /* DTE = 0: no digital offset */
    if (board_i2c_rd(RTC_ADDR, R_EXT, &ext, 1) == 0 && (ext & EXT_TE))
        board_i2c_wr8(RTC_ADDR, R_EXT, ext & (u8)~EXT_TE);      /* wakeup timer off */
    board_i2c_wr8(RTC_ADDR, R_CTRL0, 0x00);                     /* TEST/STOP 0, no IRQs */
}

static int board2_rtc_init(void)
{
    if (cz_platform() != CZ_PLATFORM_HW)
        return 0;
    u8 flag, ctrl0, ctrl1;
    /* board_i2c_rd retries a NAKed transfer 5 times */
    if (board_i2c_rd(RTC_ADDR, R_FLAG, &flag, 1) != 0 ||
        board_i2c_rd(RTC_ADDR, R_CTRL0, &ctrl0, 1) != 0 ||
        board_i2c_rd(RTC_ADDR, R_CTRL1, &ctrl1, 1) != 0) {
        CZ_LOGW("rtc", "rx8130 @0x%02x not responding", RTC_ADDR);
        return -CZ_ENODEV;
    }
    info.present = true;
    info.lost_power = (flag & FLAG_VLF) != 0;
    bool stopped = (ctrl0 & CTRL0_STOP) != 0;
    if (info.lost_power) {
        rx_init_after_vlf();
    } else if (stopped || (ctrl0 & CTRL0_TEST)) {
        /* an interrupted time write left the clock stopped: restart it (the
         * time is stale, so it stays invalid until set) */
        board_i2c_wr8(RTC_ADDR, R_CTRL0, ctrl0 & (u8)~(CTRL0_STOP | CTRL0_TEST));
    }
    /* enable the backup power switchover (see the header comment) */
    if (ctrl1 != CTRL1_VALUE) {
        if (board_i2c_wr8(RTC_ADDR, R_CTRL1, CTRL1_VALUE) == 0)
            CZ_LOGI("rtc", "rx8130 control1 %02x -> %02x (backup switchover on)", ctrl1, CTRL1_VALUE);
        else
            CZ_LOGW("rtc", "rx8130: cannot enable the backup switchover");
    }
    info.valid = !info.lost_power && !stopped;
    if (info.lost_power)
        CZ_LOGW("rtc", "rx8130 lost power (VLF): time invalid until set (SNTP / date)");
    else if (stopped)
        CZ_LOGW("rtc", "rx8130 was stopped: time invalid until set");
    cz_rtc_set_info(&info);
    cz_rtc_register_backend(&rx_ops);   /* sets the wall clock when valid */
    if (info.valid)
        CZ_LOGI("rtc", "rx8130 time %lld", (long long)cz_wallclock());
    return 0;
}
CZ_INIT(board2_rtc_init, CZ_INIT_BOARD);
