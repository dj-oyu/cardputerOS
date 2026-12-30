/* USB app: the SD card as a USB drive for a PC, and software updates
 * (owner: services/update; UI kit: apps/about/appkit.h).
 *
 * Flow: "Connect to PC" -> the card is unmounted and exported over USB
 * (Cardputer Zero USB switch in the Slave position, right USB-C port to the
 * PC) -> the PC copies cardputeros-x.y-update.czu onto it and ejects ->
 * the card is mounted again -> "Update 0.1 -> 0.2?" -> install into the
 * inactive slot -> restart into a trial boot (docs/modules/update.md).   */
#include <cz/kernel.h>
#include <cz/ui.h>
#include <cz/update.h>
#include <string.h>
#include <stdio.h>
#include "appkit.h"

extern const u16 usb_app_icon[32 * 32];

enum { R_H_USB = 1, R_STATE, R_READ, R_WRITE, R_TOGGLE, R_H_UPD, R_RUNNING, R_BUILD, R_TRIAL, R_PKG,
       R_INSTALL, R_ROLLBACK, R_HELP };

static struct {
    cz_update_info_t info;
    bool have_info;
    cz_update_pkg_t pkg;
    bool have_pkg;
    bool was_active;
    u32 end_seq;              /* status seq when the last session end was handled */
    bool in_dialog;
    char err[128];
    char job_msg[96];
} S;

static const char *msc_text(const cz_usbdrive_status_t *s)
{
    if (!s->active)
        return "Off";
    switch (s->msc.state) {
    case CZ_MSC_WAITING: return "Waiting for the PC";
    case CZ_MSC_CONNECTED:
        if (s->msc.suspended)
            return "PC asleep / cable out?";
        return cz_time_us() - s->msc.last_io_us < 1500000 && s->msc.last_io_us ? "Transferring" : "Connected";
    case CZ_MSC_EJECTED: return "Ejected";
    case CZ_MSC_DISCONNECTED: return "Disconnected";
    case CZ_MSC_ERROR: return "USB error";
    default: return "Starting";
    }
}

/* ---- the other slot ----------------------------------------------------------------- */
/* Finding out what it holds means hashing both kernels, seconds on the device: a thread does it. */
static struct {
    cz_thread_t *thr;
    volatile bool stop, done;
    int result;
    cz_update_info_t info;
} scan;

static int scan_progress(void *ctx, int stage, int pct) { return scan.stop; }

static void scan_thread(void *arg)
{
    scan.result = cz_update_info_scan(&scan.info, scan_progress, NULL);
    scan.done = true;
}

/* The card is needed (USB drive, an update), or the app ends */
static void scan_stop(void)
{
    if (!scan.thr)
        return;
    scan.stop = true;
    cz_thread_join(scan.thr);
    scan.thr = NULL;
}

static void scan_take(void)
{
    if (!scan.thr || !scan.done)
        return;
    cz_thread_join(scan.thr);
    scan.thr = NULL;
    if (scan.result == 0)
        S.info = scan.info;
}

static void refresh(void)
{
    scan_stop();
    int r = cz_update_info(&S.info, false);
    S.have_info = r == 0 || S.info.build[0];
    S.have_pkg = cz_update_find(&S.pkg) == 1;
    if (r)
        return;                               /* no card, or the PC has it */
    scan.stop = scan.done = false;
    scan.thr = cz_thread_create("usb-scan", scan_thread, NULL, 0, CZ_PRIO_LOW);
}

/* "0.2" or "0.1 (af1197e6)" when the versions are equal */
static void ver_label(char *out, size_t n, const char *ver, const char *build, const char *other_ver)
{
    if (other_ver && !strcmp(ver, other_ver))
        snprintf(out, n, "%s (%.8s)", ver, build);
    else
        snprintf(out, n, "%s", ver);
}

