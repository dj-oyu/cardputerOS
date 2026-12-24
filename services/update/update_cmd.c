/* Shell commands `update` and `usb` (owner: services/update). */
#include "upd_priv.h"
#include <cz/tty.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <cz/usb_console.h>
#include <string.h>
#include <stdio.h>

static const char *mib(u64 b, char *buf, size_t n)
{
    if (b >= 10u << 20)
        snprintf(buf, n, "%llu MiB", (unsigned long long)(b >> 20));
    else if (b >= 1024)
        snprintf(buf, n, "%llu KiB", (unsigned long long)(b >> 10));
    else
        snprintf(buf, n, "%llu B", (unsigned long long)b);
    return buf;
}

static void print_pkgs(cz_tty_t *t, bool all)
{
    cz_update_pkg_t *p = cz_malloc(sizeof(*p) * CZ_UPDATE_MAX_PKGS);
    if (!p)
        return;
    int n = cz_update_scan(p, CZ_UPDATE_MAX_PKGS);
    if (!n && all)
        cz_tty_printf(t, "no update package (*.czu in /sd or /sd/update)\n");
    cz_update_info_t *inf = cz_malloc(sizeof(*inf));
    bool failed = inf && cz_update_info(inf, false) >= 0 && inf->state == CZ_UPD_FAILED;
    for (int i = 0; i < n; i++) {
        if (p[i].err)
            cz_tty_printf(t, "  %s: INVALID (%s)\n", p[i].path, cz_update_strerror(p[i].err));
        else
            cz_tty_printf(t, "  %s: CardputerOS %s, build %s%s\n", p[i].path, p[i].version, p[i].build,
                          !strcmp(p[i].build, cz_build_id())                       ? " (running)"
                          : failed && !strcmp(p[i].build, inf->state_build) ? " (failed its trial boot: "
                                                                                 "not offered again)"
                                                                               : "");
    }
    cz_free(inf);
    cz_update_pkg_t best;
    if (cz_update_find(&best))
        cz_tty_printf(t, "update available: %s -> run `update apply %s`\n", best.version, best.path);
    else if (n && all)
        cz_tty_printf(t, "no new update to offer\n");
    cz_free(p);
}

/* ---- update ---------------------------------------------------------------------- */
static int status(cz_tty_t *t)
{
    cz_update_info_t *i = cz_malloc(sizeof(*i));
    if (!i)
        return 1;
    cz_update_info(i, true);
    cz_tty_printf(t, "running: CardputerOS %s, build %s, slot %c%s\n", i->version, i->build, i->slot,
                  i->trial ? " (TRIAL - not committed yet)" : "");
    cz_tty_printf(t, "os.txt:  slot %c (%s)\n", i->os_slot, i->os_slot == '?' ? "?" : upd_slot_file(i->os_slot));
    if (i->other_valid)
        cz_tty_printf(t, "other:   slot %c = CardputerOS %s, build %s\n", i->other_slot,
                      i->other_version[0] ? i->other_version : "?", i->other_build);
    else
        cz_tty_printf(t, "other:   slot %c empty\n", i->other_slot);
    cz_tty_printf(t, "state:   %s", cz_update_state_name(i->state));
    if (i->state != CZ_UPD_NONE)
        cz_tty_printf(t, " (slot %c, CardputerOS %s, build %s; before: %s %s, tries %d)", i->state_slot,
                      i->state_version, i->state_build, i->prev_version, i->prev_build, i->tries);
    cz_tty_printf(t, "\n");
    if (i->reason[0])
        cz_tty_printf(t, "reason:  %s\n", i->reason);
    cz_tty_printf(t, "tryboot: %s%s%s\n", i->tryboot_ok ? "available" : "NOT available",
                  i->tryboot_ok ? "" : " - ", i->tryboot_ok ? "" : i->tryboot_why);
    cz_free(i);
    return 0;
}

typedef struct {
    cz_tty_t *t;
    int stage, pct;
} prog_t;

static int progress(void *ctx, int stage, int pct)
{
    prog_t *p = ctx;
    static const char *const names[] = { "checking", "writing", "verifying", "done" };
    if (stage != p->stage || pct >= p->pct + 25 || pct == 100) {
        if (stage != p->stage || pct != p->pct)
            cz_tty_printf(p->t, "  %-9s %3d%%\n", names[stage & 3], pct);
        p->stage = stage;
        p->pct = pct;
    }
    return cz_shell_interrupted(p->t);
}

