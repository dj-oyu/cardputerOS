/* What the CPU spent on a stretch of code: the Cortex-A53's counters, for the
 * measurements of selftest_tgl.c and selftest_parts.c. */
#ifndef TGL_SELFTEST_COUNT_H
#define TGL_SELFTEST_COUNT_H
#include <cz/types.h>
#include <cz/tty.h>

enum { TGL_EVENTS = 6 };                /* counters of an A53 */
typedef struct {
    u64 ns, cycles;                     /* cycles: 0 without counters */
    u32 ev[TGL_EVENTS];
} tgl_count_t;

/* False: the counters are missing or in use, and only ns is measured. */
bool tgl_count_open(void);
void tgl_count_close(void);
void tgl_count_begin(int set);          /* 0: instructions and misses, 1: stall cycles */
void tgl_count_end(tgl_count_t *add);   /* adds to it */
/* A table line: every figure divided by n. */
void tgl_count_head(cz_tty_t *tty, const char *what);
void tgl_count_line(cz_tty_t *tty, const char *name, const char *who, const tgl_count_t set[2], u32 n);
#endif