/* ---- install ------------------------------------------------------------------------ */
static int job_progress(void *ctx, int stage, int pct)
{
    static const char *const names[] = { "Checking the update", "Writing the new version", "Verifying",
                                         "Done" };
    snprintf(S.job_msg, sizeof(S.job_msg), "%s... %d%%", names[stage & 3], pct);
    return 0;
}

static int install_job(void *arg)
{
    (void)arg;
    return cz_update_install(S.pkg.path, 0, job_progress, NULL, S.err, sizeof(S.err));
}

static void prompt_install(void)
{
    if (!S.have_pkg || S.in_dialog)
        return;
    S.in_dialog = true;
    char from[48], to[48], msg[256];
    ver_label(from, sizeof(from), S.info.version, S.info.build, S.pkg.version);
    ver_label(to, sizeof(to), S.pkg.version, S.pkg.build, S.info.version);
    if (!S.info.tryboot_ok) {
        snprintf(msg, sizeof(msg), "Update %s found, but it cannot be tried safely here: %s", to,
                 S.info.tryboot_why);
        ak_message("Software update", msg);
        S.in_dialog = false;
        return;
    }
    /* the dialog shows about 4 lines of 34 characters */
    snprintf(msg, sizeof(msg), "Update CardputerOS\n%s -> %s?\nIf the new version fails,\n%s comes back.", from,
             to, from);
    if (!ak_confirm("Software update", msg)) {
        S.in_dialog = false;
        return;
    }
    snprintf(S.job_msg, sizeof(S.job_msg), "Checking the update...");
    S.err[0] = 0;
    scan_stop();
    int r = ak_job_run("Software update", S.job_msg, install_job, NULL, 0);
    if (r < 0) {
        snprintf(msg, sizeof(msg), "Not installed: %s", S.err[0] ? S.err : cz_update_strerror(r));
        ak_message("Update failed", msg);
        refresh();
        S.in_dialog = false;
        return;
    }
    ak_busy("Software update", "Restarting into the new version...", -1, 0);
    cz_gfx_present();
    cz_sleep_ms(400);
    r = cz_update_reboot(S.err, sizeof(S.err));
    ak_message("Update failed", S.err);           /* only returns on error */
    refresh();
    S.in_dialog = false;
}

/* ---- USB drive -------------------------------------------------------------------------- */
static void start_drive(void)
{
    if (!cz_usbdrive_available()) {
        ak_message("USB drive", "No USB device port\n(USB device controller not found).");
        return;
    }
    if (!ak_confirm("Connect to PC",
                    "USB switch (left side): Slave,\ngreen light off. Right USB-C\nto the PC. The SD card becomes\nthe drive "
                    "CARDPUTER. Start?"))
        return;
    scan_stop();
    char err[128];
    if (cz_usbdrive_start(err, sizeof(err)) < 0)
        ak_message("USB drive", err);
}

/* stop with a warning if the PC still has the drive mounted */
static bool stop_drive(bool ask)
{
    cz_usbdrive_status_t s;
    cz_usbdrive_status(&s);
    if (!s.active)
        return true;
    if (ask && s.host_seen && s.msc.state == CZ_MSC_CONNECTED &&
        !ak_confirm("Stop USB drive?", "The PC has not ejected the\ndrive. Files may be lost.\nStop anyway?"))
        return false;
    cz_usbdrive_stop();
    return true;
}

/* the session ended (eject, cable, stop): card is back -> look for an update */
static void session_ended(const cz_usbdrive_status_t *s)
{
    refresh();
    if (s->remount) {
        ak_message("USB drive", "The SD card could not be\nmounted again. Restart\nthe device.");
        return;
    }
    if (S.have_pkg)
        prompt_install();
    else if (s->end_reason == CZ_USBDRIVE_END_EJECTED)
        ak_toast("SD card is back - no update file found");
}

