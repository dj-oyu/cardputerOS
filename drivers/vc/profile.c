/* VideoCoreIV-AG100-R, table 82. Numeric IDs also index the accumulated counts. */
#include "profile.h"
#include <string.h>

static const char *const events[CZ_PERF_EVENTS] = {
    "fep_no_tiles_prims", "fep_tile_prims", "fep_culled_quads", "fep_valid_quads",
    "tlb_stencil_fail_quads", "tlb_z_stencil_fail_quads", "tlb_pass_quads",
    "tlb_zero_coverage_quads", "tlb_covered_quads", "tlb_color_quads",
    "ptb_offscreen_prims", "ptb_clip_prims", "pse_reversed_prims",
    "qpu_idle_cycles", "qpu_vertex_coord_cycles", "qpu_fragment_cycles",
    "qpu_valid_cycles", "qpu_tmu_wait_cycles", "qpu_scoreboard_wait_cycles",
    "qpu_varying_wait_cycles", "icache_hits", "icache_misses", "uniform_hits",
    "uniform_misses", "tmu_quads", "tmu_misses", "vdw_wait_cycles",
    "vcd_wait_cycles", "l2_hits", "l2_misses"
};

unsigned cz_perf_group(const char *name)
{
    if (!strcmp(name, "core")) return CZ_PERF_CORE;
    if (!strcmp(name, "raster")) return CZ_PERF_RASTER;
    return CZ_PERF_OFF;
}

unsigned cz_perf_source(unsigned group, unsigned slot)
{
    /* Core shares idle and fragment counts with raster. */
    if (group == CZ_PERF_CORE)
        return slot == 0 ? 13 : slot + 14;
    return slot;
}

void cz_perf_events(cz_tty_t *tty)
{
    for (unsigned id = 0; id < CZ_PERF_EVENTS; id++) {
        const char *group = id == 13 || id == 15 ? "both" : id < 16 ? "raster" : "core";
        cz_tty_printf(tty, "%u %s %s\n", id, group, events[id]);
    }
}

static void hit_rate(cz_tty_t *tty, const char *key, u64 hits, u64 misses)
{
    u64 total = hits + misses;
    if (total) {
        unsigned tenths = (unsigned)((hits * 1000 + total / 2) / total);
        cz_tty_printf(tty, "%s_hit_pct=%u.%u\n", key, tenths / 10, tenths % 10);
    } else {
        cz_tty_printf(tty, "%s_hit_pct=n/a\n", key);
    }
}

void cz_perf_report(cz_tty_t *tty, const cz_v3d_perf_t *p)
{
    if (!p || !p->samples) return;
    cz_tty_printf(tty, "v3d profile group=%s samples=%u totals\n",
                  p->group == CZ_PERF_CORE ? "core" : "raster", p->samples);
    bool any = false;
    for (unsigned i = 0; i < CZ_PERF_SLOTS; i++) {
        unsigned id = cz_perf_source(p->group, i);
        any |= p->totals[id] != 0;
        cz_tty_printf(tty, "%s=%lu\n", events[id], p->totals[id]);
    }
    if (!any)
        cz_tty_printf(tty, "warning: all counters zero, verify hardware counting\n");
    if (p->group == CZ_PERF_CORE) {
        hit_rate(tty, "icache", p->totals[20], p->totals[21]);
        hit_rate(tty, "uniform", p->totals[22], p->totals[23]);
        hit_rate(tty, "l2", p->totals[28], p->totals[29]);
    }
}
