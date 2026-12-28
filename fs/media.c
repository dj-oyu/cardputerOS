/* The removable SD card: which partition becomes /sd, what happens when the
 * card is pulled out, put back or exchanged, `sd` command.  (owner: fs/)
 *
 * There is no card detect line, so nothing here waits for a card on a timer:
 *   - the driver finds the card missing when a command stays unanswered and
 *     bumps cz_sd_media_gen().  From then on the mount counts as gone (vfs.c),
 *     and the "sdmedia" thread, woken by the driver, tidies up and tells the
 *     user.  It looks for a card once, right then (a bad contact, a quick
 *     exchange);
 *   - a card is looked for when something opens a path below /sd (rate
 *     limited), when the display wakes, and on `sd mount` / cz_sd_mount().
 *     Waking also asks a mounted card whether it is still there.
 *
 * Lock order: VFS, then the SD driver.  The settings are saved without the VFS
 * lock held.                                                                */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/fs_sd.h>
#include <cz/fs_settings.h>
#include <cz/services.h>
#include <cz/power_pm.h>
#include <cz/elfapp.h>
#include <cz/usb_msc.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <string.h>
#include <stdlib.h>
#include "fs_priv.h"

#define TAG "sd"
#define MP  "/sd"
#define PROBE_MIN_MS   2000         /* between two looks into an empty slot */
#define PROBE_MAX_MS   60000        /* without the user doing anything      */
#define RETRY_MS       500          /* after a removal: the one look        */

#ifndef CZ_HOST_TEST
/* services/usb and services/player may be missing in a reduced build */
#pragma weak cz_usb_msc_info
#pragma weak cz_player_status
#pragma weak cz_player_stop
#pragma weak cz_pm_add_listener
#endif
#define HAVE(fn) ((uintptr_t)(fn) != 0)

enum { EV_LOST = 1, EV_MOUNTED = 2, EV_WAKE = 4 };

static cz_sem_t sem;
static volatile u32 events;
static bool started;
static bool ejected;                /* by cz_sd_eject: do not mount by itself */
static u64  probe_ms;               /* last look into the empty slot          */
static u32  backoff_ms = PROBE_MIN_MS;

static void post(u32 ev)
{
    cz_irqflags_t f = cz_irq_save();
    events |= ev;
    cz_irq_restore(f);
    if (started)
        cz_sem_post(&sem);
}

static bool card_present(void)
{
    cz_sd_info_t i;
    return cz_sd_info(&i) == 0;
}

/* A PC has the card (USB drive): it is not ours to mount. */
static bool exported(void)
{
    cz_msc_info_t mi;
    return HAVE(cz_usb_msc_info) && cz_usb_msc_info(&mi) == 0 && mi.state != CZ_MSC_OFF;
}

bool cz__is_sd_path(const char *norm)
{
    return strncmp(norm, MP, 3) == 0 && (norm[3] == 0 || norm[3] == '/');
}

int cz_sd_state(void)
{
    if (cz_is_mounted(MP))
        return CZ_SD_ST_MOUNTED;
    if (!card_present())
        return CZ_SD_ST_NONE;
    return ejected ? CZ_SD_ST_EJECTED : CZ_SD_ST_UNMOUNTED;
}

/* ---------------------------------------------------------------- choosing */
static bool have(const char *path, bool dir)
{
    cz_stat_t st;
    return cz_stat(path, &st) == 0 && st.is_dir == dir;
}

/* How much of CardputerOS is on what is mounted at /sd. */
static int marks(void)
{
    return (have(MP "/system", true) ? 2 : 0) + (have(MP "/kernel8.img", false) ? 1 : 0);
}

static int mount_dev(const char *name)
{
    cz_blockdev_t *d = cz_blockdev_find(name);
    return d && d->num_blocks ? cz__fat_mount(MP, d) : -CZ_ENODEV;
}

/* Mount the best partition of the card (VFS lock held, /sd free).  With one
 * partition that is one mount; with more, each is looked into (reading only). */
static int pick(void)
{
    cz_sd_partition_t p;
    char best[16] = "";
    int best_score = -1, r = -CZ_ENODEV, n = 0;
    while (cz_sd_partition(n, &p) == 0)
        n++;
    for (int i = 0; cz_sd_partition(i, &p) == 0; i++) {
        int m = mount_dev(p.name);
        if (m) {
            if (r == -CZ_ENODEV)
                r = m;
            continue;
        }
        if (n == 1)
            return 0;
        int score = marks() * 4 + (p.esp ? 0 : p.fat_type ? 2 : 1);
        if (score >= 3 * 4)
            return 0;                         /* everything is there: this one */
        cz_umount(MP);
        if (score > best_score) {
            best_score = score;
            strlcpy(best, p.name, sizeof(best));
        }
    }
    if (best[0])
        return mount_dev(best);
    int w = mount_dev("sd0");                 /* no table, or nothing usable in it */
    return w == 0 ? 0 : r;
}

