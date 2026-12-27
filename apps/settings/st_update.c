/* Settings > Software update: the OS and the apps of the online release index
 * (services/update/ota.c, docs/modules/update.md "Online updates").  Nothing
 * is fetched until the user picks "Check for updates". */
#include "settings.h"
#include <cz/update.h>
#include <cz/vfs.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

enum { R_H_OS = 1, R_RUNNING, R_SOURCE, R_CHECK, R_ONLINE, R_INSTALL, R_H_APPS, R_APP = 100 };

static struct {
    cz_ota_index_t *ix;            /* last successful check, NULL before */
    char err[160];
    char msg[64];                  /* job dialog text (updated by the progress callback) */
    int  app;                      /* app of the running job */
    volatile int pct;              /* job progress for the meter, -1 unknown */
    char path[CZ_PATH_MAX];
} U;

static void host_of(const char *url, char *out, size_t n)
{
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    size_t l = strcspn(h, "/:?#");
    snprintf(out, n, "%.*s", (int)l, h);
}

static void size_text(char *out, size_t n, u64 b)
{
    if (b >= 1024 * 1024)
        snprintf(out, n, "%llu.%llu MB", (unsigned long long)(b >> 20), (unsigned long long)((b & 0xFFFFF) * 10 >> 20));
    else
        snprintf(out, n, "%llu KB", (unsigned long long)((b + 1023) >> 10));
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    cz_ota_index_t *ix = U.ix;
    ak_row_add(p, AK_ROW_HEADER, R_H_OS, "CARDPUTEROS");
    ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_RUNNING, "This device");
    ak_row_value(r, "%s (%.8s)", cz_os_version(), cz_build_id());
    char url[256], host[64];
    cz_ota_url(url, sizeof(url));
    if (ix) {
        r = ak_row_add(p, AK_ROW_INFO, R_ONLINE, "Online");
        if (!ix->os_valid)
            ak_row_value(r, "no OS package");
        else if (!ix->os_new)
            ak_row_value(r, "up to date");
        else
            ak_row_value(r, "%s (%.8s)", ix->version, ix->build);
        if (ix->os_new) {
            r = ak_row_add(p, AK_ROW_ACTION, R_INSTALL, "Download and install");
            size_text(r->value, sizeof r->value, ix->size);
        }
    }
    r = ak_row_add(p, AK_ROW_ACTION, R_CHECK, ix ? "Check again" : "Check for updates");
    r = ak_row_add(p, AK_ROW_INFO, R_SOURCE, "Source");
    host_of(url, host, sizeof(host));
    ak_row_value(r, "%s%s", url[0] ? host : "not set", !strncmp(url, "http://", 7) ? " (http)" : "");
    if (!ix || !ix->napps)
        return;
    ak_row_add(p, AK_ROW_HEADER, R_H_APPS, "APPS");
    static const char *const st[] = { "Get", "Installed", "Update", "Needs newer OS" };
    for (int i = 0; i < ix->napps && p->nrows < AK_MAX_ROWS; i++) {
        r = ak_row_add(p, AK_ROW_ACTION, R_APP + i, ix->apps[i].title);
        r->on = ix->apps[i].state == CZ_OTA_APP_INSTALLED;
        r->disabled = ix->apps[i].state == CZ_OTA_APP_INCOMPATIBLE;
        if (ix->apps[i].state == CZ_OTA_APP_NEW || ix->apps[i].state == CZ_OTA_APP_UPDATE) {
            char sz[24];
            size_text(sz, sizeof(sz), ix->apps[i].size);
            ak_row_value(r, "%s  %s", st[ix->apps[i].state], sz);
        } else {
            ak_row_value(r, "%s", st[ix->apps[i].state & 3]);
        }
    }
}

/* ---- jobs (worker thread of ak_job_run) ------------------------------------------- */
static int progress(void *ctx, int stage, int pct)
{
    static const char *const names[] = { "Checking", "Writing", "Verifying", "Finishing" };
    const char *what = ctx ? (const char *)ctx : names[stage & 3];
    snprintf(U.msg, sizeof(U.msg), "%s...", what);
    U.pct = pct;
    return 0;
}

static int check_job(void *arg)
{
    cz_ota_index_t *ix = arg;
    return cz_ota_check(ix, U.err, sizeof(U.err));
}

static int app_job(void *arg)
{
    (void)arg;
    return cz_ota_install_app(U.ix, U.app, progress, "Downloading", U.err, sizeof(U.err));
}

static int os_job(void *arg)
{
    (void)arg;
    int r = cz_ota_fetch_os(U.ix, U.path, sizeof(U.path), progress, "Downloading", U.err, sizeof(U.err));
    if (r < 0)
        return r;
    return cz_update_install(U.path, 0, progress, NULL, U.err, sizeof(U.err));
}

