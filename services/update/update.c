/* Fail-safe OS updates: A/B kernel slots, tryboot trial boot, commit,
 * rollback, package discovery (owner: services/update).
 *
 *   slot A = /sd/kernel8.img     slot B = /sd/kernel8b.img
 *   /sd/os.txt      64 bytes, "kernel=<slot file>", included by config.txt;
 *                   rewritten in place (same size: one data sector)
 *   /sd/tryboot.txt config for ONE trial boot after a tryboot reboot
 *   /sd/system/update/state.ini   trial / committed / failed / rolledback
 *
 * Install: verify package -> write kernel and optional compiler to inactive slot ->
 * read back + verify -> tryboot.txt -> state=trial -> sync -> set the
 * firmware's one-shot tryboot flag -> reboot.  The firmware boots
 * tryboot.txt once (new slot); any crash / hang / power cycle boots
 * config.txt again (old slot).  The new kernel sees state=trial with its own
 * build id, runs under the PM watchdog and commits (os.txt -> new slot)
 * once it is healthy.  The old kernel seeing state=trial knows the trial
 * failed.  See docs/modules/update.md.                                     */
#include "upd_priv.h"
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/services.h>
#include <cz/pv.h>
#include <cz/pv_guest.h>
#include <cz/ui.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define TAG "update"
#define CHUNK (16 * 1024)
#define WDOG_MS 15000
#define BUSY_TRIES 40                 /* a small file someone else has open:  */
#define BUSY_WAIT_MS 50               /* 40 * 50 ms = 2 s, well under WDOG_MS */
#define COMMIT_RETRY_MS 5000
#define COMMIT_TRIES 12

cz_mutex_t upd_lock = CZ_MUTEX_INIT(upd_lock);
/* Held while state.ini or os.txt is open.  FAT refuses to open a file for
 * writing while anyone has it open, so `update status` must not overlap the
 * commit.  Innermost: take it after upd_lock, never before. */
static cz_mutex_t file_lock = CZ_MUTEX_INIT(file_lock);
static upd_state_t g_st;              /* state as stored on the card          */
static int  g_boot = UPD_BOOT_NOTHING;
static volatile bool g_trial;         /* running an uncommitted trial         */
static volatile bool g_tryboot_pending;
static char boot_slot; /* immutable through os.txt changes until reboot */
static bool g_wdog;                   /* PM watchdog armed (hardware)          */

/* ------------------------------------------------------------------ files */
int upd_state_load(upd_state_t *s)
{
    char *data = NULL;
    size_t len = 0;
    cz_mutex_lock(&file_lock);
    int r = cz_read_file(UPD_STATE, &data, &len);
    cz_mutex_unlock(&file_lock);
    if (r < 0) {
        upd_state_clear(s);
        return r;
    }
    r = upd_state_parse(data, len, s);
    free(data);
    return r < 0 ? -CZ_EINVAL : 0;
}

int upd_state_save(const upd_state_t *s)
{
    char buf[768];
    int n = upd_state_format(s, buf, sizeof(buf));
    if (n < 0)
        return -CZ_EINVAL;
    cz_mutex_lock(&file_lock);
    cz_mkdir_p(UPD_DIR);
    int r;
    /* file_lock keeps our own readers out; `cat`, a file copy or an app may
     * still have the file open for a moment */
    for (int i = 0; (r = cz_write_file(UPD_STATE, buf, (size_t)n)) == -CZ_EBUSY && i < BUSY_TRIES; i++)
        cz_sleep_ms(BUSY_WAIT_MS);
    cz_mutex_unlock(&file_lock);
    if (r < 0)
        CZ_LOGE(TAG, "cannot write %s: %d", UPD_STATE, r);
    return r;
}

static void sync_all(void)
{
    cz_vfs_sync_all();
}

char upd_ostxt_read(void)
{
    char *data = NULL;
    size_t len = 0;
    cz_mutex_lock(&file_lock);
    int r = cz_read_file(UPD_OSTXT, &data, &len);
    cz_mutex_unlock(&file_lock);
    if (r < 0)
        return 'A';                     /* no os.txt: firmware default kernel8.img */
    char s = upd_ostxt_parse(data, len);
    free(data);
    return s;
}

/* Rewrite os.txt in place: same size, so FatFs only rewrites its one data
 * sector (and the directory entry), the cluster chain never changes. */
int upd_ostxt_write(char slot)
{
    char buf[UPD_OSTXT_SIZE];
    upd_ostxt_format(slot, buf);
    cz_stat_t st;
    int r;
    cz_mutex_lock(&file_lock);
    if (cz_stat(UPD_OSTXT, &st) == 0 && !st.is_dir && st.size == UPD_OSTXT_SIZE) {
        cz_file_t *f;
        for (int i = 0; (r = cz_open(UPD_OSTXT, CZ_O_WRONLY, &f)) == -CZ_EBUSY && i < BUSY_TRIES; i++)
            cz_sleep_ms(BUSY_WAIT_MS);
        if (r == 0) {
            ssize_t w = cz_write(f, buf, sizeof(buf));
            int s1 = cz_fsync(f);
            int s2 = cz_close(f);
            r = w != (ssize_t)sizeof(buf) ? (w < 0 ? (int)w : -CZ_EIO) : s1 < 0 ? s1 : s2;
        }
    } else {
        r = cz_write_file(UPD_OSTXT, buf, sizeof(buf));
    }
    if (r == 0 && upd_ostxt_read() != slot)
        r = -CZ_EIO;
    cz_mutex_unlock(&file_lock);
    if (r < 0)
        CZ_LOGE(TAG, "os.txt -> slot %c failed: %d", slot, r);
    else
        CZ_LOGI(TAG, "os.txt -> slot %c (%s)", slot, upd_slot_file(slot));
    return r;
}

static void slot_path(char slot, char *out, size_t n)
{
    snprintf(out, n, UPD_SD "/%s", upd_slot_file(slot));
}

/* Stream a file (from offset off, len bytes or to EOF if len == 0) through
 * the image checker.  cb/stage for progress. */
