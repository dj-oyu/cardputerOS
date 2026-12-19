/* Reboot / power off, shutdown hooks and boot power trimming.
 *
 * cz_poweroff()/cz_reboot() (strong definitions overriding kernel/stubs):
 *   shutdown hooks -> cz_settings_save() -> RTC write-back -> unmount /sd
 *   (if no file is open) -> block device sync -> backlight + panel off -> board rails off -> PV guest state ->
 *   firmware watchdog reboot / "halt" power off (drivers/soc).
 * In the emulator power off just parks the CPU after publishing
 * CZPV_STATE_POWEROFF (QEMU's watchdog model would reset instead).
 *
 * What "power off" means on the Cardputer Zero (M5Stack docs, CardputerZero
 * page, and the vendor Linux stack): there is no PMIC and no software
 * controlled power latch.  The slide switch cuts the battery; GPIO6 (SW_DET)
 * reports the switch position (powerfail.c).  A software power off can only
 * halt the SoC (firmware "halt" = watchdog reset into partition 63, the
 * lowest-power state the BCM2837 firmware offers); the switch must then be
 * slid to OFF ("If you shut down through the command line ... slide the
 * switch to the left to cut power").  m5ioe1 offset 13 (PYG14 "PWR_EN") is
 * never touched here: what it gates is undocumented.
 * The line the vendor powerfail driver drives low ("disabled-gpios" =
 * m5ioe1 offset 11, PYG12) is LCD_RST in M5Stack's pin table: it holds the
 * panel in reset while the supply collapses, it does not cut power.  As in
 * the vendor stack it is asserted on power fail only (a normal Linux power
 * off leaves it alone).  CZ_IOE_POWER_DIS in board.h is that line (rename
 * requested in docs/requests/review-power.md). */
#include "pm_priv.h"
#include <cz/hal.h>
#include <cz/mmio.h>
#include <cz/ui.h>
#include <cz/pv_guest.h>
#include <cz/board_ioe.h>
#include <cz/board_power.h>
#include <cz/vfs.h>

#define TAG "power"
#define MAX_HOOKS 16

const char *const pm_shutdown_reason_names[] = { "power off", "reboot", "power fail", "battery empty" };

static cz_shutdown_hook_t hooks[MAX_HOOKS];
static int nhooks;
static volatile bool shutting_down;

int cz_pm_add_shutdown_hook(cz_shutdown_hook_t fn)
{
    if (nhooks >= MAX_HOOKS)
        return -CZ_ENOSPC;
    hooks[nhooks++] = fn;
    return 0;
}

static CZ_NORETURN void halt_forever(void)
{
    cz_irq_save();
    for (;;)
        CZ_WFI();
}

static void sync_block_devices(void)
{
    cz_blockdev_t *first = cz_blockdev_find(NULL);
    if (first && first->sync) {
        int r = first->sync(first);
        if (r < 0)
            CZ_LOGW(TAG, "sync %s: %d", first->name, r);
    }
    cz_blockdev_t *sd = cz_blockdev_find("sd0");
    if (sd && sd != first && sd->sync)
        sd->sync(sd);
}

/* m5ioe1 offset 11 = PYG12 = LCD_RST (active low), see the header comment */
#define IOE_LCD_RESET CZ_IOE_POWER_DIS

/* Board rails to a safe low-power state (hardware). */
static void board_off(int reason)
{
    if (!cz_ioe_present())
        return;
    cz_ioe_pwm_set(CZ_IOE_PWM_BL, 0);
    for (int i = 0; i < CZ_IOE_NKLEDS; i++)
        cz_ioe_led_mode(i, CZ_IOE_LED_OFF);
    cz_ioe_gpio_write(CZ_IOE_GROVE_5V_OUT, false);
    cz_ioe_gpio_write(CZ_IOE_EXT_5V_OUT, false);
    if (reason == CZ_SHUTDOWN_POWERFAIL)
        /* vendor powerfail-suo: assert "disabled-gpios" (LCD reset) after
         * blanking; m5ioe1.c releases it again at the next boot */
        cz_ioe_gpio_write(IOE_LCD_RESET, false);
}