static void check(void)
{
    char ip[48];
    if (!ak_ip_string(ip, sizeof(ip))) {
        ak_message("Software update", "Not connected to a network.\nConnect to WiFi first.");
        return;
    }
    cz_ota_index_t *ix = malloc(sizeof(*ix));
    if (!ix)
        return;
    U.err[0] = 0;
    int r = ak_job_run("Software update", "Checking for updates...", check_job, ix, 3000);
    if (r < 0) {
        char m[200];
        snprintf(m, sizeof(m), "Cannot check: %s", U.err[0] ? U.err : "error");
        ak_message("Software update", m);
        free(ix);
        return;
    }
    free(U.ix);
    U.ix = ix;
    if (ix->os_new)
        ak_toast("A new version is available");
    else
        ak_toast(ix->os_valid ? "CardputerOS is up to date" : "Checked");
}

static void install_os(void)
{
    cz_ota_index_t *ix = U.ix;
    cz_update_info_t *inf = malloc(sizeof(*inf));
    if (!inf)
        return;
    char msg[256], sz[24];
    bool ok = cz_update_info(inf, false) >= 0 && inf->tryboot_ok;
    if (!ok) {
        snprintf(msg, sizeof(msg), "CardputerOS %s cannot be tried safely here: %s", ix->version,
                 inf->tryboot_why[0] ? inf->tryboot_why : "no trial boot");
        free(inf);
        ak_message("Software update", msg);
        return;
    }
    free(inf);
    size_text(sz, sizeof(sz), ix->size);
    /* the dialog shows about 4 lines of 34 characters */
    snprintf(msg, sizeof(msg), "Download CardputerOS %s\n(%s) and install it?\nIf the new version fails,\n%s comes back.",
             ix->version, sz, cz_os_version());
    if (!ak_confirm("Software update", msg))
        return;
    snprintf(U.msg, sizeof(U.msg), "Downloading...");
    U.err[0] = 0;
    U.pct = -1;
    int r = ak_job_run_pct("Software update", U.msg, os_job, NULL, &U.pct);
    if (r < 0) {
        snprintf(msg, sizeof(msg), "Not installed: %s", U.err[0] ? U.err : cz_update_strerror(r));
        ak_message("Update failed", msg);
        return;
    }
    ak_busy("Software update", "Restarting into the new version...", -1, 0);
    cz_gfx_present();
    cz_sleep_ms(400);
    cz_update_reboot(U.err, sizeof(U.err));
    ak_message("Update failed", U.err);           /* only returns on error */
}

static void app_action(int i)
{
    cz_ota_app_t *a = &U.ix->apps[i];
    char msg[200], sz[24];
    size_text(sz, sizeof(sz), a->size);
    int choice = 0;                 /* 0 install/update, 1 open, 2 remove */
    if (a->state == CZ_OTA_APP_INCOMPATIBLE) {
        ak_message(a->title, "This app needs a newer CardputerOS.\nUpdate CardputerOS first.");
        return;
    }
    if (a->state == CZ_OTA_APP_NEW) {
        snprintf(msg, sizeof(msg), "Install %s (%s)?", a->title, sz);
        if (!ak_confirm("Apps", msg))
            return;
    } else {
        static const char *const upd[] = { "Update", "Open", "Remove" };
        static const char *const inst[] = { "Open", "Remove" };
        bool u = a->state == CZ_OTA_APP_UPDATE;
        int c = u ? ak_menu(a->title, upd, 3, 0) : ak_menu(a->title, inst, 2, 0);
        if (c < 0)
            return;
        choice = u ? c : c + 1;
    }
    if (choice == 1) {
        int r = cz_app_launch(a->id, NULL);
        if (r < 0)
            ak_message(a->title, "The app cannot start.");
        return;
    }
    if (choice == 2) {
        snprintf(msg, sizeof(msg), "Remove %s from the card?", a->title);
        if (!ak_confirm("Apps", msg))
            return;
        if (cz_ota_remove_app(U.ix, i, U.err, sizeof(U.err)) < 0)
            ak_message("Apps", U.err);
        else
            ak_toast("Removed");
        return;
    }
    U.app = i;
    U.err[0] = 0;
    snprintf(U.msg, sizeof(U.msg), "Downloading...");
    U.pct = -1;
    if (ak_job_run_pct("Apps", U.msg, app_job, NULL, &U.pct) < 0) {
        snprintf(msg, sizeof(msg), "Not installed: %s", U.err[0] ? U.err : "error");
        ak_message("Apps", msg);
        return;
    }
    snprintf(msg, sizeof(msg), "%s installed", a->title);
    ak_toast(msg);
}

static int on_enter(ak_page_t *p, ak_row_t *r)
{
    (void)p;
    if (r->id == R_CHECK)
        check();
    else if (r->id == R_INSTALL && U.ix)
        install_os();
    else if (r->id >= R_APP && U.ix && r->id - R_APP < U.ix->napps)
        app_action(r->id - R_APP);
    return AK_STAY;
}

static ak_page_t page = {
    .title = "Software update",
    .hint = "Enter: select   Esc: back",
    .build = build,
    .on_enter = on_enter,
};

int st_update_run(void)
{
    return ak_page_run(&page);
}

void st_update_summary(char *out, size_t n)
{
    if (U.ix && U.ix->os_new)
        snprintf(out, n, "%s available", U.ix->version);
    else
        out[0] = 0;
}
