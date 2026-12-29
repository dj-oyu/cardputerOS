/* Online updates and apps: the release index over HTTPS, downloads checked
 * against it, and the shell commands `update online`, `update fetch` and `pkg`.
 * Index format: ota_index.c; design: docs/modules/update.md ("Online"). */
#include "upd_priv.h"
#include <cz/tls.h>
#include <cz/crypto.h>
#include <cz/elfapp.h>
#include <cz/services.h>
#include <cz/tty.h>
#include <cz/mem.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define INDEX_MAX (64 * 1024)

/* net/tls and services/elf are optional */
extern i64 cz_http_get(const char *url, cz_http_req_t *req) UPD_WEAK;
extern i64 cz_http_get_buf(const char *url, int flags, size_t max, char **out) UPD_WEAK;
extern const char *cz_http_last_error(void) UPD_WEAK;
extern int cz_elfapp_scan(void) UPD_WEAK;
extern int cz_elfapp_forget(const char *id) UPD_WEAK;

static void seterr(char *buf, size_t n, const char *fmt, const char *arg)
{
    if (buf && n)
        snprintf(buf, n, fmt, arg ? arg : "");
}

const char *cz_ota_url(char *buf, size_t n)
{
    const char *u = cz_setting_get("update.url", "");
    const char *repo = cz_update_repo();
    if (u && *u)
        snprintf(buf, n, "%s", u);
    else if (*repo)
        snprintf(buf, n, "https://github.com/%s/releases/latest/download/" CZ_OTA_INDEX_NAME, repo);
    else
        buf[0] = 0;
    return buf;
}

static bool app_path(const cz_ota_app_t *a, char *out, size_t n)
{
    char name[96];
    if (!cz_ota_local_name(a->file, name, sizeof(name)))
        return false;
    return snprintf(out, n, "%s/%s", CZ_ELF_APP_DIR, name) < (int)n;
}

static bool file_matches(const char *path, u64 size, const u8 sha[32])
{
    cz_stat_t st;
    if (cz_stat(path, &st) < 0 || st.size != size)
        return false;
    cz_file_t *f;
    if (cz_open(path, CZ_O_RDONLY, &f) < 0)
        return false;
    cz_sha256_ctx c;
    cz_sha256_init(&c);
    u8 *buf = malloc(4096), got[32];
    ssize_t r = buf ? 1 : -1;
    while (buf && (r = cz_read(f, buf, 4096)) > 0) {
        cz_sha256_update(&c, buf, (size_t)r);
        cz_yield();                      /* a package with the compiler has 40 MB */
    }
    cz_close(f);
    free(buf);
    cz_sha256_final(&c, got);
    return r == 0 && !memcmp(got, sha, 32);
}

int cz_ota_check(cz_ota_index_t *ix, char *err, size_t errlen)
{
    memset(ix, 0, sizeof(*ix));
    if (!UPD_HAVE(cz_http_get_buf)) {
        seterr(err, errlen, "no network support in this build%s", NULL);
        return -CZ_ENOSYS;
    }
    cz_ota_url(ix->url, sizeof(ix->url));
    if (!ix->url[0]) {
        seterr(err, errlen, "no update source: set update.url%s", NULL);
        return -CZ_EINVAL;
    }
    char *text = NULL;
    i64 n = cz_http_get_buf(ix->url, 0, INDEX_MAX, &text);
    if (n < 0) {
        seterr(err, errlen, "cannot get the index: %s", cz_http_last_error());
        free(text);
        return (int)n;
    }
    char url[sizeof(ix->url)];
    memcpy(url, ix->url, sizeof(url));
    int r = cz_ota_parse(text, (size_t)n, ix, err, errlen);
    free(text);
    memcpy(ix->url, url, sizeof(url));
    if (r < 0)
        return r;
    ix->os_new = ix->os_valid && strcmp(ix->build, cz_build_id()) != 0;
    for (int i = 0; i < ix->napps; i++) {
        cz_ota_app_t *a = &ix->apps[i];
        char path[CZ_PATH_MAX];
        cz_stat_t st;
        if (a->abi >= 0 && a->abi != CZ_ELF_ABI)
            a->state = CZ_OTA_APP_INCOMPATIBLE;
        else if (!app_path(a, path, sizeof(path)) || cz_stat(path, &st) < 0)
            a->state = CZ_OTA_APP_NEW;
        else
            a->state = file_matches(path, a->size, a->sha256) ? CZ_OTA_APP_INSTALLED : CZ_OTA_APP_UPDATE;
        cz_yield();
    }
    return 0;
}