static int scan_file(const char *path, u64 off, u64 len, u64 tail, upd_img_t *c, cz_update_progress_fn cb,
                     void *ctx, int stage)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0)
        return r;
    if (!len) {
        i64 sz = cz_fsize(f);
        len = sz > (i64)off ? (u64)sz - off : 0;
    }
    if (off && cz_seek(f, (i64)off, CZ_SEEK_SET) != (i64)off) {
        cz_close(f);
        return -CZ_EIO;
    }
    u8 *buf = cz_malloc(CHUNK);
    if (!buf) {
        cz_close(f);
        return -CZ_ENOMEM;
    }
    upd_img_init(c);
    u64 done = 0;
    int last = -1;
    r = 0;
    while (done < len) {
        size_t want = (len - done) < CHUNK ? (size_t)(len - done) : CHUNK;
        ssize_t n = cz_read(f, buf, want);
        if (n <= 0) {
            r = n < 0 ? (int)n : 0;      /* short file: caller sees c->pos */
            break;
        }
        upd_img_update(c, buf, (size_t)n);
        done += (u64)n;
        int pct = (int)(done * 100 / (len + tail));
        if (cb && pct != last) {
            last = pct;
            if (cb(ctx, stage, pct)) {
                r = -UPD_ECANCEL;
                break;
            }
        }
        cz_yield();
    }
    cz_free(buf);
    cz_close(f);
    return r;
}

const char *cz_update_probe_path(char slot)
{
    if (!slot) slot = boot_slot;
    return slot == 'B' ? UPD_SD "/oxide/probe-b.bin" : UPD_SD "/oxide/probe-a.bin";
}

/* A format-1 compiler is shared by old kernels. Never replace it when
 * installing a new pair, even when migrating from an old B slot. */
static const char *compiler_path(char slot, int version)
{
    if (version == 1)
        return cz_platform() == CZ_PLATFORM_HW ? UPD_SD "/oxide/probe.bin" : UPD_SD "/probe.bin";
    return cz_update_probe_path(slot);
}

/* Both the package tail and its installed copy must match the digest
 * embedded in the kernel. Bound RAM regardless of the compiler size. */
static int check_probe(const char *path, u64 off, u64 size, u64 prefix, const u8 expected[32],
                       cz_update_progress_fn cb, void *ctx, int stage)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0) return r;
    i64 end = cz_fsize(f);
    if (end <= (i64)off || (size && (u64)end != off + size) ||
        (u64)end - off > CZU_PROBE_MAX || (off && cz_seek(f, (i64)off, CZ_SEEK_SET) != (i64)off)) {
        cz_close(f);
        return -CZ_EINVAL;
    }
    u8 *buf = cz_malloc(CHUNK);
    if (!buf) { cz_close(f); return -CZ_ENOMEM; }
    cz_sha256_ctx sha;
    cz_sha256_init(&sha);
    u64 left = (u64)end - off;
    const u64 total = prefix + left;
    int last = (int)(prefix * 100 / total);
    while (left) {
        ssize_t n = cz_read(f, buf, left < CHUNK ? (size_t)left : CHUNK);
        if (n <= 0) { r = n < 0 ? (int)n : -CZ_EIO; break; }
        cz_sha256_update(&sha, buf, (size_t)n);
        left -= (u64)n;
        int pct = (int)((total - left) * 100 / total);
        if (cb && pct != last && cb(ctx, stage, pct)) {
            r = -UPD_ECANCEL;
            break;
        }
        last = pct;
        cz_yield();
    }
    u8 digest[32];
    cz_sha256_final(&sha, digest);
    cz_free(buf);
    int rc = cz_close(f);
    if (r || rc) return r ? r : rc;
    return memcmp(digest, expected, 32) ? -CZ_EINVAL : 0;
}

/* The commit thread normally services the trial watchdog. While it is
 * hashing a pair on a slow card, service it only as reads advance. */
static int trial_progress(void *ctx, int stage, int pct)
{
    (void)ctx;
    (void)stage;
    (void)pct;
    if (g_wdog && UPD_HAVE(cz_watchdog_kick))
        cz_watchdog_kick();
    return 0;
}

static int scan_slot(char slot, char build[17], char version[33], bool pair, cz_update_progress_fn cb, void *ctx)
{
    char path[48];
    slot_path(slot, path, sizeof(path));
    build[0] = version[0] = 0;
    upd_img_t *c = cz_malloc(sizeof(*c));
    if (!c)
        return -CZ_ENOMEM;
    cz_update_progress_fn progress = pair && g_trial ? trial_progress : cb;
    int r = scan_file(path, 0, 0, 0, c, progress, ctx, 0);
    if (r == 0) {
        r = upd_img_finish(c, NULL, NULL);
        if (!r && pair && c->tool_version)
            r = check_probe(compiler_path(slot, c->tool_version), 0, 0, 0, c->tool_sha, progress, ctx, 0);
        if (!r && c->nmarkers == 1)
            memcpy(build, c->build, 17);
        if (c->version[0])
            strcpy(version, c->version);
        r = r ? -CZ_EINVAL : 0;
    }
    cz_free(c);
    return r;
}

int upd_scan_slot(char slot, char build[17], char version[33])
{
    return scan_slot(slot, build, version, false, NULL, NULL);
}

static bool pair_valid(char slot, const char *want)
{
    char id[17], version[33];
    return !scan_slot(slot, id, version, true, NULL, NULL) && !strcmp(id, want);
}

/* ------------------------------------------------------------------ tryboot */
static bool tryboot_supported(char *why, size_t n)
{
    switch (cz_platform()) {
    case CZ_PLATFORM_EMU:
        if (CZ_PV_HDR->host_features & CZPV_F_FIRMWARE)
            return true;
        snprintf(why, n, "emulator boots -k directly (use czrun --fw)");
        return false;
    case CZ_PLATFORM_HW: {
        if (!UPD_HAVE(cz_mbox_call_tag)) {
            snprintf(why, n, "no firmware mailbox driver");
            return false;
        }
        u32 v = 0;
        int r = cz_mbox_call_tag(MBOX_GET_REBOOT_FLAGS, &v, 0, sizeof(v));
        if (r < (int)sizeof(v)) {
            snprintf(why, n, "firmware has no reboot flags (update it) [mbox %d]", r);
            return false;
        }
        return true;
    }
    default:
        snprintf(why, n, "no boot firmware (plain QEMU)");
        return false;
    }
}

