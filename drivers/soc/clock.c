/* Clock manager: general purpose clocks GP0-2, PCM and PWM clocks, and the
 * CAM1 clock of the CSI receiver (integer dividers only: its divider has 4
 * integer bits and no MASH, Linux clk-bcm2835 "cam1").
 *
 * Datasheet rules (BCM2835 ARM peripherals 6.3): every write carries the
 * password 0x5A in bits 31:24; never change SRC/MASH/DIV while BUSY; disable
 * (ENAB=0), wait for BUSY to clear, program DIV, program CTL with SRC/MASH,
 * then set ENAB in a separate write.  KILL is only a last resort (glitch). */
#include <cz/kernel.h>
#include <cz/soc.h>
#include "soc_priv.h"

#define CM_BASE        SOC_PERIPH(0x101000)
#define CM_PASSWD      0x5A000000u
#define CM_CTL_SRC(x)  ((x) & 0xFu)
#define CM_CTL_ENAB    (1u << 4)
#define CM_CTL_KILL    (1u << 5)
#define CM_CTL_BUSY    (1u << 7)
#define CM_CTL_FLIP    (1u << 8)
#define CM_CTL_MASH(x) (((x) & 3u) << 9)
#define CM_CTL_FIELDS  0x7FFu

static const u16 cm_ctl_off[] = {
    [CZ_CM_GP0] = 0x70, [CZ_CM_GP1] = 0x78, [CZ_CM_GP2] = 0x80,
    [CZ_CM_PCM] = 0x98, [CZ_CM_PWM] = 0xA0, [CZ_CM_CAM1] = 0x48,
};
static u32 cm_rate[CZ_ARRAY_SIZE(cm_ctl_off)];

static bool valid(int id) { return id >= 0 && id < (int)CZ_ARRAY_SIZE(cm_ctl_off); }
static uintptr_t ctl_reg(int id) { return CM_BASE + cm_ctl_off[id]; }
static uintptr_t div_reg(int id) { return CM_BASE + cm_ctl_off[id] + 4; }

static bool wait_busy(uintptr_t ctl, bool busy, u32 us)
{
    for (u32 i = 0; i < us; i++) {
        if (((soc_rd(ctl) & CM_CTL_BUSY) != 0) == busy)
            return true;
        cz_delay_us(1);
    }
    return ((soc_rd(ctl) & CM_CTL_BUSY) != 0) == busy;
}

void cz_clk_stop(int id)
{
    if (!valid(id))
        return;
    uintptr_t ctl = ctl_reg(id);
    u32 v = soc_rd(ctl) & CM_CTL_FIELDS;
    cm_rate[id] = 0;
    if (!(v & (CM_CTL_ENAB | CM_CTL_BUSY)))
        return;
    v &= ~(CM_CTL_ENAB | CM_CTL_KILL | CM_CTL_BUSY);
    soc_wr(ctl, CM_PASSWD | v);
    if (!wait_busy(ctl, false, 1000) && cz_platform() == CZ_PLATFORM_HW) {
        CZ_LOGW("clk", "clock %d stuck busy, killing", id);
        soc_wr(ctl, CM_PASSWD | v | CM_CTL_KILL);
        wait_busy(ctl, false, 100);
        soc_wr(ctl, CM_PASSWD | v);
    }
}

int cz_clk_set(int id, u32 hz, u32 *actual_hz)
{
    if (!valid(id))
        return -CZ_EINVAL;
    if (!hz) {
        cz_clk_stop(id);
        if (actual_hz)
            *actual_hz = 0;
        return 0;
    }
    soc_cm_div_t d;
    if (soc_cm_calc(hz, &d) < 0)
        return -CZ_EINVAL;
    if (id == CZ_CM_CAM1 && (d.divi > 15 || d.divf || d.mash))
        return -CZ_EINVAL;          /* needs an exact integer divider <= 15 */
    uintptr_t ctl = ctl_reg(id);
    cz_clk_stop(id);
    soc_wr(div_reg(id), CM_PASSWD | (d.divi << 12) | d.divf);
    cz_delay_us(1);
    u32 c = CM_CTL_SRC(d.src) | CM_CTL_MASH(d.mash);
    soc_wr(ctl, CM_PASSWD | c);
    cz_delay_us(1);
    soc_wr(ctl, CM_PASSWD | c | CM_CTL_ENAB);
    if (!wait_busy(ctl, true, 100) && cz_platform() == CZ_PLATFORM_HW)
        CZ_LOGW("clk", "clock %d did not start (ctl 0x%x)", id, soc_rd(ctl));
    cm_rate[id] = d.actual;
    if (actual_hz)
        *actual_hz = d.actual;
    CZ_LOGD("clk", "clock %d: %u Hz -> src %u div %u+%u/4096 mash %u = %u Hz",
            id, hz, d.src, d.divi, d.divf, d.mash, d.actual);
    return 0;
}

u32 cz_clk_get(int id)
{
    if (!valid(id))
        return 0;
    if (!(soc_rd(ctl_reg(id)) & CM_CTL_ENAB))
        return 0;
    return cm_rate[id];
}