/* ---- downloads ------------------------------------------------------------------- */
typedef struct {
    cz_file_t *f;
    cz_sha256_ctx sha;
    u64 got, want;
    cz_update_progress_fn cb;
    void *ctx;
    int pct;
    bool too_big, cancelled;
} dl_t;

static int dl_data(void *arg, const void *data, size_t len)
{
    dl_t *d = arg;
    if (d->got + len > d->want) {
        d->too_big = true;
        return -CZ_EINVAL;
    }
    if (cz_write(d->f, data, len) != (ssize_t)len)
        return -CZ_EIO;
    cz_sha256_update(&d->sha, data, len);
    d->got += len;
    int pct = d->want ? (int)(d->got * 100 / d->want) : 100;
    if (d->cb && pct != d->pct) {
        d->pct = pct;
        if (d->cb(d->ctx, CZ_UPD_STAGE_WRITE, pct)) {
            d->cancelled = true;
            return -UPD_ECANCEL;
        }
    }
    return 0;
}

/* url -> dest, only if it is exactly size bytes with this SHA-256 */
static int download(const char *url, const char *dest, u64 size, const u8 sha[32], cz_update_progress_fn cb,
                    void *ctx, char *err, size_t errlen)
{
    if (!UPD_HAVE(cz_http_get)) {
        seterr(err, errlen, "no network support in this build%s", NULL);
        return -CZ_ENOSYS;
    }
    u64 total = 0, avail = 0;
    if (cz_statfs("/sd", &total, &avail) == 0 && avail < size + 256 * 1024) {
        seterr(err, errlen, "not enough space on the card%s", NULL);
        return -CZ_ENOSPC;
    }
    char part[CZ_PATH_MAX];
    if (snprintf(part, sizeof(part), "%s.part", dest) >= (int)sizeof(part))
        return -CZ_EINVAL;
    dl_t d = { .want = size, .cb = cb, .ctx = ctx, .pct = -1 };
    int r = cz_open(part, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &d.f);
    if (r < 0) {
        seterr(err, errlen, "cannot write %s", part);
        return r;
    }
    cz_sha256_init(&d.sha);
    cz_http_req_t req = { .timeout_ms = 20000, .on_data = dl_data, .arg = &d };
    i64 n = cz_http_get(url, &req);
    cz_close(d.f);
    u8 got[32];
    cz_sha256_final(&d.sha, got);
    if (n < 0 || d.got != size || memcmp(got, sha, 32)) {
        cz_unlink(part);
        if (d.cancelled)
            seterr(err, errlen, "cancelled%s", NULL);
        else if (d.too_big || (n >= 0 && d.got != size))
            seterr(err, errlen, "the download is not the size the index says%s", NULL);
        else if (n < 0)
            seterr(err, errlen, "download failed: %s", cz_http_last_error());
        else
            seterr(err, errlen, "the download does not match its SHA-256 in the index%s", NULL);
        return n < 0 ? (int)n : -CZ_EINVAL;
    }
    cz_unlink(dest);
    if ((r = cz_rename(part, dest)) < 0) {
        cz_unlink(part);
        seterr(err, errlen, "cannot rename to %s", dest);
        return r;
    }
    return 0;
}

int cz_ota_fetch_os(const cz_ota_index_t *ix, char *path, size_t pathlen, cz_update_progress_fn cb, void *ctx,
                    char *err, size_t errlen)
{
    char name[96], url[512];
    if (!ix->os_valid || !cz_ota_local_name(ix->file, name, sizeof(name)) ||
        cz_ota_file_url(ix->url, ix->file, url, sizeof(url)) < 0) {
        seterr(err, errlen, "the index offers no OS package%s", NULL);
        return -CZ_EINVAL;
    }
    cz_mkdir_p(UPD_PKGDIR);
    if (snprintf(path, pathlen, "%s/%s", UPD_PKGDIR, name) >= (int)pathlen)
        return -CZ_EINVAL;
    if (file_matches(path, ix->size, ix->sha256))
        return 0;                                   /* fetched before */
    return download(url, path, ix->size, ix->sha256, cb, ctx, err, errlen);
}