/* ---- page ------------------------------------------------------------------------------- */
static void build(ak_page_t *p)
{
    cz_usbdrive_status_t s;
    cz_usbdrive_status(&s);
    if (S.was_active && !s.active && s.seq != S.end_seq && !S.in_dialog) {
        S.end_seq = s.seq;
        S.was_active = false;
        session_ended(&s);              /* may show dialogs: redraw the whole page */
        ak_page_invalidate(p);
        cz_usbdrive_status(&s);
    }
    S.was_active = s.active;

    ak_page_clear(p);
    scan_take();
    ak_row_t *r;
    char a[24], b[48];
    ak_row_add(p, AK_ROW_HEADER, R_H_USB, "USB DRIVE");
    r = ak_row_add(p, AK_ROW_INFO, R_STATE, "Status");
    ak_row_value(r, "%s", cz_usbdrive_available() ? msc_text(&s) : "No USB port");
    if (s.active) {
        r = ak_row_add(p, AK_ROW_INFO, R_READ, "PC read");
        ak_fmt_size(a, sizeof(a), s.msc.read_bytes);
        ak_row_value(r, "%s", a);
        r = ak_row_add(p, AK_ROW_INFO, R_WRITE, "PC wrote");
        ak_fmt_size(a, sizeof(a), s.msc.write_bytes);
        ak_row_value(r, "%s", a);
        r = ak_row_add(p, AK_ROW_ACTION, R_TOGGLE, "Stop USB drive");
        r->icon = AK_IC_STORAGE;
    } else {
        r = ak_row_add(p, AK_ROW_ACTION, R_TOGGLE, "Connect to PC");
        r->icon = AK_IC_STORAGE;
        r->disabled = !cz_usbdrive_available();
    }

    ak_row_add(p, AK_ROW_HEADER, R_H_UPD, "SOFTWARE UPDATE");
    if (!S.have_info)
        refresh();
    r = ak_row_add(p, AK_ROW_INFO, R_RUNNING, "This system");
    r->icon = AK_IC_INFO;
    if (S.info.slot == 'A' || S.info.slot == 'B')
        ak_row_value(r, "CardputerOS %s, slot %c", S.info.version, S.info.slot);
    else
        ak_row_value(r, "CardputerOS %s", S.info.version);
    r = ak_row_add(p, AK_ROW_INFO, R_BUILD, "Build");
    ak_row_value(r, "%s", S.info.build);
    if (S.info.trial) {
        r = ak_row_add(p, AK_ROW_INFO, R_TRIAL, "Update");
        ak_row_value(r, "trial boot - checking");
    } else if (S.info.state == CZ_UPD_FAILED) {
        r = ak_row_add(p, AK_ROW_INFO, R_TRIAL, "Last update");
        ak_row_value(r, "failed (%s)", S.info.state_version);
    }
    if (s.active) {
        r = ak_row_add(p, AK_ROW_INFO, R_PKG, "Update file");
        ak_row_value(r, "card is on the PC");
    } else if (S.have_pkg) {
        r = ak_row_add(p, AK_ROW_ACTION, R_INSTALL, "Install update");
        r->icon = AK_IC_PLUS;
        ver_label(b, sizeof(b), S.pkg.version, S.pkg.build, S.info.version);
        ak_row_value(r, "%s", b);
    } else {
        r = ak_row_add(p, AK_ROW_INFO, R_PKG, "Update file");
        ak_row_value(r, "none on the card");
    }
    if (S.info.other_valid && !S.info.trial && !s.active) {
        r = ak_row_add(p, AK_ROW_ACTION, R_ROLLBACK, "Previous version");
        r->icon = AK_IC_UP;
        ver_label(b, sizeof(b), S.info.other_version[0] ? S.info.other_version : "?", S.info.other_build,
                  S.info.version);
        ak_row_value(r, "%s, slot %c", b, S.info.other_slot);
    } else if (scan.thr && !S.info.trial && !s.active) {
        r = ak_row_add(p, AK_ROW_INFO, R_ROLLBACK, "Previous version");
        ak_row_value(r, "checking...");
    }
    r = ak_row_add(p, AK_ROW_NAV, R_HELP, "How to update");
    r->icon = AK_IC_INFO;
}

