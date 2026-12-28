/* Diagnostic builds only. Emit after timed work, in PCTRS order 14..29. */
#pragma once
#include <cz/tty.h>
#include <cz/v3d_stall.h>

static inline void cz_v3d_stall_log(cz_tty_t *tty, const char *app, int s, int j, int gl,
                                    unsigned i, unsigned shader, unsigned dst,
                                    const cz_v3d_stall_t *p)
{
    for (unsigned r = 0; r < 2; r++) {
        const u32 *v = r ? p->render : p->bin;
        cz_tty_printf(tty, "stall app=%s s=%d j=%d gl=%d i=%u shader=%u dst=%u phase=%s "
                      "counts=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
                      app, s, j, gl, i, shader, dst, r ? "render" : "bin",
                      v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
                      v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
    }
}