static int set_tryboot_flag(void)
{
    if (cz_platform() == CZ_PLATFORM_EMU) {
        CZ_PV_HDR->reboot_flags = CZPV_REBOOT_F_TRYBOOT;
        __asm__ volatile("dsb sy" ::: "memory");
        return 0;
    }
    if (cz_platform() != CZ_PLATFORM_HW || !UPD_HAVE(cz_mbox_call_tag))
        return -CZ_ENOSYS;
    /* what Linux does for `reboot "0 tryboot"` (drivers/firmware/raspberrypi.c) */
    u32 v = 1;
    int r = cz_mbox_call_tag(MBOX_SET_REBOOT_FLAGS, &v, sizeof(v), sizeof(v));
    if (r < 0)
        return r;
    u32 g = 0;
    r = cz_mbox_call_tag(MBOX_GET_REBOOT_FLAGS, &g, 0, sizeof(g));
    if (r < (int)sizeof(g) || !(g & 1)) {
        CZ_LOGE(TAG, "firmware did not keep the tryboot flag (%d, %08x)", r, (unsigned)g);
        return -CZ_EIO;
    }
    return 0;
}

/* power shutdown hook: tell the firmware we reboot (as Linux does after
 * setting the reboot flags) */
static void upd_shutdown_hook(int reason)
{
    if (g_tryboot_pending && cz_platform() == CZ_PLATFORM_HW && UPD_HAVE(cz_mbox_call_tag))
        cz_mbox_call_tag(MBOX_NOTIFY_REBOOT, NULL, 0, 0);
}

/* ------------------------------------------------------------------ config.txt */
/* Cards made before A/B (config.txt without "include os.txt"): append it.
 * A pure append never touches the existing bytes of config.txt. */
static int ensure_config_include(void)
{
    char *data = NULL;
    size_t len = 0;
    int r = cz_read_file(UPD_CONFIG, &data, &len);
    if (r < 0)
        return r;
    bool have = false;
    for (char *p = data; p && *p;) {
        char *e = strchr(p, '\n');
        char *s = p;
        while (*s == ' ' || *s == '\t')
            s++;
        if (!strncmp(s, "include", 7)) {
            char *a = s + 7;
            while (*a == ' ' || *a == '\t')
                a++;
            if (!strncmp(a, "os.txt", 6) && (a[6] == 0 || a[6] == '\n' || a[6] == '\r' || a[6] == ' '))
                have = true;
        }
        p = e ? e + 1 : NULL;
    }
    free(data);
    if (have)
        return 0;
    if (upd_ostxt_write('A') < 0)       /* the legacy card boots kernel8.img */
        return -CZ_EIO;
    static const char add[] = "\n# CardputerOS A/B boot slot (added by the updater, see os.txt)\n[all]\ninclude os.txt\n";
    cz_file_t *f;
    r = cz_open(UPD_CONFIG, CZ_O_WRONLY | CZ_O_APPEND, &f);
    if (r < 0)
        return r;
    ssize_t w = cz_write(f, add, sizeof(add) - 1);
    cz_fsync(f);
    cz_close(f);
    CZ_LOGW(TAG, "config.txt had no 'include os.txt': appended it");
    return w == (ssize_t)(sizeof(add) - 1) ? 0 : -CZ_EIO;
}

/* ------------------------------------------------------------------ info */
static char running_slot_quick(void)
{
    return boot_slot ? boot_slot : upd_ostxt_read();
}

static int update_info(cz_update_info_t *o, bool scan_slots, cz_update_progress_fn cb, void *ctx)
{
    memset(o, 0, sizeof(*o));
    strcpy(o->version, cz_os_version());
    strcpy(o->build, cz_build_id());
    o->trial = g_trial;
    o->tryboot_ok = tryboot_supported(o->tryboot_why, sizeof(o->tryboot_why));
    if (!cz_is_mounted(UPD_SD)) {
        o->slot = o->os_slot = '?';
        return -CZ_ENODEV;
    }
    o->os_slot = upd_ostxt_read();
    if (!o->os_slot)
        o->os_slot = '?';
    upd_state_t st;
    if (upd_state_load(&st) == 0) {
        o->state = st.state;
        o->state_slot = st.slot ? st.slot : '?';
        strcpy(o->state_version, st.version);
        strcpy(o->state_build, st.build);
        strcpy(o->prev_version, st.prev_version);
        strcpy(o->prev_build, st.prev_build);
        strcpy(o->reason, st.reason);
        o->tries = st.tries;
    }
    o->slot = running_slot_quick();
    if (!o->slot)
        o->slot = '?';
    if (scan_slots) {
        char ba[17], va[33], bb[17], vb[33];
        if (scan_slot('A', ba, va, false, cb, ctx) == -UPD_ECANCEL ||
            scan_slot('B', bb, vb, false, cb, ctx) == -UPD_ECANCEL)
            return -UPD_ECANCEL;
        if (!strcmp(ba, o->build))
            o->slot = 'A';
        else if (!strcmp(bb, o->build))
            o->slot = 'B';
        else if (!g_trial)
            o->slot = '?';             /* running a kernel that is not on the card */
        char other = upd_other_slot(o->slot == '?' ? o->os_slot : o->slot);
        o->other_slot = other;
        strcpy(o->other_build, other == 'A' ? ba : bb);
        strcpy(o->other_version, other == 'A' ? va : vb);
        o->other_valid = upd_build_valid(o->other_build);
    } else {
        o->other_slot = upd_other_slot(o->slot);
    }
    return 0;
}

int cz_update_info(cz_update_info_t *o, bool scan_slots) { return update_info(o, scan_slots, NULL, NULL); }