static int apply(cz_tty_t *t, int argc, char **argv)
{
    const char *file = NULL;
    int flags = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--no-tryboot"))
            flags |= CZ_UPDATE_F_NO_TRYBOOT;
        else if (!file)
            file = argv[i];
    }
    char path[CZ_PATH_MAX], err[128];
    cz_update_pkg_t best;
    if (!file) {
        if (!cz_update_find(&best)) {
            cz_tty_printf(t, "update: no update package found (usage: update apply <file.czu> [--no-tryboot])\n");
            return 1;
        }
        file = best.path;
    }
    if (cz_shell_path(t, file, path, sizeof(path)) < 0)
        snprintf(path, sizeof(path), "%s", file);
    cz_tty_printf(t, "installing %s%s\n", path, (flags & CZ_UPDATE_F_NO_TRYBOOT) ? " (no trial boot!)" : "");
    prog_t p = { t, -1, -100 };
    int r = cz_update_install(path, flags, progress, &p, err, sizeof(err));
    if (r < 0) {
        cz_tty_printf(t, "update: %s\n", err[0] ? err : cz_update_strerror(r));
        return 1;
    }
    cz_tty_printf(t, "installed. Rebooting into the new version...\n");
    cz_shell_sleep(t, 300);
    r = cz_update_reboot(err, sizeof(err));
    cz_tty_printf(t, "update: %s\n", err);
    return 1;
}

/* ota.c */
int upd_cmd_online(cz_tty_t *t);
int upd_cmd_fetch(cz_tty_t *t, char *path, size_t pathlen);

static int fetch(cz_tty_t *t, int argc, char **argv)
{
    bool do_apply = false;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--apply")) {
            cz_tty_printf(t, "usage: update fetch [--apply]\n");
            return 2;
        }
        do_apply = true;
    }
    char path[CZ_PATH_MAX];
    int r = upd_cmd_fetch(t, path, sizeof(path));
    if (r)
        return r == 3 ? 0 : r;
    if (!do_apply) {
        cz_tty_printf(t, "`update apply %s` installs it\n", path);
        return 0;
    }
    char *av[] = { argv[0], "apply", path };
    return apply(t, 3, av);
}

static int cmd_update(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    char err[128] = "";
    if (!strcmp(sub, "status"))
        return status(t);
    if (!strcmp(sub, "check")) {
        print_pkgs(t, true);
        return 0;
    }
    if (!strcmp(sub, "apply"))
        return apply(t, argc, argv);
    if (!strcmp(sub, "online"))
        return upd_cmd_online(t);
    if (!strcmp(sub, "fetch"))
        return fetch(t, argc, argv);
    if (!strcmp(sub, "commit")) {
        if (cz_update_commit(err, sizeof(err)) < 0) {
            cz_tty_printf(t, "update: %s\n", err);
            return 1;
        }
        cz_tty_printf(t, "committed\n");
        return 0;
    }
    if (!strcmp(sub, "rollback")) {
        if (cz_update_rollback(err, sizeof(err)) < 0) {
            cz_tty_printf(t, "update: cannot roll back: %s\n", err);
            return 1;
        }
        cz_tty_printf(t, "rolled back. Rebooting...\n");
        cz_shell_sleep(t, 300);
        cz_reboot();
    }
    cz_tty_printf(t, "usage: update [status | check | apply [file.czu] [--no-tryboot] | online | fetch [--apply]\n"
                     "               | commit | rollback]\n");
    return 2;
}
CZ_SHELL_CMD(update, "update [status|check|apply FILE|online|fetch|commit|rollback] - OS updates (A/B slots)",
             cmd_update);

/* ---- usb ---------------------------------------------------------------------------- */
static const char *msc_state(int s)
{
    static const char *const n[] = { "off", "waiting for the PC", "connected", "ejected by the PC",
                                     "disconnected", "error" };
    return s >= 0 && s < (int)CZ_ARRAY_SIZE(n) ? n[s] : "?";
}

