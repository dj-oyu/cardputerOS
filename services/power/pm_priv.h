/* services/power private definitions. */
#pragma once
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/board.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include "pm_core.h"

/* drivers/soc is developed in parallel: weak references so the power
 * manager degrades gracefully while a symbol is still missing. */
#define PM_WEAK_REF __attribute__((weak))
extern int  cz_mbox_get_clock_rate(u32 clk, u32 *hz) PM_WEAK_REF;
extern int  cz_mbox_get_clock_rate_measured(u32 clk, u32 *hz) PM_WEAK_REF;
extern int  cz_mbox_get_max_clock_rate(u32 clk, u32 *hz) PM_WEAK_REF;
extern int  cz_mbox_get_min_clock_rate(u32 clk, u32 *hz) PM_WEAK_REF;
extern int  cz_mbox_set_clock_rate(u32 clk, u32 hz, bool skip_turbo) PM_WEAK_REF;
extern int  cz_mbox_set_power_state(u32 dev, bool on, bool wait) PM_WEAK_REF;
extern int  cz_mbox_set_domain_state(u32 domain, bool on) PM_WEAK_REF;
extern int  cz_mbox_call_tag(u32 tag, void *data, u32 req_len, u32 buf_len) PM_WEAK_REF;
extern int  cz_mbox_get_temperature(u32 *millicelsius) PM_WEAK_REF;
extern int  cz_mbox_get_throttled(u32 *flags) PM_WEAK_REF;
extern void cz_watchdog_reboot(void) PM_WEAK_REF;
extern void cz_watchdog_poweroff(void) PM_WEAK_REF;
extern bool cz_gpio_read(unsigned pin) PM_WEAK_REF;
extern void cz_gpio_pull(unsigned pin, unsigned pull) PM_WEAK_REF;
extern void cz_gpio_fsel(unsigned pin, unsigned fn) PM_WEAK_REF;
extern int  cz_gpio_irq(unsigned pin, unsigned edge, cz_gpio_cb_t cb, void *arg) PM_WEAK_REF;
extern int  cz_umount(const char *mountpoint) PM_WEAK_REF;      /* fs/ (cz/vfs.h) */
extern bool cz_is_mounted(const char *mountpoint) PM_WEAK_REF;
extern int  cz_vfs_sync_all(void) PM_WEAK_REF;                 /* fs/ (cz/vfs.h) */
extern u64 cz_res_busy_us(void) PM_WEAK_REF;                   /* kernel/core/resident.c, not in every kernel */
#define PM_HAVE(fn) ((fn) != NULL)

/* pm thread events */
#define PM_EV_APPLY      (1u << 0)   /* display state changed: apply it         */
#define PM_EV_CLOCK      (1u << 1)   /* governor wants another clock            */
#define PM_EV_BATTERY    (1u << 2)   /* check battery level                     */
#define PM_EV_POWERFAIL  (1u << 3)   /* GPIO6 fell: debounce, then shut down     */
#define PM_EV_CONFIRM    (1u << 4)   /* show the power-off confirmation         */
#define PM_EV_POWEROFF   (1u << 5)   /* confirmed: power off                    */
#define PM_EV_CANCEL     (1u << 6)   /* confirmation cancelled / timed out       */
#define PM_EV_HOSTOFF    (1u << 7)   /* emulator window closed (PV host_request)  */
void pm_post(u32 ev);                /* [IRQ-safe] */

/* shutdown.c */
void pm_trim_boot(void);
/* powerfail.c */
void pm_powerfail_init(void);
void pm_powerfail_check(void);       /* pm thread: debounce + act */
/* pm.c */
extern const char *const pm_shutdown_reason_names[];
