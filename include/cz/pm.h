#pragma once

#ifdef CZ_CLOCK_BENCH
/* Diagnostic builds only, thread context. Hold ARM at the firmware maximum
 * or minimum for 1..600 seconds. Zero releases either hold immediately.
 * Wait for the PM thread before programming V3D. A hold never persists. */
int cz_pm_bench_clock(unsigned seconds);
int cz_pm_bench_low(unsigned seconds);
#endif