/* services/usb (USB serial console) is optional */
extern int  cz_usb_console_start(void) UPD_WEAK;
extern void cz_usb_console_stop(void) UPD_WEAK;
extern int  cz_usb_console_info(cz_usb_console_info_t *out) UPD_WEAK;

static void console_status(cz_tty_t *t)
{
    cz_usb_console_info_t ci;
    if (!UPD_HAVE(cz_usb_console_info) || cz_usb_console_info(&ci))
        return;
    if (ci.paused)
        cz_tty_printf(t, "USB console: paused (the USB drive has the port)\n");
    else if (!ci.running)
        cz_tty_printf(t, "USB console: off%s\n", cz_setting_get_int("usb.console", 0) ? " (usb.console=1)" : "");
    else
        cz_tty_printf(t, "USB console: on, %s%s; %u session%s, in %llu B, out %llu B%s\n",
                      ci.configured ? (ci.speed == 3 ? "high speed" : "full speed") : "waiting for a PC",
                      ci.open ? ", port open" : "", (unsigned)ci.sessions, ci.sessions == 1 ? "" : "s",
                      (unsigned long long)ci.rx_bytes, (unsigned long long)ci.tx_bytes,
                      ci.tx_dropped ? " (output dropped while closed)" : "");
}

static int usb_console(cz_tty_t *t, int argc, char **argv)
{
    const char *op = argc > 2 ? argv[2] : "status";
    if (!UPD_HAVE(cz_usb_console_start)) {
        cz_tty_printf(t, "usb: no USB console in this build\n");
        return 1;
    }
    if (!strcmp(op, "on")) {
        cz_setting_set_int("usb.console", 1);          /* also at the next boot */
        cz_settings_save();
        int r = cz_usb_console_start();
        if (r) {
            cz_tty_printf(t, "usb: console: %s (%d)\n", r == -CZ_ENODEV ? "no USB device port" : "cannot start", r);
            return 1;
        }
        cz_tty_printf(t, "USB serial console on: set the USB switch to Slave and connect the right USB-C\n"
                         "port to the PC (macOS /dev/cu.usbmodem*, Linux /dev/ttyACM*).\n");
        return 0;
    }
    if (!strcmp(op, "off")) {
        cz_setting_set_int("usb.console", 0);
        cz_settings_save();
        cz_usb_console_stop();
        cz_tty_printf(t, "USB serial console off\n");
        return 0;
    }
    if (strcmp(op, "status")) {
        cz_tty_printf(t, "usage: usb console [on | off | status]\n");
        return 2;
    }
    console_status(t);
    return 0;
}

static int usb_status(cz_tty_t *t)
{
    cz_usbdrive_status_t s;
    cz_usbdrive_status(&s);
    char a[24], b[24];
    cz_tty_printf(t, "USB device port: %s\n", cz_usbdrive_available() ? "yes" : "no (no USB device controller)");
    if (s.active)
        cz_tty_printf(t, "USB drive: ON, %s; PC read %s, wrote %s\n", msc_state(s.msc.state),
                      mib(s.msc.read_bytes, a, sizeof(a)), mib(s.msc.write_bytes, b, sizeof(b)));
    else
        cz_tty_printf(t, "USB drive: off\n");
    console_status(t);
    return 0;
}

