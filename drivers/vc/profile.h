/* Internal instrumentation for the two labs. One caller-owned aggregate. */
#pragma once
#include <cz/v3d.h>
#include <cz/tty.h>

enum { CZ_PERF_OFF, CZ_PERF_CORE, CZ_PERF_RASTER };
enum { CZ_PERF_SLOTS = 16, CZ_PERF_EVENTS = 30 };

typedef struct {
    unsigned group;
    u32 samples;
    u64 totals[CZ_PERF_EVENTS];
} cz_v3d_perf_t;

unsigned cz_perf_group(const char *name);
static inline unsigned cz_perf_source(unsigned group, unsigned slot)
{
    /* Core shares idle and fragment counts with raster. */
    if (group == CZ_PERF_CORE)
        return slot == 0 ? 13 : slot + 14;
    return slot;
}
void cz_perf_events(cz_tty_t *tty);
void cz_perf_report(cz_tty_t *tty, const cz_v3d_perf_t *p);
int cz_v3d_submit_profiled(cz_v3d_frame_t *frame, cz_v3d_stats_t *stats, cz_v3d_perf_t *p);
#ifdef CZ_LAB_SWEEP
int cz_vc_sweep_profiled(const u32 *control, cz_v3d_perf_t *p);
#endif
int cz_vc_launch_profiled(const u32 *control, cz_v3d_perf_t *p);