int cz_update_info_scan(cz_update_info_t *o, cz_update_progress_fn cb, void *ctx) { return update_info(o, true, cb, ctx); }

const char *cz_update_state_name(int state) { return upd_state_name(state); }

/* ------------------------------------------------------------------ packages */
static int read_pkg_header(const char *path, czu_header_t *h)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r < 0)
        return r;
    u8 buf[CZU_HDR_SIZE];
    ssize_t n = cz_read(f, buf, sizeof(buf));
    i64 size = cz_fsize(f);
    cz_close(f);
    if (n < 0)
        return (int)n;
    r = czu_parse_header(buf, (size_t)n, h);
    if (!r)
        r = czu_check_size(h, (u64)size);
    return r;
}

static void scan_dir(const char *dir, cz_update_pkg_t *out, int max, int *n)
{
    cz_dir_t *d;
    if (cz_opendir(dir, &d) < 0)
        return;
    cz_dirent_t *e = cz_malloc(sizeof(*e));
    while (e && *n < max && cz_readdir(d, e) == 1) {
        if (e->is_dir || !upd_is_pkg_name(e->name))
            continue;
        cz_update_pkg_t *p = &out[*n];
        memset(p, 0, sizeof(*p));
        if ((size_t)snprintf(p->path, sizeof(p->path), "%s/%s", dir, e->name) >= sizeof(p->path))
            continue;
        czu_header_t h;
        p->err = read_pkg_header(p->path, &h);
        if (!p->err) {
            strcpy(p->version, h.version);
            strcpy(p->version_full, h.version_full);
            strcpy(p->build, h.build);
            p->image_size = h.image_size;
            p->created = h.created;
        }
        (*n)++;
    }
    cz_free(e);
    cz_closedir(d);
}

int cz_update_scan(cz_update_pkg_t *out, int max)
{
    int n = 0;
    if (!cz_is_mounted(UPD_SD))
        return 0;
    scan_dir(UPD_SD, out, max, &n);
    scan_dir(UPD_PKGDIR, out, max, &n);
    return n;
}

int cz_update_find(cz_update_pkg_t *out)
{
    cz_update_pkg_t *p = cz_malloc(sizeof(*p) * CZ_UPDATE_MAX_PKGS);
    if (!p)
        return 0;
    int n = cz_update_scan(p, CZ_UPDATE_MAX_PKGS);
    upd_cand_t c[CZ_UPDATE_MAX_PKGS];
    for (int i = 0; i < n; i++) {
        c[i].name = p[i].path;
        c[i].err = p[i].err;
        memcpy(c[i].build, p[i].build, sizeof(c[i].build));
        c[i].created = p[i].created;
    }
    upd_state_t st;
    const char *skip = NULL;
    if (upd_state_load(&st) == 0 && st.state == UPD_ST_FAILED)
        skip = st.build;
    int k = upd_pick(c, n, cz_build_id(), skip);
    if (k >= 0)
        *out = p[k];
    cz_free(p);
    return k >= 0;
}

const char *cz_update_strerror(int err)
{
    if (err > 0)
        return czu_strerror(err);
    switch (err) {
    case 0: return "ok";
    case -CZ_ENOENT: return "file not found";
    case -CZ_ENOSPC: return "SD card full";
    case -CZ_EIO: return "SD card I/O error";
    case -CZ_ENOMEM: return "out of memory";
    case -UPD_ECANCEL: return "cancelled";
    case -CZ_EBUSY: return "busy";
    case -CZ_ENODEV: return "no SD card";
    default: return "error";
    }
}

/* keep only the newest applied package (they are 1 MB each) */
static void move_to_applied(const char *pkg)
{
    if (!pkg[0])
        return;
    cz_stat_t st;
    if (cz_stat(pkg, &st) < 0)
        return;
    cz_mkdir_p(UPD_APPLIED);
    cz_dir_t *d;
    if (cz_opendir(UPD_APPLIED, &d) == 0) {
        cz_dirent_t *e = cz_malloc(sizeof(*e));
        char path[CZ_PATH_MAX];
        while (e && cz_readdir(d, e) == 1) {
            if (e->is_dir || !upd_is_pkg_name(e->name))
                continue;
            snprintf(path, sizeof(path), UPD_APPLIED "/%s", e->name);
            cz_unlink(path);
        }
        cz_free(e);
        cz_closedir(d);
    }
    const char *base = strrchr(pkg, '/');
    base = base ? base + 1 : pkg;
    char dst[CZ_PATH_MAX];
    snprintf(dst, sizeof(dst), UPD_APPLIED "/%s", base);
    int r = cz_rename(pkg, dst);
    if (r < 0) {
        CZ_LOGW(TAG, "cannot move %s (%d): deleting it", pkg, r);
        cz_unlink(pkg);
    } else {
        CZ_LOGI(TAG, "package moved to %s", dst);
    }
}

/* ------------------------------------------------------------------ install */
static int fail(char *err, size_t n, int code, const char *fmt, const char *arg)
{
    if (err && n)
        snprintf(err, n, fmt, arg ? arg : "");
    CZ_LOGW(TAG, "install: %s", err ? err : fmt);
    return code;
}