static int do_mount(const char *part, bool probe)
{
    int r;
    cz__vfs_lock();
    if (cz_is_mounted(MP)) {
        r = 0;
    } else if (exported()) {
        r = -CZ_EBUSY;
    } else {
        cz_umount(MP);                        /* one whose card is gone */
        /* before a probe, make sure that the card we know is the one in the slot */
        r = card_present() && (!probe || cz_sd_check(0) == 0) ? 0 : -CZ_ENODEV;
        if (r && probe) {
            r = cz_sd_reinit(CZ_SD_CTRL_NONE) ? -CZ_ENODEV : 0;
            probe_ms = cz_time_ms();
        }
        if (r == 0)
            r = part ? mount_dev(part) : pick();
        if (r == 0) {
            ejected = false;
            backoff_ms = PROBE_MIN_MS;
            post(EV_MOUNTED);
        }
    }
    cz__vfs_unlock();
    return r;
}

int cz_sd_mount(const char *part) { return do_mount(part, true); }

int cz__media_mount(cz_blockdev_t *hint)
{
    cz__vfs_lock();
    int r;
    if (cz_is_mounted(MP)) {
        r = -CZ_EBUSY;
    } else {
        cz_umount(MP);
        cz_sd_partition_t p;
        /* a device the card layer does not know (tests): take it as it is */
        r = cz_sd_partition(0, &p) == 0 ? pick() : cz__fat_mount(MP, hint);
        if (r == 0) {
            ejected = false;
            post(EV_MOUNTED);
        }
    }
    cz__vfs_unlock();
    return r;
}

/* Something resolves a path below /sd and nothing is mounted (VFS lock held). */
int cz__media_access(void)
{
    if (!started || card_present() || exported())
        return -CZ_ENODEV;                    /* ejected, no file system, lent out */
    u64 since = cz_time_ms() - probe_ms;
    bool user = cz_input_last_activity_ms() > probe_ms;
    if (since < PROBE_MIN_MS || (!user && since < backoff_ms))
        return -CZ_ENODEV;
    int r = do_mount(NULL, true);
    if (r)
        backoff_ms = user ? PROBE_MIN_MS : CZ_MIN(backoff_ms * 2, (u32)PROBE_MAX_MS);
    return r;
}

/* ---------------------------------------------------------------- ejecting */
static void stop_player(void)
{
    if (!HAVE(cz_player_status) || !HAVE(cz_player_stop))
        return;
    static cz_player_status_t st;             /* large; only these threads */
    cz_player_status(&st);
    if (cz__is_sd_path(st.path))
        cz_player_stop();
}

int cz_sd_eject(bool force)
{
    if (exported())
        return -CZ_EBUSY;
    if (!cz_is_mounted(MP)) {
        if (!card_present())
            return -CZ_ENODEV;
        ejected = true;
        return 0;
    }
    stop_player();
    if (cz_settings_dirty())
        cz_settings_save();                   /* -CZ_EPERM on another card */
    int r = -CZ_EBUSY;
    for (int i = 0; i < 20 && r == -CZ_EBUSY; i++) {
        if (i)
            cz_sleep_ms(100);                 /* a writer may be closing its file */
        cz_vfs_sync_all();
        r = cz_umount(MP);
    }
    if (r == -CZ_EBUSY && force) {
        cz__vfs_lock();
        cz_vfs_sync_all();
        r = cz_umount_detach(MP);
        cz__vfs_unlock();
    }
    if (r)
        return r;
    ejected = true;
    cz_elfapp_scan();                         /* its apps leave the launcher */
    cz_ui_request_redraw();
    CZ_LOGI(TAG, "ejected: the card can be pulled out");
    return 0;
}

/* ---------------------------------------------------------------- the thread */
static bool lost_ejected;           /* it was ejected before it was pulled: no news */

static void on_removed(void)
{
    lost_ejected = ejected;
    post(EV_LOST);
}

static void on_power(int from, int to)
{
    if (from == CZ_PM_SLEEP && to != CZ_PM_SLEEP)
        post(EV_WAKE);
}

/* Returns true if a card is there again already, after one was pulled that was in use. */
static bool lost(void)
{
    bool quiet = lost_ejected;
    ejected = false;
    cz__vfs_lock();
    if (!cz_is_mounted(MP))                   /* unless an access found a new one already */
        cz_umount(MP);
    cz__vfs_unlock();
    stop_player();
    cz_elfapp_scan();
    if (exported())
        return false;
    cz_sleep_ms(RETRY_MS);
    if (do_mount(NULL, true) == 0)
        return !quiet;
    if (!quiet)
        cz_ui_notify("SD card removed", "Files that were open on it are closed.");
    cz_ui_request_redraw();                   /* the foreground app shows that it is gone */
    return false;
}

static bool was_out, bounced;          /* for the messages */
static u32  told_gen;