CZ_NORETURN void cz_pm_shutdown(int reason)
{
    if (reason < 0 || reason > CZ_SHUTDOWN_BATTERY)
        reason = CZ_SHUTDOWN_POWEROFF;
    if (shutting_down) {
        /* a second caller: the first one is finishing the job */
        if (!cz_in_irq())
            for (;;)
                cz_sleep_ms(1000);
        halt_forever();
    }
    shutting_down = true;
    bool can_block = !cz_in_irq();
    CZ_LOGW(TAG, "shutdown: %s", pm_shutdown_reason_names[reason]);

    if (can_block && reason == CZ_SHUTDOWN_POWERFAIL) {
        /* running on the hold-up energy: drop the biggest consumers first,
         * then save state (vendor order: sync, backlight off, LCD reset) */
        cz_display_set_backlight(0);
        if (cz_ioe_present())
            cz_ioe_pwm_set(CZ_IOE_PWM_BL, 0);
        if (PM_HAVE(cz_vfs_sync_all))
            cz_vfs_sync_all();
        sync_block_devices();
    }
    if (can_block) {
        for (int i = 0; i < nhooks; i++)
            hooks[i](reason);
        int r = cz_settings_save();
        if (r == -CZ_ENODEV || r == -CZ_ENOSYS)
            CZ_LOGI(TAG, "settings not saved (no storage)");
        else if (r < 0)
            CZ_LOGW(TAG, "settings save failed: %d", r);
        cz_rtc_sync_from_wallclock();
        if (PM_HAVE(cz_vfs_sync_all))
            cz_vfs_sync_all();               /* flush open files even if unmount fails */
        if (PM_HAVE(cz_umount) && PM_HAVE(cz_is_mounted) && cz_is_mounted("/sd")) {
            r = cz_umount("/sd");            /* clean unmount when no file is open */
            if (r < 0)
                CZ_LOGW(TAG, "unmount /sd: %d%s", r, r == -CZ_EBUSY ? " (files still open)" : "");
        }
        sync_block_devices();
        cz_display_set_backlight(0);
        cz_display_set_power(false);
        board_off(reason);
    }
    cz_pv_set_state(reason == CZ_SHUTDOWN_REBOOT ? CZPV_STATE_REBOOT : CZPV_STATE_POWEROFF);
    cz_printk("\n%s.\n", reason == CZ_SHUTDOWN_REBOOT ? "Rebooting" : "System halted");
    if (reason != CZ_SHUTDOWN_REBOOT && reason != CZ_SHUTDOWN_POWERFAIL &&
        cz_platform() == CZ_PLATFORM_HW)
        cz_printk("Slide the power switch to OFF to cut the power.\n");
    cz_console_flush(200);

    if (reason == CZ_SHUTDOWN_REBOOT) {
        if (PM_HAVE(cz_watchdog_reboot))
            cz_watchdog_reboot();
    } else if (cz_platform() == CZ_PLATFORM_HW && PM_HAVE(cz_watchdog_poweroff)) {
        cz_watchdog_poweroff();
    }
    halt_forever();
}

CZ_NORETURN void cz_poweroff(void) { cz_pm_shutdown(CZ_SHUTDOWN_POWEROFF); }
CZ_NORETURN void cz_reboot(void) { cz_pm_shutdown(CZ_SHUTDOWN_REBOOT); }