int cz_update_install(const char *pkg, int flags, cz_update_progress_fn cb, void *ctx, char *err, size_t errlen)
{
    char tmp[96];
    bool tryboot = !(flags & CZ_UPDATE_F_NO_TRYBOOT);
    if (err && errlen)
        err[0] = 0;
    if (!cz_is_mounted(UPD_SD))
        return fail(err, errlen, -CZ_ENODEV, "SD card not mounted%s", NULL);
    if (g_trial)
        return fail(err, errlen, -CZ_EBUSY, "a trial boot is running: wait until it is committed%s", NULL);
    if (tryboot && !tryboot_supported(tmp, sizeof(tmp)))
        return fail(err, errlen, -CZ_ENOSYS, "no fail-safe trial boot: %s", tmp);

    cz_mutex_lock(&upd_lock);
    int r;
    upd_img_t *c = cz_malloc(sizeof(*c));
    u8 *buf = cz_malloc(CHUNK);
    cz_file_t *in = NULL, *out = NULL;
    char *cfg = NULL, *tb = NULL;
    if (!c || !buf) {
        r = fail(err, errlen, -CZ_ENOMEM, "out of memory%s", NULL);
        goto done;
    }

    /* 1. package header + full image check */
    czu_header_t h;
    r = read_pkg_header(pkg, &h);
    if (r) {
        r = fail(err, errlen, r < 0 ? r : -CZ_EINVAL, "%s", cz_update_strerror(r));
        goto done;
    }
    if (!strcmp(h.build, cz_build_id())) {
        r = fail(err, errlen, -CZ_EEXIST, "this build is already running%s", NULL);
        goto done;
    }
    r = scan_file(pkg, h.header_size, h.image_size, h.probe_size, c, cb, ctx, CZ_UPD_STAGE_CHECK);
    if (r == 0)
        r = upd_img_finish(c, &h, NULL);
    if (r) {
        r = fail(err, errlen, r < 0 ? r : -CZ_EINVAL, "%s", cz_update_strerror(r));
        goto done;
    }

    if (c->tool_version) {
        r = h.probe_size ? check_probe(pkg, h.header_size + h.image_size, h.probe_size,
                                      h.image_size, c->tool_sha, cb, ctx, CZ_UPD_STAGE_CHECK)
                         : check_probe(compiler_path(0, 1), 0, 0, 0, c->tool_sha, NULL, NULL, 0);
        if (r) {
            r = fail(err, errlen, r, "missing or mismatched Oxide compiler%s", NULL);
            goto done;
        }
    }

    /* 2. card layout (old cards: add "include os.txt" to config.txt) */
    r = ensure_config_include();
    if (r < 0) {
        r = fail(err, errlen, r, "cannot prepare config.txt / os.txt%s", NULL);
        goto done;
    }
    char cur = running_slot_quick();
    if ((cur != 'A' && cur != 'B') || cur != upd_ostxt_read()) {
        r = fail(err, errlen, -CZ_EBUSY, "boot slot changed, reboot before updating%s", NULL);
        goto done;
    }
    char target = upd_other_slot(cur);
    char tpath[48];
    slot_path(target, tpath, sizeof(tpath));

    /* 3. space: the target slot file is replaced */
    u64 total = 0, freeb = 0;
    cz_stat_t st;
    u64 old = (cz_stat(tpath, &st) == 0 && !st.is_dir) ? st.size : 0;
    const char *tool = cz_update_probe_path(target);
    u64 old_probe = h.probe_size && cz_stat(tool, &st) == 0 && !st.is_dir ? st.size : 0;
    if (h.probe_size && (r = cz_mkdir_p(UPD_SD "/oxide")) < 0) {
        r = fail(err, errlen, r, "cannot prepare compiler directory%s", NULL);
        goto done;
    }
    if (cz_statfs(UPD_SD, &total, &freeb) == 0 &&
        (freeb + old < h.image_size + 128 * 1024 ||
         freeb + old + old_probe < h.image_size + h.probe_size + 128 * 1024)) {
        r = fail(err, errlen, -CZ_ENOSPC, "not enough free space on the SD card%s", NULL);
        goto done;
    }

    /* 4. write the inactive slot (not booted: safe to overwrite) */
    CZ_LOGI(TAG, "installing %s (CardputerOS %s, build %s) into slot %c (%s)", pkg, h.version, h.build,
            target, tpath);
    r = cz_open(pkg, CZ_O_RDONLY, &in);
    if (r == 0 && cz_seek(in, h.header_size, CZ_SEEK_SET) != (i64)h.header_size)
        r = -CZ_EIO;
    const u64 payload = h.image_size + h.probe_size;
    u64 written = 0;
    int last = -1;
    for (int part = 0; !r && part < (h.probe_size ? 2 : 1); part++) {
        u64 left = part ? h.probe_size : h.image_size;
        r = cz_open(part ? tool : tpath, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &out);
        if (r < 0) break;
        while (left) {
            ssize_t n = cz_read(in, buf, left < CHUNK ? (size_t)left : CHUNK);
            if (n <= 0) { r = n < 0 ? (int)n : -CZ_EIO; break; }
            ssize_t w = cz_write(out, buf, (size_t)n);
            if (w != n) { r = w < 0 ? (int)w : -CZ_ENOSPC; break; }
            left -= (u64)n;
            written += (u64)n;
            int pct = (int)(written * 100 / payload);
            if (cb && pct != last && cb(ctx, CZ_UPD_STAGE_WRITE, pct)) {
                r = -UPD_ECANCEL;
                break;
            }
            last = pct;
            cz_yield();
        }
        if (!r) r = cz_fsync(out);
        int rc = cz_close(out);
        out = NULL;
        if (!r) r = rc;
    }
    if (in)
        cz_close(in);
    in = NULL;
    if (r < 0) {
        r = fail(err, errlen, r, "writing the inactive slot failed: %s", cz_update_strerror(r));
        goto done;
    }
    sync_all();
    if (UPD_HAVE(cz_sd_cache_flush))
        cz_sd_cache_flush();             /* read back from the card, not the cache */

    /* 5. read back + verify */
    r = scan_file(tpath, 0, 0, h.probe_size, c, cb, ctx, CZ_UPD_STAGE_VERIFY);
    if (r == 0)
        r = upd_img_finish(c, &h, NULL);
    if (r) {
        r = fail(err, errlen, r < 0 ? r : -CZ_EIO, "verify after writing failed: %s", cz_update_strerror(r));
        goto done;
    }

    if (h.probe_size && (r = check_probe(tool, 0, h.probe_size, h.image_size, c->tool_sha, cb, ctx, CZ_UPD_STAGE_VERIFY))) {
        r = fail(err, errlen, r, "compiler readback failed%s", NULL);
        goto done;
    }

    /* 6. trial boot config */
    if (tryboot) {
        size_t clen = 0;
        r = cz_read_file(UPD_CONFIG, &cfg, &clen);
        size_t tbl = clen + 512;
        tb = r == 0 ? cz_malloc(tbl) : NULL;
        int tn = tb ? upd_tryboot_format(cfg, clen, target, tb, tbl) : -1;
        if (tn < 0 || (r = cz_write_file(UPD_TRYBOOT, tb, (size_t)tn)) < 0) {
            r = fail(err, errlen, r < 0 ? r : -CZ_EIO, "cannot write tryboot.txt%s", NULL);
            goto done;
        }
    }

    /* 7. state */
    upd_state_t ns;
    upd_state_clear(&ns);
    ns.state = UPD_ST_TRIAL;
    ns.slot = target;
    strcpy(ns.build, h.build);
    strcpy(ns.version, h.version);
    ns.prev_slot = cur;
    strcpy(ns.prev_build, cz_build_id());
    strcpy(ns.prev_version, cz_os_version());
    ns.tryboot = tryboot;
    ns.time = cz_wallclock();
    snprintf(ns.package, sizeof(ns.package), "%s", pkg);
    if (!tryboot && (r = upd_ostxt_write(target)) < 0) {
        r = fail(err, errlen, r, "cannot write os.txt%s", NULL);
        goto done;
    }
    r = upd_state_save(&ns);
    if (r < 0) {
        r = fail(err, errlen, r, "cannot write the update state%s", NULL);
        goto done;
    }
    g_st = ns;
    sync_all();
    if (cb)
        cb(ctx, CZ_UPD_STAGE_FINISH, 100);
    CZ_LOGI(TAG, "installed build %s into slot %c; %s", h.build, target,
            tryboot ? "reboot for the trial boot (tryboot)" : "os.txt switched (no trial boot)");
    r = 0;
done:
    if (in)
        cz_close(in);
    if (out)
        cz_close(out);
    free(cfg);
    cz_free(tb);
    cz_free(buf);
    cz_free(c);
    cz_mutex_unlock(&upd_lock);
    return r;
}

