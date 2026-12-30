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
 * (reads and hashes both kernels, up to 20 MB each: about 5 s on the device). */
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
/* cz_update_info(out, true) for a thread: cb (stage 0) sees the progress of each slot, non-zero stops
 * the scan and returns an error, without the fields of the other slot. */
int  cz_update_info_scan(cz_update_info_t *out, cz_update_progress_fn cb, void *ctx);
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

/* ---- online updates and apps (services/update/ota.c) --------------------------------
 * A release publishes an index (CZ_OTA_INDEX_NAME, "key = value" lines, made by
 * tools/mkupdate.py --index): the .czu package of the OS and the ELF apps, each
 * with its size and SHA-256.  The index comes over HTTPS (certificate checked);
 * every download must match its size and SHA-256 before it is used.  Source:
 * the setting update.url, else the GitHub releases of the repository the build
 * came from (stamped by tools/build.py, cz_update_repo()). */
#define CZ_OTA_INDEX_NAME "cardputeros-index.txt"
#define CZ_OTA_MAX_APPS   32
enum { CZ_OTA_APP_NEW = 0, CZ_OTA_APP_INSTALLED, CZ_OTA_APP_UPDATE, CZ_OTA_APP_INCOMPATIBLE };
typedef struct {
    char id[24];               /* "hello"                                             */
    char title[32];
    char file[96];             /* name next to the index, or an http(s) URL          */
    u64  size;
    u8   sha256[32];
    int  abi;                  /* CZ_ELF_ABI the app was built for                    */
    int  state;                /* CZ_OTA_APP_* (filled by cz_ota_check)              */
} cz_ota_app_t;
typedef struct {
    char url[256];             /* where the index came from                          */
    bool os_valid;             /* the index offers an OS package                     */
    bool os_new;               /* ... and its build is not the running one           */
    char version[33], build[17], file[96];
    u64  size, time;           /* time: unix seconds the package was made            */
    u8   sha256[32];
    int  napps;
    cz_ota_app_t apps[CZ_OTA_MAX_APPS];
} cz_ota_index_t;
/* "owner/repo" of the GitHub repository the build came from, "" if unknown. */
const char *cz_update_repo(void);
/* The index URL (setting update.url, else from cz_update_repo()), "" if none. */
const char *cz_ota_url(char *buf, size_t n);
/* Fetch and parse the index, and compare it with the running build and the
 * apps in /sd/apps.  0 or <0 (text in errbuf). */
int  cz_ota_check(cz_ota_index_t *ix, char *errbuf, size_t errlen);
/* Download the OS package into /sd/update (checked); its path into path. */
int  cz_ota_fetch_os(const cz_ota_index_t *ix, char *path, size_t pathlen, cz_update_progress_fn cb,
                     void *ctx, char *errbuf, size_t errlen);
/* Download app i into /sd/apps (checked) and rescan the apps. */
int  cz_ota_install_app(cz_ota_index_t *ix, int i, cz_update_progress_fn cb, void *ctx,
                        char *errbuf, size_t errlen);
/* Delete app i's file from /sd/apps and rescan. */
int  cz_ota_remove_app(cz_ota_index_t *ix, int i, char *errbuf, size_t errlen);
/* Parse index text (portable; the host tests use it).  0 or <0 (text in errbuf). */
int  cz_ota_parse(const char *text, size_t len, cz_ota_index_t *ix, char *errbuf, size_t errlen);
/* The URL of a file named in the index (relative to the index URL). */
int  cz_ota_file_url(const char *index_url, const char *file, char *out, size_t n);
/* The local file name of an index entry (its last path component); false if unsafe. */
bool cz_ota_local_name(const char *file, char *out, size_t n);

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
