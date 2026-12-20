/* services/update private definitions. */
#pragma once
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/vfs.h>
#include <cz/update.h>
#include "upd_core.h"

#define UPD_SD        "/sd"
#define UPD_DIR       "/sd/system/update"
#define UPD_STATE     UPD_DIR "/state.ini"
#define UPD_TEST_PANIC UPD_DIR "/test-panic"
#define UPD_OSTXT     "/sd/os.txt"
#define UPD_TRYBOOT   "/sd/tryboot.txt"
#define UPD_CONFIG    "/sd/config.txt"
#define UPD_LINUX_CFG "/sd/linux.txt"
#define UPD_LINUX_KRN "/sd/linux/kernel8.img"
#define UPD_PKGDIR    "/sd/update"
#define UPD_APPLIED   "/sd/update/applied"
#define UPD_ECANCEL   4                 /* -UPD_ECANCEL: cancelled by the progress callback */

/* Firmware mailbox property tags (Linux include/soc/bcm2835/raspberrypi-firmware.h) */
#define MBOX_GET_REBOOT_FLAGS 0x00030064u
#define MBOX_SET_REBOOT_FLAGS 0x00038064u
#define MBOX_NOTIFY_REBOOT    0x00030048u

/* Other modules are optional at run time (weak references): the updater
 * degrades gracefully when one is missing.  UPD_HAVE() hides the address
 * from the optimiser (as AK_HAVE in apps/about/appkit.h). */
static inline bool upd__nonnull(const void *p)
{
    __asm__("" : "+r"(p));
    return p != NULL;
}
#define UPD_HAVE(fn) upd__nonnull((const void *)&(fn))
#define UPD_WEAK __attribute__((weak))
struct cz_app;
typedef void (*upd_shutdown_hook_t)(int reason);
extern int  cz_mbox_call_tag(u32 tag, void *data, u32 req_len, u32 buf_len) UPD_WEAK;
extern int  cz_watchdog_start(u32 timeout_ms) UPD_WEAK;
extern void cz_watchdog_kick(void) UPD_WEAK;
extern void cz_watchdog_stop(void) UPD_WEAK;
extern int  cz_pm_add_shutdown_hook(upd_shutdown_hook_t fn) UPD_WEAK;
extern void cz_pm_hold(int what) UPD_WEAK;
extern void cz_pm_release(int what) UPD_WEAK;
extern void cz_player_stop(void) UPD_WEAK;
extern void cz_sd_cache_flush(void) UPD_WEAK;
extern int  cz_settings_reload(void) UPD_WEAK;
extern bool cz_settings_dirty(void) UPD_WEAK;
extern bool cz_ui_running(void) UPD_WEAK;
extern const struct cz_app *cz_ui_foreground(void) UPD_WEAK;
extern int  cz_app_launch(const char *id, void *arg) UPD_WEAK;

/* update.c */
extern cz_mutex_t upd_lock;
int  upd_state_load(upd_state_t *s);
int  upd_state_save(const upd_state_t *s);
char upd_ostxt_read(void);                 /* 'A' / 'B' (missing file: 'A'), 0 unknown */
int  upd_ostxt_write(char slot);
int  upd_scan_slot(char slot, char build[17], char version[33]);   /* 0 if a kernel is there */
bool upd_ui_ready(void);
void upd_after_remount(void);              /* usbdrive.c -> update.c: rescan, prompt */

/* usbdrive.c */
bool upd_usbdrive_active(void);