int cz_update_reboot(char *err, size_t errlen)
{
    upd_state_t st;
    if (upd_state_load(&st) < 0 || st.state != UPD_ST_TRIAL || g_trial) {
        if (err)
            snprintf(err, errlen, "no update installed");
        return -CZ_ENOENT;
    }
    if (st.tryboot) {
        int r = set_tryboot_flag();
        if (r < 0) {
            if (err)
                snprintf(err, errlen, "cannot set the firmware's tryboot flag (%d)", r);
            return r;
        }
        g_tryboot_pending = true;
        CZ_LOGI(TAG, "rebooting into the trial boot of build %s (slot %c)", st.build, st.slot);
    } else {
        CZ_LOGI(TAG, "rebooting into build %s (slot %c)", st.build, st.slot);
    }
    cz_reboot();
}

/* ------------------------------------------------------------------ multiboot */
static bool file_nonempty(const char *path)
{
    cz_stat_t st;
    return cz_stat(path, &st) == 0 && !st.is_dir && st.size > 0;
}

int cz_multiboot_info(cz_multiboot_info_t *out)
{
    if (!out)
        return -CZ_EINVAL;
    memset(out, 0, sizeof(*out));
    out->linux_cfg_ok = file_nonempty(UPD_LINUX_CFG);
    out->linux_kernel_ok = file_nonempty(UPD_LINUX_KRN);
    out->tryboot_ok = tryboot_supported(out->why, sizeof(out->why));
    upd_state_t st;
    out->trial_pending = g_trial || (upd_state_load(&st) == 0 && st.state == UPD_ST_TRIAL);
    return 0;
}

int cz_boot_linux(char *err, size_t errlen)
{
    cz_multiboot_info_t info;
    cz_multiboot_info(&info);
    if (info.trial_pending) {
        if (err)
            snprintf(err, errlen, "commit or roll back the CardputerOS trial boot first");
        return -CZ_EBUSY;
    }
    if (!info.tryboot_ok) {
        if (err)
            snprintf(err, errlen, "tryboot not available: %s", info.why);
        return -CZ_ENOSYS;
    }
    if (!info.linux_cfg_ok || !info.linux_kernel_ok) {
        if (err)
            snprintf(err, errlen, "Linux multiboot not installed (/sd/linux.txt or /sd/linux/kernel8.img missing)");
        return -CZ_ENOENT;
    }
    cz_mutex_lock(&upd_lock);
    char *cfg = NULL;
    size_t len = 0;
    int r = cz_read_file(UPD_LINUX_CFG, &cfg, &len);
    if (r < 0 || !cfg || len == 0) {
        free(cfg);
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "cannot read %s (%d)", UPD_LINUX_CFG, r);
        return r < 0 ? r : -CZ_EIO;
    }
    /* Never touch os.txt or config.txt: write only the one-shot tryboot.txt. */
    r = cz_write_file(UPD_TRYBOOT, cfg, len);
    free(cfg);
    if (r < 0) {
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "cannot write %s (%d)", UPD_TRYBOOT, r);
        return r;
    }
    sync_all();
    r = set_tryboot_flag();
    if (r < 0) {
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "cannot set firmware tryboot flag (%d)", r);
        return r;
    }
    g_tryboot_pending = true;
    cz_mutex_unlock(&upd_lock);
    CZ_LOGI(TAG, "multiboot: one-shot tryboot into Linux (/sd/linux.txt)");
    cz_reboot();
}

/* ------------------------------------------------------------------ commit / fail */
static void notify(const char *title, const char *msg)
{
    for (int i = 0; i < 300 && !upd_ui_ready(); i++)
        cz_sleep_ms(100);
    cz_ui_notify(title, msg);
}

static void stop_watchdog(void)
{
    if (g_wdog && UPD_HAVE(cz_watchdog_stop))
        cz_watchdog_stop();
    g_wdog = false;
}

/* 0 = committed.  On an error with g_trial still set the trial goes on and
 * the commit can be repeated: every step below may run again. */