static int usb_drive(cz_tty_t *t)
{
    char err[128];
    int r = cz_usbdrive_start(err, sizeof(err));
    if (r < 0) {
        cz_tty_printf(t, "usb: %s\n", err);
        return 1;
    }
    cz_tty_printf(t, "The SD card is now a USB drive (set the USB switch to Slave, connect the right\n"
                     "USB-C port to the PC).  Copy the .czu file onto it, then eject it on the PC.\n"
                     "Ctrl+C stops.\n");
    cz_usbdrive_status_t s;
    cz_usbdrive_status(&s);
    int shown = -1;
    u64 shown_w = 0;
    bool stopped = false;
    for (;;) {
        cz_usbdrive_status(&s);
        if (!s.active)
            break;
        if ((int)s.msc.state != shown || s.msc.write_bytes >= shown_w + (1u << 20)) {
            char a[24], b[24];
            cz_tty_printf(t, "usb: %s (PC read %s, wrote %s)\n", msc_state(s.msc.state),
                          mib(s.msc.read_bytes, a, sizeof(a)), mib(s.msc.write_bytes, b, sizeof(b)));
            shown = s.msc.state;
            shown_w = s.msc.write_bytes;
        }
        if (cz_shell_interrupted(t)) {
            if (s.host_seen && s.msc.state == CZ_MSC_CONNECTED)
                cz_tty_printf(t, "usb: warning: the PC did not eject the drive (files may be incomplete)\n");
            cz_usbdrive_stop();
            stopped = true;
            break;
        }
        cz_usbdrive_wait(s.seq, 200);
    }
    cz_usbdrive_status(&s);
    static const char *const why[] = { "", "ejected by the PC", "cable disconnected", "stopped", "USB error" };
    char a[24], b[24];
    cz_tty_printf(t, "usb: drive off (%s); PC read %s, wrote %s\n", stopped ? "stopped" : (unsigned)s.end_reason < 5 ? why[s.end_reason] : "?",
                  mib(s.read_bytes, a, sizeof(a)), mib(s.write_bytes, b, sizeof(b)));
    if (s.remount) {
        cz_tty_printf(t, "usb: the SD card could not be mounted again (%d)\n", s.remount);
        return 1;
    }
    cz_tty_printf(t, "SD card mounted at /sd again.\n");
    print_pkgs(t, false);
    return stopped ? 130 : 0;
}

static int cmd_usb(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!strcmp(sub, "status"))
        return usb_status(t);
    if (!strcmp(sub, "drive"))
        return usb_drive(t);
    if (!strcmp(sub, "stop")) {
        cz_usbdrive_stop();
        return usb_status(t);
    }
    if (!strcmp(sub, "console"))
        return usb_console(t, argc, argv);
    if (!strcmp(sub, "app")) {                /* open the USB app on the screen */
        int r = UPD_HAVE(cz_app_launch) ? cz_app_launch("usb", NULL) : -CZ_ENOSYS;
        if (r < 0)
            cz_tty_printf(t, "usb: cannot open the USB app (%d)\n", r);
        return r < 0 ? 1 : 0;
    }
    cz_tty_printf(t, "usage: usb [status | drive | stop | app | console [on|off]]\n");
    return 2;
}
CZ_SHELL_CMD(usb, "usb [status|drive|stop|app|console on|off] - USB drive / serial console for a PC", cmd_usb);

/* ---- boot (M6 multiboot) ------------------------------------------------------------ */
static int boot_status(cz_tty_t *t)
{
    cz_multiboot_info_t i;
    cz_multiboot_info(&i);
    cz_tty_printf(t, "linux.txt:    %s\n", i.linux_cfg_ok ? "present (/sd/linux.txt)" : "missing");
    cz_tty_printf(t, "linux kernel: %s\n", i.linux_kernel_ok ? "present (/sd/linux/kernel8.img)" : "missing");
    cz_tty_printf(t, "tryboot:      %s%s%s\n", i.tryboot_ok ? "available" : "NOT available",
                  i.tryboot_ok ? "" : " - ", i.tryboot_ok ? "" : i.why);
    cz_tty_printf(t, "trial state:  %s\n", i.trial_pending ? "PENDING (commit before switching)" : "clean");
    cz_tty_printf(t, "ready:        %s\n",
                  (i.linux_cfg_ok && i.linux_kernel_ok && i.tryboot_ok && !i.trial_pending)
                      ? "yes (`boot linux`)" : "no");
    return 0;
}

static int cmd_boot(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!strcmp(sub, "status"))
        return boot_status(t);
    if (!strcmp(sub, "linux")) {
        char err[128] = "";
        cz_tty_printf(t, "boot: arming one-shot tryboot into Linux (power cycle returns to CardputerOS)...\n");
        cz_shell_sleep(t, 200);
        int r = cz_boot_linux(err, sizeof(err));
        cz_tty_printf(t, "boot: %s (%d)\n", err[0] ? err : "failed", r);
        return 1;
    }
    cz_tty_printf(t, "usage: boot [status | linux]\n");
    return 2;
}
CZ_SHELL_CMD(boot, "boot [status|linux] - multiboot status or one-shot boot into Linux", cmd_boot);
