/* Durations in microseconds as whole periods of the carrier (portable). */
#include "ir_priv.h"

int ir_plan(const u32 *d, int n, u32 hz, u32 max_periods, ir_seg_t *out, int max)
{
    u64 t = 0, done = 0;                       /* microseconds, periods since the start */
    int k = 0;
    if (!hz || !max_periods)
        return -CZ_EINVAL;
    for (int i = 0; i < n; i++) {
        t += d[i];
        u64 end = (t * hz + 500000) / 1000000;
        if (end <= done)
            end = done + 1;                    /* never drop an edge */
        for (u64 left = end - done; left; ) {
            u32 p = (u32)CZ_MIN(left, (u64)max_periods);
            if (k == max)
                return -CZ_ENOSPC;
            out[k].periods = p;
            out[k++].mark = !(i & 1);
            left -= p;
        }
        done = end;
    }
    return k;
}