static int do_commit(char *err, size_t errlen)
{
    cz_mutex_lock(&upd_lock);
    if (!g_trial) {                       /* committed or abandoned meanwhile */
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "no trial boot is running");
        return -CZ_ENOENT;
    }
    bool valid = pair_valid(g_st.slot, cz_build_id());
    int r = valid ? upd_ostxt_write(g_st.slot) : -CZ_EIO;
    if (r == -CZ_EBUSY) {                 /* someone keeps os.txt open */
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "os.txt is in use, try again");
        return r;
    }
    if (r < 0) {
        /* cannot select the new slot: give the trial up, the next boot
         * starts the old kernel (os.txt still points to it) */
        g_st.state = UPD_ST_FAILED;
        if (valid)
            snprintf(g_st.reason, sizeof(g_st.reason), "cannot write os.txt (%d)", r);
        else {
            snprintf(g_st.reason, sizeof(g_st.reason), "trial kernel or compiler mismatch");
            if (!g_st.tryboot) upd_ostxt_write(g_st.prev_slot);
        }
        upd_state_save(&g_st);
        g_trial = false;
        stop_watchdog();
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "%s", g_st.reason);
        return r;
    }
    cz_unlink(UPD_TRYBOOT);
    move_to_applied(g_st.package);
    upd_state_t ns = g_st;
    ns.state = UPD_ST_COMMITTED;
    ns.reason[0] = 0;
    ns.time = cz_wallclock();
    r = upd_state_save(&ns);
    sync_all();
    if (r < 0) {
        /* os.txt selects this kernel already, but the card still says trial:
         * not done.  A restart now would boot this kernel and commit again. */
        cz_mutex_unlock(&upd_lock);
        if (err)
            snprintf(err, errlen, "cannot write the update state (%s), try again", cz_update_strerror(r));
        return r;
    }
    g_st = ns;
    g_trial = false;
    stop_watchdog();
    cz_mutex_unlock(&upd_lock);
    CZ_LOGI(TAG, "committed build %s (CardputerOS %s, slot %c)", g_st.build, g_st.version, g_st.slot);
    return 0;
}

int cz_update_commit(char *err, size_t errlen)
{
    if (!g_trial) {
        if (err)
            snprintf(err, errlen, "no trial boot is running");
        return -CZ_ENOENT;
    }
    int r = do_commit(err, errlen);
    if (r == 0) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Updated to CardputerOS %s", g_st.version);
        cz_ui_notify("Software update", msg);
    }
    return r;
}

static void handle_failed(void)
{
    cz_mutex_lock(&upd_lock);
    bool started = g_st.tries > 0;
    snprintf(g_st.reason, sizeof(g_st.reason), "%s",
             started ? "the new kernel failed during its trial boot"
                     : "the new kernel did not start (early crash or no tryboot)");
    /* make os.txt select the kernel that runs now (it only differs after a
     * --no-tryboot install the firmware did not follow) */
    char mine = g_st.prev_slot == 'A' || g_st.prev_slot == 'B' ? g_st.prev_slot : 0;
    if (!g_st.tryboot && mine && upd_ostxt_read() != mine)
        upd_ostxt_write(mine);
    cz_unlink(UPD_TRYBOOT);
    g_st.state = UPD_ST_FAILED;
    g_st.time = cz_wallclock();
    upd_state_save(&g_st);
    sync_all();
    cz_mutex_unlock(&upd_lock);
    CZ_LOGW(TAG, "update to build %s failed: %s; running build %s (CardputerOS %s)", g_st.build,
            g_st.reason, cz_build_id(), cz_os_version());
    char msg[96];
    snprintf(msg, sizeof(msg), "Still running CardputerOS %s: %s", cz_os_version(),
             started ? "the new version crashed" : "the new version did not start");
    notify("Update failed", msg);
}

int cz_update_rollback(char *err, size_t errlen)
{
    if (!cz_is_mounted(UPD_SD)) {
        snprintf(err, errlen, "SD card not mounted");
        return -CZ_ENODEV;
    }
    cz_mutex_lock(&upd_lock);
    int r = 0;
    if (g_trial) {
        /* A direct (no-tryboot) trial already changed os.txt. */
        if (!pair_valid(g_st.prev_slot, g_st.prev_build)) {
            snprintf(err, errlen, "rollback kernel or compiler mismatch");
            r = -CZ_EINVAL;
            goto out;
        }
        if (upd_ostxt_read() != g_st.prev_slot && (r = upd_ostxt_write(g_st.prev_slot)) < 0) {
            snprintf(err, errlen, "cannot write os.txt (%d)", r);
            goto out;
        }
        g_st.state = UPD_ST_FAILED;
        snprintf(g_st.reason, sizeof(g_st.reason), "trial abandoned (rollback)");
        cz_unlink(UPD_TRYBOOT);
        upd_state_save(&g_st);
        g_trial = false;
        stop_watchdog();
        goto out;
    }
    cz_update_info_t *inf = cz_malloc(sizeof(*inf));
    if (!inf) {
        r = -CZ_ENOMEM;
        goto out;
    }
    cz_update_info(inf, true);
    const char *why = NULL;
    if (!upd_rollback_ok(inf->other_valid ? inf->other_build : "", inf->build, &why)) {
        snprintf(err, errlen, "%s", why);
        r = -CZ_ENOENT;
    } else if (!pair_valid(inf->other_slot, inf->other_build)) {
        if (err) snprintf(err, errlen, "rollback kernel or compiler mismatch");
        r = -CZ_EINVAL;
    } else if ((r = upd_ostxt_write(inf->other_slot)) < 0) {
        snprintf(err, errlen, "cannot write os.txt (%d)", r);
    } else {
        upd_state_t ns;
        upd_state_clear(&ns);
        ns.state = UPD_ST_ROLLEDBACK;
        ns.slot = inf->other_slot;
        strcpy(ns.build, inf->other_build);
        strcpy(ns.version, inf->other_version);
        ns.prev_slot = inf->slot;
        strcpy(ns.prev_build, inf->build);
        strcpy(ns.prev_version, inf->version);
        ns.time = cz_wallclock();
        cz_unlink(UPD_TRYBOOT);
        upd_state_save(&ns);
        g_st = ns;
        CZ_LOGI(TAG, "rollback: os.txt -> slot %c (build %s, CardputerOS %s)", ns.slot, ns.build, ns.version);
    }
    cz_free(inf);
out:
    sync_all();
    cz_mutex_unlock(&upd_lock);
    return r;
}