int cz_ota_install_app(cz_ota_index_t *ix, int i, cz_update_progress_fn cb, void *ctx, char *err, size_t errlen)
{
    if (i < 0 || i >= ix->napps)
        return -CZ_EINVAL;
    cz_ota_app_t *a = &ix->apps[i];
    char path[CZ_PATH_MAX], url[512];
    if (a->state == CZ_OTA_APP_INCOMPATIBLE) {
        seterr(err, errlen, "%s was built for another version of CardputerOS: update the OS first", a->title);
        return -CZ_EINVAL;
    }
    if (!app_path(a, path, sizeof(path)) || cz_ota_file_url(ix->url, a->file, url, sizeof(url)) < 0)
        return -CZ_EINVAL;
    cz_mkdir_p(CZ_ELF_APP_DIR);
    int r = download(url, path, a->size, a->sha256, cb, ctx, err, errlen);
    if (r < 0)
        return r;
    a->state = CZ_OTA_APP_INSTALLED;
    if (UPD_HAVE(cz_elfapp_scan))
        cz_elfapp_scan();
    return 0;
}

int cz_ota_remove_app(cz_ota_index_t *ix, int i, char *err, size_t errlen)
{
    if (i < 0 || i >= ix->napps)
        return -CZ_EINVAL;
    char path[CZ_PATH_MAX];
    if (!app_path(&ix->apps[i], path, sizeof(path)))
        return -CZ_EINVAL;
    int r = cz_unlink(path);
    if (r < 0) {
        seterr(err, errlen, "cannot delete %s", path);
        return r;
    }
    ix->apps[i].state = CZ_OTA_APP_NEW;
    if (UPD_HAVE(cz_elfapp_forget))
        cz_elfapp_forget(ix->apps[i].id);      /* another app of this name asks again */
    if (UPD_HAVE(cz_elfapp_scan))
        cz_elfapp_scan();
    return 0;
}

/* ---- shell ------------------------------------------------------------------------ */
typedef struct {
    cz_tty_t *t;
    int pct;
} sprog_t;

static int shell_progress(void *ctx, int stage, int pct)
{
    sprog_t *p = ctx;
    if (pct >= p->pct + 10 || pct == 100) {
        if (pct != p->pct)
            cz_tty_printf(p->t, "  downloading %3d%%\n", pct);
        p->pct = pct;
    }
    return cz_shell_interrupted(p->t);
}

static const char *const app_states[] = { "not installed", "installed", "update available", "needs a newer OS" };

static cz_ota_index_t *check(cz_tty_t *t)
{
    cz_ota_index_t *ix = cz_malloc(sizeof(*ix));
    char err[160];
    if (!ix)
        return NULL;
    int r = cz_ota_check(ix, err, sizeof(err));
    if (!strncmp(ix->url, "http://", 7))
        cz_tty_printf(t, "warning: %s is plain http: nothing proves where the files come from\n", ix->url);
    if (r < 0) {
        cz_tty_printf(t, "%s\n", err);
        cz_free(ix);
        return NULL;
    }
    return ix;
}

int upd_cmd_online(cz_tty_t *t)
{
    cz_ota_index_t *ix = check(t);
    if (!ix)
        return 1;
    cz_tty_printf(t, "index:   %s\n", ix->url);
    cz_tty_printf(t, "running: CardputerOS %s, build %s\n", cz_os_version(), cz_build_id());
    if (!ix->os_valid)
        cz_tty_printf(t, "online:  no OS package\n");
    else
        cz_tty_printf(t, "online:  CardputerOS %s, build %s, %llu KiB%s\n", ix->version, ix->build,
                      (unsigned long long)(ix->size >> 10),
                      ix->os_new ? " -> `update fetch --apply` installs it" : " (running)");
    for (int i = 0; i < ix->napps; i++)
        cz_tty_printf(t, "app %-12s %-24s %s\n", ix->apps[i].id, ix->apps[i].title, app_states[ix->apps[i].state]);
    cz_free(ix);
    return 0;
}