/* ---- boot power trimming ---------------------------------------------------------
 * USB controller power off (CZ_PWR_USB = firmware device 3 "USB HCD",
 * SET_POWER_STATE; CardputerOS has no USB stack), and the firmware power
 * domains of multimedia blocks CardputerOS never uses (SET_DOMAIN_STATE ids
 * = Linux RPI_POWER_DOMAIN_* + 1, drivers/pmdomain/bcm/raspberrypi-power.c).
 *
 * Linux never sends "off" for a domain it did not switch on (genpd starts
 * them all as off), so blind "off" requests are untested territory for the
 * firmware.  Here a domain is only switched off when GET_DOMAIN_STATE
 * (0x00030030, the "new interface" Linux probes with state = ~0) reports it
 * on; without that tag nothing is sent.  HDMI and VEC are left alone: the
 * firmware's own display output (HDMI probe / composite) may be using them.
 * power.trim=0 disables everything, power.trim=2 also trims HDMI/VEC. */
#define MBOX_GET_DOMAIN_STATE 0x00030030u
static const struct { u8 id; bool fw_display; const char *name; } unused_domains[] = {
    { 6, true, "hdmi" }, { 8, true, "vec" }, { 9, false, "jpeg" }, { 10, false, "h264" },
    { 11, false, "v3d" }, { 12, false, "isp" }, { 13, false, "unicam0" }, { 14, false, "unicam1" },
    { 15, false, "ccp2rx" }, { 16, false, "csi2" }, { 17, false, "cpi" }, { 18, false, "dsi0" },
    { 19, false, "dsi1" }, { 20, false, "transposer" }, { 21, false, "ccp2tx" }, { 22, false, "cdp" },
};
static cz_pm_trim_info_t trim = { .usb_off = 1 };

void cz_pm_trim_info(cz_pm_trim_info_t *out) { *out = trim; }

/* 1 on, 0 off, <0 unknown */
static int domain_state(u32 id)
{
    if (!PM_HAVE(cz_mbox_call_tag))
        return -CZ_ENOSYS;
    u32 v[2] = { id, ~0u };
    int r = cz_mbox_call_tag(MBOX_GET_DOMAIN_STATE, v, sizeof(v), sizeof(v));
    if (r < 0)
        return r;
    if (r < (int)sizeof(v) || v[0] != id || v[1] == ~0u)
        return -CZ_ENOSYS;
    return v[1] != 0;
}

void pm_trim_boot(void)
{
    int mode = cz_setting_get_int("power.trim", 1);
    if (!mode) {
        CZ_LOGI(TAG, "boot power trimming disabled (power.trim=0)");
        return;
    }
    if (PM_HAVE(cz_mbox_set_power_state))
        trim.usb_off = cz_mbox_set_power_state(CZ_PWR_USB, false, true);
    if (cz_platform() == CZ_PLATFORM_HW && PM_HAVE(cz_mbox_set_domain_state)) {
        for (size_t i = 0; i < CZ_ARRAY_SIZE(unused_domains); i++) {
            int st = domain_state(unused_domains[i].id);
            if (st < 0) {
                trim.domains_unknown++;
                continue;
            }
            if (st == 0) {
                trim.domains_already_off++;
                continue;
            }
            if (unused_domains[i].fw_display && mode < 2) {
                trim.domains_kept++;
                CZ_LOGI(TAG, "power domain %s is on (left on: firmware display)", unused_domains[i].name);
                continue;
            }
            if (cz_mbox_set_domain_state(unused_domains[i].id, false) == 0 &&
                domain_state(unused_domains[i].id) == 0) {
                trim.domains_off++;
                CZ_LOGI(TAG, "power domain %s switched off", unused_domains[i].name);
            } else {
                trim.domains_failed++;
            }
        }
    }
    trim.done = true;
    CZ_LOGI(TAG, "boot trim: usb %s, %d domains off, %d already off, %d kept on, %d unknown, %d failed",
            trim.usb_off == 0 ? "off" : trim.usb_off > 0 ? "skipped" : "error",
            trim.domains_off, trim.domains_already_off, trim.domains_kept, trim.domains_unknown,
            trim.domains_failed);
}
