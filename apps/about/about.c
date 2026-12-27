/* System: live system monitor (CPU load, clock, temperature, memory,
 * battery, uptime, threads with CPU share and stack use) (owner: apps). */
#include "appkit.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

enum { R_LOAD = 1, R_CLOCK, R_TEMP, R_MEM, R_BAT, R_UP, R_H_SYS, R_H_THR, R_SORT, R_THREAD = 100 };

#define MAX_THR 40

static cz_thread_info_t thr[MAX_THR];
static struct {
    char name[24];
    u64  cpu_us;
} prev[MAX_THR];
static int nprev;
static u64 prev_wall_us, prev_idle_us;
static int load_pct = -1;
static u16 thr_pct10[MAX_THR];          /* per-thread CPU share, 0.1 % units */
static int nthr;
static bool sort_by_cpu = true;

static u64 prev_cpu_of(const char *name)
{
    for (int i = 0; i < nprev; i++)
        if (!strcmp(prev[i].name, name))
            return prev[i].cpu_us;
    return 0;
}

static void sample(void)
{
    u64 now = cz_time_us(), idle = cz_idle_time_us();
    u64 dt = now - prev_wall_us;
    nthr = cz_thread_list(thr, MAX_THR);
    if (nthr < 0)
        nthr = 0;
    if (prev_wall_us && dt > 0) {
        u64 di = idle - prev_idle_us;
        load_pct = di >= dt ? 0 : (int)(100 - di * 100 / dt);
        for (int i = 0; i < nthr; i++) {
            u64 p = prev_cpu_of(thr[i].name);
            u64 d = thr[i].cpu_us >= p ? thr[i].cpu_us - p : 0;
            thr_pct10[i] = (u16)CZ_MIN(1000, d * 1000 / dt);
        }
    } else {
        for (int i = 0; i < nthr; i++)
            thr_pct10[i] = 0;
    }
    nprev = nthr;
    for (int i = 0; i < nthr; i++) {
        snprintf(prev[i].name, sizeof prev[i].name, "%s", thr[i].name);
        prev[i].cpu_us = thr[i].cpu_us;
    }
    prev_wall_us = now;
    prev_idle_us = idle;
    /* sort (insertion sort, few entries) */
    for (int i = 1; i < nthr; i++)
        for (int j = i; j > 0; j--) {
            bool swap = sort_by_cpu ? thr_pct10[j] > thr_pct10[j - 1]
                                    : strcmp(thr[j].name, thr[j - 1].name) < 0;
            if (!swap)
                break;
            cz_thread_info_t t = thr[j];
            thr[j] = thr[j - 1];
            thr[j - 1] = t;
            u16 p = thr_pct10[j];
            thr_pct10[j] = thr_pct10[j - 1];
            thr_pct10[j - 1] = p;
        }
}

static void build(ak_page_t *p)
{
    sample();
    ak_page_clear(p);
    ak_row_t *r;
    ak_row_add(p, AK_ROW_HEADER, R_H_SYS, "SYSTEM");
    r = ak_row_add(p, AK_ROW_METER, R_LOAD, "CPU load");
    if (load_pct >= 0) {
        r->pct = (i16)load_pct;
        ak_row_value(r, "%d%%", load_pct);
    } else {
        r->pct = 0;
        ak_row_value(r, "...");
    }
    int mhz = ak_cpu_mhz();
    int mc = ak_cpu_temp_mc();
    r = ak_row_add(p, AK_ROW_INFO, R_CLOCK, "CPU clock");
    if (mhz > 0 && mc != INT_MIN)
        ak_row_value(r, "%d MHz, %d.%d C", mhz, mc / 1000, (mc % 1000) / 100);
    else if (mhz > 0)
        ak_row_value(r, "%d MHz", mhz);
    else
        ak_row_value(r, "unknown");
    cz_heap_stats_t hs;
    memset(&hs, 0, sizeof hs);
    cz_heap_stats(&hs);
    if (hs.total) {
        char u[16], t[16];
        ak_fmt_size(u, sizeof u, hs.used);
        ak_fmt_size(t, sizeof t, hs.total);
        r = ak_row_add(p, AK_ROW_METER, R_MEM, "Memory");
        r->pct = (i16)((u64)hs.used * 100 / hs.total);
        ak_row_value(r, "%s / %s", u, t);
    }
    cz_battery_t b = { .percent = -1, .millivolts = -1 };
    if (AK_HAVE(cz_battery_get) && cz_battery_get(&b) >= 0 && b.percent >= 0) {
        r = ak_row_add(p, AK_ROW_METER, R_BAT, "Battery");
        r->pct = (i16)b.percent;
        r->meter = b.charging ? AK_METER_CHARGING : AK_METER_LEVEL;   /* full is good */
        if (b.millivolts > 0)
            ak_row_value(r, "%d%%%s %d.%02dV", b.percent, b.charging ? "+" : "", b.millivolts / 1000,
                         b.millivolts % 1000 / 10);
        else
            ak_row_value(r, "%d%%%s", b.percent, b.charging ? " +" : "");
    }
    r = ak_row_add(p, AK_ROW_INFO, R_UP, "Uptime");
    ak_fmt_uptime(r->value, sizeof r->value, cz_time_ms() / 1000);

    char h[32];
    snprintf(h, sizeof h, "THREADS (%d)  CPU  STACK", nthr);
    ak_row_add(p, AK_ROW_HEADER, R_H_THR, h);
    for (int i = 0; i < nthr && p->nrows < AK_MAX_ROWS; i++) {
        r = ak_row_add(p, AK_ROW_INFO, R_THREAD + i, thr[i].name);
        unsigned used = (unsigned)((thr[i].stack_used_max + 1023) / 1024);
        unsigned size = (unsigned)(thr[i].stack_size / 1024);
        char st[24];
        snprintf(st, sizeof st, "%u/%u KiB", used, size);
        ak_row_value(r, "%2u.%u%%  %10s", thr_pct10[i] / 10, thr_pct10[i] % 10, st); /* columns line up */
        if (thr[i].state == 3)
            r->disabled = true;
    }
}

static bool on_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if (k->action == CZ_KEY_PRESSED && (k->ch == 's' || k->ch == 'S')) {
        sort_by_cpu = !sort_by_cpu;
        ak_toast(sort_by_cpu ? "Sorted by CPU" : "Sorted by name");
        return true;
    }
    return false;
}

static ak_page_t page = {
    .title = "System",
    .hint = "Up/Down: scroll   S: sort   Esc: exit",
    .tick_ms = 1000,
    .build = build,
    .on_key = on_key,
};

static void about_main(void *arg)
{
    (void)arg;
    prev_wall_us = 0;
    nprev = 0;
    load_pct = -1;
    ak_page_run(&page);
}

CZ_APP(about, .title = "System", .main = about_main, .glyph = 'Y', .color = CZ_RGB(88, 86, 214), .order = 90);
