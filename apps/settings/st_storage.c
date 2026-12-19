/* Settings > Storage: SD card capacity / usage. */
#include "settings.h"
#include <cz/vfs.h>
#include <stdio.h>

enum { R_CARD = 1, R_TOTAL, R_USED, R_FREE, R_FILES, R_SETTINGS };

static bool card_stats(u64 *total, u64 *freeb)
{
    *total = *freeb = 0;
    if (!cz_is_mounted("/sd") || !AK_HAVE(cz_statfs))
        return false;
    return cz_statfs("/sd", total, freeb) >= 0 && *total > 0;
}

static void build(ak_page_t *p)
{
    ak_page_clear(p);
    u64 total, freeb;
    bool ok = card_stats(&total, &freeb);
    ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_CARD, "SD card");
    if (!cz_is_mounted("/sd")) {
        ak_row_value(r, "not inserted");
        p->hint = "Insert a FAT32 formatted card   Esc: back";
        return;
    }
    p->hint = ST_HINT_NAV;
    ak_row_value(r, ok ? "mounted at /sd" : "mounted");
    if (ok) {
        u64 used = total - freeb;
        r = ak_row_add(p, AK_ROW_INFO, R_TOTAL, "Capacity");
        ak_fmt_size(r->value, sizeof r->value, total);
        r = ak_row_add(p, AK_ROW_METER, R_USED, "Used");
        r->pct = (i16)(total ? (used * 100 + total / 2) / total : 0);
        ak_fmt_size(r->value, sizeof r->value, used);
        r = ak_row_add(p, AK_ROW_INFO, R_FREE, "Free");
        ak_fmt_size(r->value, sizeof r->value, freeb);
    }
    if (cz_app_find("files"))
        ak_row_add(p, AK_ROW_NAV, R_FILES, "Browse files");
    r = ak_row_add(p, AK_ROW_INFO, R_SETTINGS, "Settings file");
    ak_row_value(r, "/sd/system/settings.ini");
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id == R_FILES)
        cz_app_launch("files", NULL);
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Storage",
    .hint = ST_HINT_NAV,
    .tick_ms = 3000,
    .build = build,
    .on_enter = enter,
};

int st_storage_run(void)
{
    return ak_page_run(&page);
}

void st_storage_summary(char *out, size_t n)
{
    u64 total, freeb;
    if (!cz_is_mounted("/sd")) {
        snprintf(out, n, "No card");
        return;
    }
    if (!card_stats(&total, &freeb)) {
        snprintf(out, n, "Mounted");
        return;
    }
    char f[16];
    ak_fmt_size(f, sizeof f, freeb);
    snprintf(out, n, "%s free", f);
}
