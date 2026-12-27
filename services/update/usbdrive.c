/* USB drive session: export the SD card to a PC (USB mass storage, cz/usb_msc.h)
 * and mount it again afterwards.  Used by the USB app and the `usb drive`
 * shell command.
 *
 * While the card is exported /sd is unmounted: nothing in CardputerOS may
 * touch the block device (the PC owns the FAT).  Background writers cope:
 * the settings store only saves while /sd is mounted (and re-reads the file
 * after the session), music is stopped first, sshd / Files / the shell get
 * "not found" errors until the remount.                                    */
#include "upd_priv.h"
#include <cz/hal.h>
#include <cz/services.h>
#include <cz/fs_settings.h>
#include <string.h>
#include <stdio.h>

#define TAG "usbdrive"
#define EJECT_GRACE_MS 300

/* services/usb is developed in parallel: weak fallbacks (the real ones
 * override these at link time).  Without them: "no USB port". */
CZ_WEAK int  cz_usb_msc_start(const char *blockdev, bool read_only) { return -CZ_ENODEV; }
CZ_WEAK void cz_usb_msc_stop(void) {}
CZ_WEAK int  cz_usb_msc_info(cz_msc_info_t *out)
{
    memset(out, 0, sizeof(*out));
    return -CZ_ENODEV;
}
CZ_WEAK int  cz_usb_msc_wait(u32 seen, int timeout_ms)
{
    cz_sleep_ms(timeout_ms < 0 ? 1000 : (u32)timeout_ms);
    return -CZ_ETIMEDOUT;
}
CZ_WEAK bool cz_udc_present(void) { return false; }

static cz_mutex_t lock = CZ_MUTEX_INIT(lock);
static cz_waitq_t wq = CZ_WAITQ_INIT(wq);
static cz_usbdrive_status_t g;
static volatile bool active;
static volatile bool monitor_running;

bool upd_usbdrive_active(void) { return active; }
bool cz_usbdrive_available(void) { return cz_udc_present(); }

static void changed(void)
{
    g.seq++;
    cz_waitq_wake_all(&wq);
}

static int remount(void)
{
    if (UPD_HAVE(cz_sd_cache_flush))
        cz_sd_cache_flush();             /* the PC wrote behind the FS's back */
    static const char *const cands[] = { "sd0p1", "sd0p2", "sd0p3", "sd0" };
    int r = -CZ_ENODEV;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(cands) && r; i++) {
        cz_blockdev_t *d = cz_blockdev_find(cands[i]);
        if (d && d->num_blocks)
            r = cz_mount(UPD_SD, cands[i]);
    }
    if (r)
        CZ_LOGE(TAG, "cannot mount the SD card again: %d", r);
    else if (UPD_HAVE(cz_settings_reload))
        cz_settings_reload();            /* the PC may have edited settings.ini */
    return r;
}

/* end the session (lock held) */
static int end_session(int reason)
{
    if (!active)
        return g.remount;
    cz_usb_msc_stop();
    active = false;
    g.active = false;
    g.end_reason = reason;
    g.remount = remount();
    if (UPD_HAVE(cz_pm_release))
        cz_pm_release(CZ_PM_HOLD_CPU);
    static const char *const why[] = { "", "ejected by the PC", "cable disconnected", "stopped", "USB error" };
    CZ_LOGI(TAG, "session ended (%s): read %llu KiB, written %llu KiB; /sd %s", why[reason],
            (unsigned long long)(g.read_bytes >> 10), (unsigned long long)(g.write_bytes >> 10),
            g.remount ? "NOT mounted" : "mounted");
    changed();
    if (!g.remount)
        upd_after_remount();
    return g.remount;
}