/* ------------------------------------------------------------------ boot */
bool upd_ui_ready(void)
{
    if (!UPD_HAVE(cz_ui_running) || !cz_ui_running())
        return cz_time_ms() > 5000;     /* headless: nothing to wait for */
    return UPD_HAVE(cz_ui_foreground) && cz_ui_foreground() != NULL;
}

static void boot_prompt(void)
{
    for (int i = 0; i < 300 && !upd_ui_ready(); i++)
        cz_sleep_ms(100);
    if (upd_usbdrive_active())
        return;
    cz_update_pkg_t p;
    if (!cz_update_find(&p))
        return;
    CZ_LOGI(TAG, "update package %s (CardputerOS %s, build %s) found", p.path, p.version, p.build);
    if (UPD_HAVE(cz_ui_running) && cz_ui_running() && UPD_HAVE(cz_app_launch))
        cz_app_launch("usb", (void *)"prompt");
}

void upd_after_remount(void)
{
    cz_update_pkg_t p;
    if (cz_update_find(&p))
        CZ_LOGI(TAG, "update package %s (CardputerOS %s, build %s) found", p.path, p.version, p.build);
}

static void upd_thread(void *arg)
{
    (void)arg;
    if (g_boot == UPD_BOOT_FAILED)
        handle_failed();
    if (g_boot == UPD_BOOT_TRIAL) {
        int commit_s = cz_setting_get_int("update.commit_s", 10);
        commit_s = commit_s < 3 ? 3 : commit_s > 300 ? 300 : commit_s;
        u64 next = (u64)commit_s * 1000;
        int tries = 0;
        while (g_trial) {
            if (g_wdog && UPD_HAVE(cz_watchdog_kick))
                cz_watchdog_kick();
            /* healthy = up for commit_s with the UI running; not while the
             * card is exported over USB (os.txt cannot be written then) */
            if (cz_time_ms() >= next && upd_ui_ready() && !upd_usbdrive_active()) {
                if (do_commit(NULL, 0) == 0) {
                    char msg[64];
                    snprintf(msg, sizeof(msg), "Updated to CardputerOS %s", g_st.version);
                    notify("Software update", msg);
                    break;
                }
                if (!g_trial)
                    break;
                if (++tries == COMMIT_TRIES) {
                    /* the kernel is healthy, only the card is not: no reset,
                     * no endless polling */
                    stop_watchdog();
                    CZ_LOGE(TAG, "commit failed %d times: the next start tries again", tries);
                    notify("Update not finished", "Cannot write to the SD card. Restart to try again.");
                    break;
                }
                next = cz_time_ms() + COMMIT_RETRY_MS;
            }
            cz_sleep_ms(500);
        }
    }
    if (!g_trial)
        boot_prompt();
}

static int update_boot(void)
{
    if (UPD_HAVE(cz_pm_add_shutdown_hook))
        cz_pm_add_shutdown_hook(upd_shutdown_hook);
    if (!cz_is_mounted(UPD_SD)) {
        CZ_LOGI(TAG, "build %s (no SD card)", cz_build_id());
        return 0;
    }
    if (upd_state_load(&g_st) == 0)
        g_boot = upd_boot_decide(&g_st, cz_build_id());
    boot_slot = g_boot == UPD_BOOT_TRIAL ? g_st.slot : upd_ostxt_read();
    if (g_boot == UPD_BOOT_FAILED && g_st.prev_slot)
        boot_slot = g_st.prev_slot;
    if (g_boot == UPD_BOOT_TRIAL) {
        g_trial = true;
        g_st.tries++;
        upd_state_save(&g_st);
        sync_all();
        if (!g_st.tryboot && g_st.tries > UPD_MAX_TRIES) {
            /* os.txt was switched without a trial and this kernel keeps
             * failing after this point: go back to the old slot */
            CZ_LOGE(TAG, "build %s failed %d boots: back to slot %c", g_st.build, g_st.tries - 1,
                    g_st.prev_slot);
            g_st.state = UPD_ST_FAILED;
            snprintf(g_st.reason, sizeof(g_st.reason), "the new kernel kept failing");
            if (g_st.prev_slot == 'A' || g_st.prev_slot == 'B')
                upd_ostxt_write(g_st.prev_slot);
            upd_state_save(&g_st);
            sync_all();
            cz_reboot();
        }
        /* hardware: the PM watchdog resets a hung trial kernel; the firmware
         * then boots config.txt = the old slot.  (QEMU resets at once when
         * the watchdog is armed; czrun --fw emulates it instead.) */
        if (cz_platform() == CZ_PLATFORM_HW && UPD_HAVE(cz_watchdog_start))
            g_wdog = cz_watchdog_start(WDOG_MS) == 0;
        CZ_LOGI(TAG, "trial boot of build %s (CardputerOS %s, slot %c, try %d)%s", g_st.build, g_st.version,
                g_st.slot, g_st.tries, g_wdog ? ", watchdog armed" : "");
#ifdef CZ_TEST_PANIC_ON_BOOT
        cz_stat_t tst;
        if (cz_stat(UPD_TEST_PANIC, &tst) == 0)
            cz_panic("update: CZ_TEST_PANIC_ON_BOOT - deliberate crash in the trial boot");
#endif
    } else {
        char os = upd_ostxt_read();
        CZ_LOGI(TAG, "build %s (CardputerOS %s), os.txt slot %c, state %s", cz_build_id(), cz_os_version(),
                os ? os : '?', upd_state_name(g_st.state));
    }
    if (!cz_thread_create("update", upd_thread, NULL, 16 * 1024, CZ_PRIO_NORMAL))
        CZ_LOGE(TAG, "cannot start the update thread");
    return 0;
}
/* level FS: sorts after fs_init (".cz_initcall.5.fs_init" < "...update_boot") */
CZ_INIT(update_boot, CZ_INIT_FS);
