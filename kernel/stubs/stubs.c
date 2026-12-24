/* Weak fallbacks for cross-module APIs, so a partially implemented tree still
 * links and degrades gracefully.  Real implementations (strong symbols) in
 * their owner modules override these automatically.
 * Missing symbols without a stub resolve to address 0 in non-strict builds
 * and fault with a clear "unresolved" exception (page 0 is unmapped). */
#include <cz/appmod.h>
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/services.h>
#include <cz/ui.h>
#include <cz/vfs.h>
#include <cz/elfapp.h>

CZ_WEAK void cz_keyboard_matrix_event(int row, int col, bool pressed) { (void)row; (void)col; (void)pressed; }
CZ_WEAK void cz_keyboard_set_leds(bool sym, bool caps, bool fn) {}
CZ_WEAK const char *cz_setting_get(const char *key, const char *def) { return def; }
CZ_WEAK int cz_setting_get_int(const char *key, int def) { return def; }
CZ_WEAK int cz_setting_set(const char *key, const char *value) { return -CZ_ENOSYS; }
CZ_WEAK int cz_setting_set_int(const char *key, int value) { return -CZ_ENOSYS; }
CZ_WEAK int cz_settings_save(void) { return -CZ_ENOSYS; }
CZ_WEAK void cz_pm_activity(void) {}
CZ_WEAK int  cz_pm_state(void) { return CZ_PM_ACTIVE; }
CZ_WEAK void cz_pm_hold(int what) {}
CZ_WEAK void cz_pm_release(int what) {}
CZ_WEAK void cz_pm_request_boost(int ms) {}
CZ_WEAK int  cz_pm_cpu_mhz(void) { return 0; }
CZ_WEAK void cz_ui_toast(const char *msg, int ms) { CZ_LOGI("toast", "%s", msg); }
CZ_WEAK void cz_ui_notify(const char *title, const char *msg) { CZ_LOGI("notify", "%s: %s", title, msg); }
CZ_WEAK int cz_ioe_pwm_set(int ch, int duty) { return -CZ_ENODEV; }
CZ_WEAK int cz_ioe_gpio_write(int pin, bool v) { return -CZ_ENODEV; }
CZ_WEAK int cz_ioe_gpio_read(int pin, bool *v) { return -CZ_ENODEV; }
CZ_WEAK int cz_ioe_gpio_dir(int pin, bool output) { return -CZ_ENODEV; }
CZ_WEAK bool cz_is_mounted(const char *mp) { return false; }
CZ_WEAK int cz_elfapp_scan(void) { return 0; }
CZ_WEAK bool cz_elfapp_abort(cz_thread_t *t, bool hogs_only) { return false; }
CZ_WEAK int cz_elfapp_perms(const char *id) { return -1; }
CZ_WEAK int cz_elfapp_set_perms(const char *id, u32 perms) { return -CZ_ENOSYS; }
CZ_WEAK bool cz_elfapp_get(int i, char id[24], char title[32], u32 *wants) { return false; }
CZ_WEAK void cz_reboot(void) { cz_panic("reboot not implemented"); }
CZ_WEAK void cz_poweroff(void) { cz_panic("poweroff not implemented"); }
CZ_WEAK int cz_appmod_rescan(void) { return 0; }
CZ_WEAK u32 cz_appmod_generation(void) { return 0; }
CZ_WEAK int cz_appmod_count(void) { return 0; }
CZ_WEAK const cz_app_t *cz_appmod_get(int index) { return NULL; }
CZ_WEAK const cz_shell_cmd_t *cz_appmod_cmd(int index) { return NULL; }
CZ_WEAK const char *cz_appmod_at(uintptr_t addr, u32 *off) { return NULL; }