/* What the thread does each time it is woken. */
static void step(void)
{
    cz_irqflags_t f = cz_irq_save();
    u32 ev = events;
    events = 0;
    cz_irq_restore(f);
    if ((ev & EV_WAKE) && !exported()) {
        if (card_present())
            cz_sd_check(0);                   /* posts EV_LOST if it is gone */
        if (!card_present() && !(events & EV_LOST))
            do_mount(NULL, true);
    }
    if (ev & EV_LOST) {
        was_out = true;
        bounced = lost();
    }
    if ((ev & EV_MOUNTED) && cz_is_mounted(MP)) {
        bool same = cz__settings_mounted();
        u32 gen = cz_sd_media_gen();
        cz_elfapp_scan();
        cz_ui_request_redraw();
        if (gen != told_gen && was_out)
            cz_ui_notify("SD card mounted", !same ? "Another card: settings are not saved on it."
                         : bounced ? "It was out for a moment: open files were closed." : "Ready to use.");
        told_gen = gen;
        was_out = bounced = false;
    }
}

static void sdmedia(void *arg)
{
    (void)arg;
    for (;;) {
        cz_sem_wait(&sem, -1);
        step();
    }
}

void cz__media_start(void)
{
    if (started)
        return;
    cz_sem_init(&sem, 0);
    events = 0;
    bool had = cz_is_mounted(MP);                  /* the boot card needs no message */
    was_out = !had;
    told_gen = had ? cz_sd_media_gen() : 0;
    probe_ms = cz_time_ms();
    cz_sd_on_removed(on_removed);
    if (HAVE(cz_pm_add_listener))
        cz_pm_add_listener(on_power);
    started = cz_thread_create("sdmedia", sdmedia, NULL, 16 * 1024, CZ_PRIO_NORMAL) != NULL;
}

/* ---------------------------------------------------------------- shell */
static int sd_status(cz_tty_t *t)
{
    static const char *const names[] = { "no card", "mounted", "ejected: the card can be pulled out", "not mounted" };
    int st = cz_sd_state();
    cz_tty_printf(t, "state:  %s%s\n", names[st], exported() ? " (a PC has it over USB)" : "");
    cz_sd_info_t i;
    if (cz_sd_info(&i))
        return 0;
    cz_tty_printf(t, "card:   %.5s, serial %08x, %llu MiB, partition table: %s\n", i.product, (unsigned)i.serial,
                  (unsigned long long)(i.blocks >> 11), cz_sd_table_name());
    cz_mount_info_t mi = { .source = "" };
    for (int k = 0; cz_mount_get(k, &mi) == 0 && strcmp(mi.mountpoint, MP); k++)
        mi.source[0] = 0;
    cz_sd_partition_t p;
    for (int k = 0; cz_sd_partition(k, &p) == 0; k++)
        cz_tty_printf(t, "  %-7s %8llu MiB%s%s\n", p.name, (unsigned long long)(p.blocks >> 11),
                      p.esp ? "  EFI system" : "", !strcmp(mi.source, p.name) ? "  /sd" : "");
    if (st == CZ_SD_ST_MOUNTED && mi.source[0])
        cz_tty_printf(t, "/sd:    %s on %s%s%s%s, %d open\n", mi.fstype, mi.source, mi.label[0] ? ", label " : "",
                      mi.label, cz_sd_is_home() ? "" : ", not the card the settings came from", mi.open_files);
    return 0;
}

static int cmd_sd(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!strcmp(sub, "status"))
        return sd_status(t);
    if (!strcmp(sub, "eject")) {
        int r = cz_sd_eject(argc > 2 && !strcmp(argv[2], "-f"));
        if (r == 0)
            cz_tty_printf(t, "ejected: the card can be pulled out (`sd mount` to use it again)\n");
        else if (r == -CZ_EBUSY)
            cz_tty_printf(t, exported() ? "sd: a PC has the card over USB\n"
                          : "sd: files are open on the card (`sd eject -f` closes them)\n");
        else
            cz_tty_printf(t, r == -CZ_ENODEV ? "sd: no card\n" : "sd: eject failed (%d)\n", r);
        return r ? 1 : 0;
    }
    if (!strcmp(sub, "mount")) {
        if (cz_is_mounted(MP)) {
            cz_tty_printf(t, "/sd is mounted already\n");
            return 0;
        }
        int r = cz_sd_mount(argc > 2 ? argv[2] : NULL);
        if (r == 0)
            cz_tty_printf(t, "/sd mounted\n");
        else if (r == -CZ_EBUSY)
            cz_tty_printf(t, "sd: a PC has the card over USB\n");
        else
            cz_tty_printf(t, card_present() ? "sd: no FAT or exFAT file system (%d)\n" : "sd: no card (%d)\n", r);
        return r ? 1 : 0;
    }
    cz_tty_printf(t, "usage: sd [status] | eject [-f] | mount [sd0pN]\n");
    return 2;
}
CZ_SHELL_CMD(sd, "sd [status | eject [-f] | mount [sd0pN]] - the SD card: state, take it out, use it", cmd_sd);

#ifdef CZ_HOST_TEST
/* the thread's work, done by the test */
int cz__media_pending(void) { return events; }
void cz__media_step(void) { step(); }
#endif
