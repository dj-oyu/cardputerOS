/* `usbmsc` debug command: export a block device to a PC as a USB drive.
 * The user-facing flow (USB app, `usb` command, update install) lives in
 * services/update + apps/usb; this is the low-level tool.                  */
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/usb_udc.h>
#include <cz/usb_msc.h>
#include <stdlib.h>
#include <string.h>

static char unmounted_src[16];      /* source of /sd we unmounted ("" = none) */

static const char *state_name(cz_msc_state_t s)
{
    static const char *const n[] = { "off", "waiting for a host", "connected", "ejected by the host",
                                     "disconnected", "error" };
    return (unsigned)s < CZ_ARRAY_SIZE(n) ? n[s] : "?";
}

static const char *speed_name(int s)
{
    return s == CZ_USB_SPEED_HIGH ? "high speed (480M)" : s == CZ_USB_SPEED_FULL ? "full speed (12M)" :
           s == CZ_USB_SPEED_LOW ? "low speed" : "-";
}

static int sd_source(char *out, size_t n)
{
    cz_mount_info_t mi;
    for (int i = 0; cz_mount_get(i, &mi) == 0; i++) {
        if (!strcmp(mi.mountpoint, "/sd")) {
            strncpy(out, mi.source, n - 1);
            out[n - 1] = 0;
            return 0;
        }
    }
    return -CZ_ENOENT;
}

static int remount_sd(cz_tty_t *t)
{
    if (!unmounted_src[0] || cz_is_mounted("/sd"))
        return 0;
    int r = cz_mount("/sd", unmounted_src);
    if (r) {
        /* the PC may have repartitioned / reformatted: same order as boot */
        static const char *const cands[] = { "sd0p1", "sd0p2", "sd0p3", "sd0" };
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(cands) && r; i++)
            r = cz_mount("/sd", cands[i]);
    }
    if (r)
        cz_tty_printf(t, "usbmsc: cannot mount /sd again: %d\n", r);
    else
        cz_tty_printf(t, "usbmsc: /sd mounted again\n");
    unmounted_src[0] = 0;
    return r;
}

static void print_status(cz_tty_t *t)
{
    cz_msc_info_t mi;
    cz_udc_info_t ui;
    cz_usb_msc_info(&mi);
    int ur = cz_udc_info(&ui);
    cz_tty_printf(t, "state:      %s%s\n", state_name(mi.state), mi.read_only ? " (read-only)" : "");
    cz_tty_printf(t, "controller: %s%s%s%s\n", ur ? "none" : ui.driver,
                  !ur && ui.started ? ", started" : "", !ur && ui.configured ? ", configured" : "",
                  !ur && ui.suspended ? ", suspended" : "");
    cz_tty_printf(t, "speed:      %s\n", speed_name(mi.speed));
    cz_tty_printf(t, "medium:     %llu blocks (%llu MiB)%s\n", (unsigned long long)mi.blocks,
                  (unsigned long long)(mi.blocks >> 11), mi.prevent_removal ? ", removal prevented" : "");
    cz_tty_printf(t, "traffic:    %llu bytes read, %llu written, %u commands, %u errors\n",
                  (unsigned long long)mi.read_bytes, (unsigned long long)mi.write_bytes, mi.commands, mi.errors);
    if (!ur)
        cz_tty_printf(t, "bus:        address %u, %u resets, %u setups, in %llu / out %llu bytes\n",
                      ui.address, ui.resets, ui.setups, (unsigned long long)ui.in_bytes,
                      (unsigned long long)ui.out_bytes);
}

static int cmd_usbmsc(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    if (!strcmp(sub, "start")) {
        bool force = false, ro = false;
        const char *dev = "sd0";
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "-f"))
                force = true;
            else if (!strcmp(argv[i], "ro"))
                ro = true;
            else
                dev = argv[i];
        }
        if (!cz_udc_present()) {
            cz_tty_printf(t, "usbmsc: no USB device controller on this platform\n");
            return 1;
        }
        if (cz_is_mounted("/sd")) {
            if (!force) {
                cz_tty_printf(t, "usbmsc: /sd is mounted; `usbmsc start -f` syncs and unmounts it first\n");
                return 1;
            }
            char src[16];
            if (sd_source(src, sizeof(src)))
                src[0] = 0;
            cz_vfs_sync_all();
            int r = cz_umount("/sd");
            if (r) {
                cz_tty_printf(t, "usbmsc: cannot unmount /sd: %d%s\n", r,
                              r == -CZ_EBUSY ? " (files are open: stop the music player?)" : "");
                return 1;
            }
            strncpy(unmounted_src, src[0] ? src : "sd0p1", sizeof(unmounted_src) - 1);
            cz_tty_printf(t, "usbmsc: /sd unmounted\n");
        }
        int r = cz_usb_msc_start(dev, ro);
        if (r) {
            cz_tty_printf(t, "usbmsc: start failed: %d\n", r);
            remount_sd(t);
            return 1;
        }
        cz_tty_printf(t, "usbmsc: exporting %s%s - connect the PC (Slave switch position)\n", dev,
                      ro ? " read-only" : "");
        return 0;
    }
    if (!strcmp(sub, "stop")) {
        cz_usb_msc_stop();
        cz_tty_printf(t, "usbmsc: stopped\n");
        return remount_sd(t) ? 1 : 0;
    }
    if (!strcmp(sub, "status")) {
        print_status(t);
        return 0;
    }
    if (!strcmp(sub, "wait")) {        /* wait for the next state change (scripts) */
        cz_msc_info_t mi;
        cz_usb_msc_info(&mi);
        int ms = argc > 2 ? (int)strtol(argv[2], NULL, 10) * 1000 : 30000;
        int r = cz_usb_msc_wait(mi.state_seq, ms);
        cz_usb_msc_info(&mi);
        cz_tty_printf(t, "usbmsc: %s\n", r < 0 ? "timeout" : state_name(mi.state));
        return r < 0;
    }
    cz_tty_printf(t, "usage: usbmsc start [-f] [dev] [ro] | stop | status | wait [seconds]\n");
    return 1;
}
CZ_SHELL_CMD(usbmsc, "usbmsc start [-f] [dev] [ro]|stop|status - export the SD card over USB (debug)", cmd_usbmsc);