int upd_cmd_fetch(cz_tty_t *t, char *path, size_t pathlen)
{
    cz_ota_index_t *ix = check(t);
    if (!ix)
        return 1;
    if (!ix->os_new) {
        int rc = ix->os_valid ? 3 : 1;
        cz_tty_printf(t, ix->os_valid ? "up to date (build %s)\n" : "the index offers no OS package\n",
                      cz_build_id());
        cz_free(ix);
        return rc;
    }
    cz_tty_printf(t, "CardputerOS %s (build %s, %llu KiB)\n", ix->version, ix->build,
                  (unsigned long long)(ix->size >> 10));
    char err[160];
    sprog_t p = { t, -100 };
    int r = cz_ota_fetch_os(ix, path, pathlen, shell_progress, &p, err, sizeof(err));
    cz_free(ix);
    if (r < 0) {
        cz_tty_printf(t, "update: %s\n", err);
        return 1;
    }
    cz_tty_printf(t, "saved %s (size and SHA-256 checked)\n", path);
    return 0;
}

static int find_app(cz_ota_index_t *ix, const char *id)
{
    for (int i = 0; i < ix->napps; i++)
        if (!strcmp(ix->apps[i].id, id))
            return i;
    return -1;
}

static int cmd_pkg(cz_tty_t *t, int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "list";
    bool list = !strcmp(sub, "list"), install = !strcmp(sub, "install"), remove = !strcmp(sub, "remove"),
         upgrade = !strcmp(sub, "upgrade");
    if (!list && !install && !remove && !upgrade) {
        cz_tty_printf(t, "usage: pkg [list] | pkg install ID... | pkg remove ID... | pkg upgrade\n");
        return 2;
    }
    if ((install || remove) && argc < 3) {
        cz_tty_printf(t, "usage: pkg %s ID...\n", sub);
        return 2;
    }
    cz_ota_index_t *ix = check(t);
    if (!ix)
        return 1;
    int rc = 0;
    char err[160];
    if (list) {
        if (!ix->napps)
            cz_tty_printf(t, "the index lists no apps\n");
        for (int i = 0; i < ix->napps; i++)
            cz_tty_printf(t, "%-12s %-24s %6llu KiB  %s\n", ix->apps[i].id, ix->apps[i].title,
                          (unsigned long long)((ix->apps[i].size + 1023) >> 10), app_states[ix->apps[i].state]);
    }
    for (int k = 2; (install || remove) && k < argc; k++) {
        int i = find_app(ix, argv[k]);
        if (i < 0) {
            cz_tty_printf(t, "pkg: %s: not in the index\n", argv[k]);
            rc = 1;
            continue;
        }
        if (install && ix->apps[i].state == CZ_OTA_APP_INSTALLED) {
            cz_tty_printf(t, "%s: already installed\n", argv[k]);
            continue;
        }
        if (remove && ix->apps[i].state == CZ_OTA_APP_NEW) {
            cz_tty_printf(t, "%s: not installed\n", argv[k]);
            continue;
        }
        sprog_t p = { t, -100 };
        int r = install ? cz_ota_install_app(ix, i, shell_progress, &p, err, sizeof(err))
                        : cz_ota_remove_app(ix, i, err, sizeof(err));
        if (r < 0) {
            cz_tty_printf(t, "pkg: %s: %s\n", argv[k], err);
            rc = 1;
        } else {
            cz_tty_printf(t, "%s: %s\n", argv[k], install ? "installed" : "removed");
        }
    }
    if (upgrade) {
        int n = 0;
        for (int i = 0; i < ix->napps; i++) {
            if (ix->apps[i].state != CZ_OTA_APP_UPDATE)
                continue;
            sprog_t p = { t, -100 };
            if (cz_ota_install_app(ix, i, shell_progress, &p, err, sizeof(err)) < 0) {
                cz_tty_printf(t, "pkg: %s: %s\n", ix->apps[i].id, err);
                rc = 1;
            } else {
                cz_tty_printf(t, "%s: updated\n", ix->apps[i].id);
                n++;
            }
        }
        if (!n && !rc)
            cz_tty_printf(t, "all installed apps are up to date\n");
    }
    cz_free(ix);
    return rc;
}
CZ_SHELL_CMD(pkg, "pkg [list|install ID|remove ID|upgrade] - apps from the online release index", cmd_pkg);