static void monitor(void *arg)
{
    (void)arg;
    u32 seen = 0;
    while (active) {
        int r = cz_usb_msc_wait(seen, 500);
        cz_mutex_lock(&lock);
        if (!active) {
            cz_mutex_unlock(&lock);
            break;
        }
        cz_msc_info_t mi;
        if (cz_usb_msc_info(&mi) == 0) {
            bool news = mi.state_seq != seen || mi.read_bytes != g.msc.read_bytes ||
                        mi.write_bytes != g.msc.write_bytes;
            seen = mi.state_seq;
            g.msc = mi;
            g.read_bytes = mi.read_bytes;
            g.write_bytes = mi.write_bytes;
            if (mi.state == CZ_MSC_CONNECTED && !g.host_seen) {
                g.host_seen = true;
                CZ_LOGI(TAG, "PC connected (%llu blocks exported)", (unsigned long long)mi.blocks);
            }
            if (news)
                changed();
            if (mi.state == CZ_MSC_EJECTED) {
                /* the state changes while the START STOP UNIT command is still
                 * being answered: let its status (CSW) reach the PC before
                 * disconnecting, or the PC reports a failed eject */
                cz_mutex_unlock(&lock);
                cz_sleep_ms(EJECT_GRACE_MS);
                cz_mutex_lock(&lock);
                if (active && cz_usb_msc_info(&mi) == 0 && mi.state == CZ_MSC_EJECTED)
                    end_session(CZ_USBDRIVE_END_EJECTED);
            } else if (mi.state == CZ_MSC_DISCONNECTED)
                end_session(CZ_USBDRIVE_END_DISCONNECTED);
            else if (mi.state == CZ_MSC_ERROR)
                end_session(CZ_USBDRIVE_END_ERROR);
        }
        cz_mutex_unlock(&lock);
        (void)r;
    }
    monitor_running = false;
}

int cz_usbdrive_start(char *err, size_t errlen)
{
    cz_mutex_lock(&lock);
    int r = 0;
    if (active) {
        r = -CZ_EBUSY;
        snprintf(err, errlen, "the USB drive is already on");
        goto out;
    }
    if (!cz_udc_present()) {
        r = -CZ_ENODEV;
        snprintf(err, errlen, "this system has no USB device port");
        goto out;
    }
    if (!cz_blockdev_find("sd0")) {
        r = -CZ_ENODEV;
        snprintf(err, errlen, "no SD card");
        goto out;
    }
    while (monitor_running)              /* previous session's thread */
        cz_sleep_ms(20);
    /* release the card: music, settings, open files */
    if (UPD_HAVE(cz_player_stop))
        cz_player_stop();
    if (cz_is_mounted(UPD_SD)) {
        if (UPD_HAVE(cz_settings_dirty) && cz_settings_dirty())
            cz_settings_save();
        cz_vfs_sync_all();
        r = cz_umount(UPD_SD);
        for (int i = 0; r == -CZ_EBUSY && i < 20; i++) {
            cz_sleep_ms(100);            /* a writer may be closing its file */
            cz_vfs_sync_all();
            r = cz_umount(UPD_SD);
        }
        if (r < 0) {
            int open = 0;
            cz_mount_info_t mi;
            for (int i = 0; cz_mount_get(i, &mi) == 0; i++)
                if (!strcmp(mi.mountpoint, UPD_SD))
                    open = mi.open_files;
            if (r == -CZ_EBUSY)
                snprintf(err, errlen, "%d file(s) on the SD card are still open: close them and retry", open);
            else
                snprintf(err, errlen, "cannot unmount the SD card (%d)", r);
            goto out;
        }
    }
    memset(&g.msc, 0, sizeof(g.msc));
    g.host_seen = false;
    g.end_reason = CZ_USBDRIVE_END_NONE;
    g.remount = 0;
    g.read_bytes = g.write_bytes = 0;
    r = cz_usb_msc_start("sd0", false);
    if (r < 0) {
        snprintf(err, errlen, r == -CZ_ENODEV ? "no USB device port" : "USB start failed (%d)", r);
        remount();
        goto out;
    }
    active = true;
    g.active = true;
    if (UPD_HAVE(cz_pm_hold))
        cz_pm_hold(CZ_PM_HOLD_CPU);
    monitor_running = true;
    if (!cz_thread_create("usbdrive", monitor, NULL, 8 * 1024, CZ_PRIO_NORMAL)) {
        monitor_running = false;
        end_session(CZ_USBDRIVE_END_ERROR);
        r = -CZ_ENOMEM;
        snprintf(err, errlen, "out of memory");
        goto out;
    }
    CZ_LOGI(TAG, "SD card exported over USB (waiting for the PC)");
    changed();
out:
    cz_mutex_unlock(&lock);
    return r;
}

int cz_usbdrive_stop(void)
{
    cz_mutex_lock(&lock);
    int r = end_session(CZ_USBDRIVE_END_STOPPED);
    cz_mutex_unlock(&lock);
    return r;
}

void cz_usbdrive_status(cz_usbdrive_status_t *out)
{
    *out = g;
    out->active = active;
    if (active)
        cz_usb_msc_info(&out->msc);
}

int cz_usbdrive_wait(u32 seen, int timeout_ms)
{
    int r = cz_wait_event(&wq, g.seq != seen, timeout_ms);
    return r < 0 ? r : (int)g.seq;
}
