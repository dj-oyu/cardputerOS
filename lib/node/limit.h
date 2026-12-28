#pragma once
#include <cz/mem.h>
#include <cz/tty.h>
#include <string.h>

static inline int node_memory_limit(cz_tty_t *tty, int *argc, char ***argv, size_t *limit)
{
    /* Provisional sharing policy: leave an equal share for other workloads.
     * This is a launch-time budget, not an OS reservation. */
    cz_heap_stats_t heap;
    cz_heap_stats(&heap);
    *limit = heap.free / 2;
    if (*argc > 1 && !strncmp((*argv)[1], "--memory-limit-mib=", 19)) {
        unsigned mib = 0;
        for (const char *p = (*argv)[1] + 19; *p; p++) {
            if (*p < '0' || *p > '9' || mib > 512) return 1;
            mib = mib * 10 + *p - '0';
        }
        if (!mib || mib > 512 || ((size_t)mib << 20) > *limit) {
            cz_tty_puts(tty, "node: memory limit must fit the available share\n");
            return 1;
        }
        *limit = (size_t)mib << 20;
        (*argc)--;
        (*argv)++;
    }
    return 0;
}
