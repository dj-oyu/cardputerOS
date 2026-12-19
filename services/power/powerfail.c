/* Power-fail input: GPIO6 = CM0 "SW_DET" (M5Stack CardputerZero pin table),
 * the power switch position: high = ON, falls when the switch is slid to
 * OFF.  The board then runs for a short time on its hold-up path ("the
 * system completes shutdown before cutting power", M5Stack docs).
 * Vendor driver powerfail_suo.c (cardputerzero-v5 overlay "powerfail_suo",
 * gpios = <&gpio 6 GPIO_ACTIVE_HIGH>, no pull configured = BCM2837 reset
 * default pull-up): falling-edge IRQ, 500 ms debounce, if still low:
 * emergency remount read-only, backlight 0, assert m5ioe1 offset 11 (LCD_RST);
 * it does not call kernel_power_off() (commented out).
 * Here: falling-edge IRQ -> pm thread -> 500 ms debounce -> still low ->
 * cz_pm_shutdown(POWERFAIL): backlight off, sync, settings, unmount, panel
 * off + LCD reset, halt.  Edge only (no level check at boot): a board
 * powered from USB with the switch OFF, or QEMU (inputs read 0), is never
 * shut down by this.  Hardware only. */
#include "pm_priv.h"
#include <cz/board_power.h>
#include <cz/board_ioe.h>

#define TAG "power"
#define DEBOUNCE_MS 500

static bool armed;
static bool handling;

static void pf_irq(unsigned pin, void *arg)
{
    if (!handling)
        pm_post(PM_EV_POWERFAIL);
}

void pm_powerfail_init(void)
{
    if (cz_platform() != CZ_PLATFORM_HW || !PM_HAVE(cz_gpio_irq) || !PM_HAVE(cz_gpio_read))
        return;
    if (PM_HAVE(cz_gpio_fsel))
        cz_gpio_fsel(CZ_GPIO_POWERFAIL, CZ_GPIO_IN);
    if (PM_HAVE(cz_gpio_pull))
        cz_gpio_pull(CZ_GPIO_POWERFAIL, CZ_PULL_UP);   /* = BCM2837 reset default for GPIO6 */
    int r = cz_gpio_irq(CZ_GPIO_POWERFAIL, CZ_EDGE_FALLING, pf_irq, NULL);
    armed = r == 0;
    if (armed)
        CZ_LOGI(TAG, "power-fail input GPIO%d armed (level %d%s)", CZ_GPIO_POWERFAIL,
                cz_gpio_read(CZ_GPIO_POWERFAIL),
                cz_gpio_read(CZ_GPIO_POWERFAIL) ? "" : ": switch reads OFF, no action until it toggles");
    else
        CZ_LOGW(TAG, "power-fail IRQ setup failed: %d", r);
    /* bring-up aid: m5ioe1 register 0xB2 is "OFF_TIME" in the vendor driver
     * (defined, never used); log it to learn the hold-up/cut-off timing */
    u8 off_time;
    if (cz_ioe_present() && cz_ioe_reg_read(0xB2, &off_time) == 0)
        CZ_LOGI(TAG, "m5ioe1 OFF_TIME (0xB2) = %u", off_time);
}

void pm_powerfail_check(void)
{
    if (handling || !armed)
        return;
    cz_sleep_ms(DEBOUNCE_MS);
    if (cz_gpio_read(CZ_GPIO_POWERFAIL)) {
        CZ_LOGW(TAG, "power-fail glitch ignored");
        return;
    }
    handling = true;
    CZ_LOGE(TAG, "POWER FAIL: saving state and powering off");
    /* no UI notification: every millisecond of hold-up goes to the SD card */
    cz_pm_shutdown(CZ_SHUTDOWN_POWERFAIL);
}

bool cz_powerfail_armed(void) { return armed; }