static const char help_text[] =
    "Update over USB from a PC:\n\n"
    "1. On the PC, get the update file cardputeros-<version>-update.czu (make release builds it).\n"
    "2. Set the USB switch on the left side of the Cardputer Zero to Slave (its green light goes off: the green light means USB hub / host mode) and connect the right USB-C port to the PC.\n"
    "3. Here: Connect to PC. The SD card appears on the PC as the drive CARDPUTER.\n"
    "4. Copy the .czu file onto it (or run python3 tools/usbupdate.py FILE.czu), then eject the "
    "drive on the PC.\n"
    "5. Confirm the update. The device writes the new version next to the old one and restarts "
    "into it once. When it runs properly for a few seconds it is kept; if it crashes or hangs, the "
    "watchdog restarts the old version automatically.\n\n"
    "Recovery from a PC: os.txt on the card selects the version (kernel=kernel8.img or "
    "kernel=kernel8b.img).";

static int rollback_job(void *arg) { return cz_update_rollback(S.err, sizeof(S.err)); }

static int on_enter(ak_page_t *p, ak_row_t *r)
{
    char msg[200];
    switch (r->id) {
    case R_TOGGLE: {
        cz_usbdrive_status_t s;
        cz_usbdrive_status(&s);
        if (s.active)
            stop_drive(true);
        else
            start_drive();
        cz_usbdrive_status(&s);
        S.was_active = s.active;
        S.end_seq = s.seq;
        if (!s.active)
            refresh();
        break;
    }
    case R_INSTALL:
        prompt_install();
        break;
    case R_ROLLBACK:
        snprintf(msg, sizeof(msg), "Go back to CardputerOS\n%s (%.8s, slot %c)?\nThe device restarts.",
                 S.info.other_version, S.info.other_build, S.info.other_slot);
        if (ak_confirm("Previous version", msg)) {
            S.err[0] = 0;
            if (ak_job_run("Previous version", "Checking it...", rollback_job, NULL, 0) < 0) {
                ak_message("Previous version", S.err);
            } else {
                ak_busy("Previous version", "Restarting...", -1, 0);
                cz_gfx_present();
                cz_sleep_ms(400);
                cz_reboot();
            }
        }
        break;
    case R_HELP:
        ak_text_screen("How to update", help_text);
        break;
    }
    return AK_STAY;
}

static bool on_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if (!ak_key_is_back(k))
        return false;
    cz_usbdrive_status_t s;
    cz_usbdrive_status(&s);
    if (s.active) {                           /* Esc stops the drive first */
        stop_drive(true);
        cz_usbdrive_status(&s);
        S.was_active = s.active;
        S.end_seq = s.seq;
        if (!s.active)
            session_ended(&s);
        ak_page_invalidate(p);
        *res = AK_STAY;
        return true;
    }
    *res = AK_BACK;
    return true;
}

static ak_page_t page = {
    .title = "USB",
    .hint = "Enter: select   Esc: back",
    .tick_ms = 400,
    .build = build,
    .on_enter = on_enter,
    .on_key = on_key,
};

static void usb_main(void *arg)
{
    memset(&S, 0, sizeof(S));
    cz_usbdrive_status_t s;
    cz_usbdrive_status(&s);
    S.was_active = s.active;
    S.end_seq = s.seq;
    refresh();
    if (arg && !strcmp((const char *)arg, "prompt") && S.have_pkg) {
        /* started at boot because an update file is on the card */
        cz_ui_set_title("USB");
        prompt_install();
    }
    ak_page_run(&page);
    scan_stop();
    stop_drive(false);                        /* HOME / quit: never leave the card exported */
}

CZ_APP(usb, .title = "USB", .icon = usb_app_icon, .glyph = 'U', .color = CZ_RGB(0, 150, 136),
       .main = usb_main, .order = 70);
