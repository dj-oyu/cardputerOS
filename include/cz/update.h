/* OS updates over USB with A/B kernel slots and a tryboot trial boot
 * (owner: services/update).  Design and package format: docs/modules/update.md.
 *
 *   slot A = /sd/kernel8.img, slot B = /sd/kernel8b.img
 *   /sd/os.txt (64 bytes, included at the end of config.txt) selects the slot
 *   /sd/tryboot.txt = config.txt for the one-shot trial boot of a new kernel
 *   /sd/system/update/state.ini = updater state (trial / committed / failed)
 *
 * USB drive: the SD card is exported to a PC as a USB mass storage device
 * (cz/usb_msc.h) while /sd is unmounted; the user copies a .czu package onto
 * it, ejects, and the package is installed into the inactive slot.        */
#pragma once
#include <cz/types.h>
#include <cz/usb_msc.h>

/* ---- build identity ---------------------------------------------------------- */
/* 16 lowercase hex digits, unique per link (tools/build.py stamps the
 * "CZBUILDID=" marker), "0000000000000000" if the image was not stamped.     */
const char *cz_build_id(void);
/* "0.1" (the number after "CardputerOS " in cz_version_string). */
const char *cz_os_version(void);

/* ---- updater state ------------------------------------------------------------- */
enum { CZ_UPD_NONE = 0, CZ_UPD_TRIAL, CZ_UPD_COMMITTED, CZ_UPD_FAILED, CZ_UPD_ROLLEDBACK };

typedef struct {
    char version[33];          /* running OS: "0.1"                                  */
    char build[17];            /* running build id                                   */
    char slot;                 /* running slot 'A' / 'B', '?' unknown                */
    char os_slot;              /* slot selected by os.txt ('A' when missing)          */
    bool trial;                /* this boot is an uncommitted trial of a new kernel   */
    bool other_valid;          /* the other slot holds a bootable CardputerOS kernel  */
    char other_slot;
    char other_version[33], other_build[17];
    /* state.ini */
    int  state;                /* CZ_UPD_*                                           */
    char state_slot;
    char state_version[33], state_build[17];
    char prev_version[33], prev_build[17];
    char reason[64];           /* failure reason                                     */
    int  tries;
    /* fail-safe trial boots */
    bool tryboot_ok;           /* firmware tryboot available (mailbox / emulator)    */
    char tryboot_why[64];      /* why not                                            */
} cz_update_info_t;
/* Slot zero selects this boot, including a trial before os.txt changes. */
const char *cz_update_probe_path(char slot);
/* Fill *out.  scan_slots = also read both slot files to find their build ids
 * (reads ~1 MB each from the card; set for `update status` / rollback). */
int  cz_update_info(cz_update_info_t *out, bool scan_slots);
const char *cz_update_state_name(int state);

/* ---- packages (.czu) ------------------------------------------------------------- */
typedef struct {
    char path[160];
    char version[33];
    char version_full[57];
    char build[17];
    u64  image_size;
    i64  created;              /* unix seconds (tools/mkupdate.py)                   */
    int  err;                  /* 0 = header valid, else CZU_ERR_* (see update docs)  */
} cz_update_pkg_t;
#define CZ_UPDATE_MAX_PKGS 8
/* Look for /sd/ *.czu and /sd/update/ *.czu (header check only).  Returns the
 * number found (also invalid ones, err != 0). */
int  cz_update_scan(cz_update_pkg_t *out, int max);
/* The package to offer: newest valid one that is not the running build and
 * not a build that already failed its trial.  Returns 1 and fills *out, or 0. */
int  cz_update_find(cz_update_pkg_t *out);
const char *cz_update_strerror(int err);       /* CZU_ERR_* / -CZ_E* -> text */

/* ---- install / commit / rollback ---------------------------------------------------- */
enum { CZ_UPD_STAGE_CHECK = 0, CZ_UPD_STAGE_WRITE = 1, CZ_UPD_STAGE_VERIFY = 2, CZ_UPD_STAGE_FINISH = 3 };
/* Progress callback (installer thread): return non-zero to abort (only
 * before the new state is written). */
typedef int (*cz_update_progress_fn)(void *ctx, int stage, int pct);
#define CZ_UPDATE_F_NO_TRYBOOT 1   /* switch os.txt directly (not fail-safe)        */
/* Verify the package, write its kernel into the inactive slot, read it back,
 * prepare the trial boot (tryboot.txt) and record state=trial.  Does not
 * reboot.  0 or <0 (err text in errbuf). */
int  cz_update_install(const char *pkg, int flags, cz_update_progress_fn cb, void *ctx,
                       char *errbuf, size_t errlen);
/* Reboot into the installed kernel (tryboot trial boot, or a normal reboot
 * after CZ_UPDATE_F_NO_TRYBOOT).  Returns only on error. */
int  cz_update_reboot(char *errbuf, size_t errlen);
/* Commit the running trial now (normally automatic after a healthy boot). */
int  cz_update_commit(char *errbuf, size_t errlen);
/* Select the other slot in os.txt (if it holds a valid kernel).  The caller
 * then reboots (cz_reboot). */
int  cz_update_rollback(char *errbuf, size_t errlen);

/* ---- USB drive session (SD card -> PC) ------------------------------------------- */
enum { CZ_USBDRIVE_END_NONE = 0, CZ_USBDRIVE_END_EJECTED, CZ_USBDRIVE_END_DISCONNECTED,
       CZ_USBDRIVE_END_STOPPED, CZ_USBDRIVE_END_ERROR };
typedef struct {
    bool active;               /* the card is exported right now (/sd unmounted)     */
    bool host_seen;            /* a PC configured the device during this session     */
    cz_msc_info_t msc;         /* live counters / state (valid while active)        */
    int  end_reason;           /* CZ_USBDRIVE_END_* of the last session              */
    int  remount;              /* cz_mount() result after the last session           */
    u64  read_bytes, write_bytes;   /* totals of the last / current session         */
    u32  seq;                  /* ++ on every change                                */
} cz_usbdrive_status_t;
/* Stop music, save settings, sync and unmount /sd, then export "sd0".
 * 0, -CZ_ENODEV (no USB device port / no card), -CZ_EBUSY (files open). */
int  cz_usbdrive_start(char *errbuf, size_t errlen);
/* Disconnect from the PC and mount /sd again (also automatic when the PC
 * ejects the drive or the cable is pulled).  Returns the mount result. */
int  cz_usbdrive_stop(void);
void cz_usbdrive_status(cz_usbdrive_status_t *out);
/* Wait until status.seq != seen (or timeout).  Returns the new seq or -CZ_ETIMEDOUT. */
int  cz_usbdrive_wait(u32 seen, int timeout_ms);
bool cz_usbdrive_available(void);   /* a USB device controller exists */

/* ---- multiboot (CardputerOS <-> slim Linux via one-shot tryboot) -------- */
typedef struct {
    bool linux_cfg_ok;         /* /sd/linux.txt exists and is non-empty       */
    bool linux_kernel_ok;      /* /sd/linux/kernel8.img exists                */
    bool tryboot_ok;           /* firmware tryboot available                  */
    bool trial_pending;        /* CardputerOS A/B trial boot not yet committed*/
    char why[64];
} cz_multiboot_info_t;
int  cz_multiboot_info(cz_multiboot_info_t *out);
/* Copy /sd/linux.txt -> /sd/tryboot.txt (never touching os.txt or config.txt),
 * arm the firmware's one-shot tryboot flag, and reboot into Linux.
 * Returns <0 on error; does not return on success. */
int  cz_boot_linux(char *errbuf, size_t errlen);
