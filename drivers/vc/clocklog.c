/* Read measured clocks immediately outside each captured CT1 pass.
 * Both observations are snapshots. Equal rates cannot rule out a change
 * within the pass. No mailbox traffic when capture is off. */
#if defined(CZ_CLOCK_BENCH) && defined(CZ_V3D_STALL_BENCH)
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/soc.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <string.h>

enum { CLOCK_CAP = 8192, AUX_PERIOD = 64 };

typedef struct {
    u64 start_us;
    u32 render_us, pre, post, arm, core;
} clock_row_t;

/* The driver holds the V3D lock throughout both hooks. Detach the table
 * under the same lock before printing, so no output occurs on the path
 * being measured and no command can free a half-written row. */
static clock_row_t *rows;
static unsigned count, dropped, errors;

static u32 measured(unsigned clock)
{
    u32 hz = 0;
    if (cz_mbox_get_clock_rate_measured(clock, &hz) < 0 || !hz) {
        errors++;
        return 0;
    }
    return hz;
}

void cz_v3d_clocklog_pre(void)
{
    if (!rows || count == CLOCK_CAP) return;
    clock_row_t *r = &rows[count];
    r->arm = r->core = 0;
    if (!(count % AUX_PERIOD)) {
        r->arm = measured(CZ_CLK_ARM);
        r->core = measured(CZ_CLK_CORE);
    }
    r->pre = measured(CZ_CLK_V3D);
}

void cz_v3d_clocklog_post(u64 start_us, u32 render_us, int rc)
{
    if (!rows) return;
    if (count == CLOCK_CAP) {
        dropped++;
        return;
    }
    clock_row_t *r = &rows[count++];
    r->post = measured(CZ_CLK_V3D);
    r->start_us = start_us;
    r->render_us = rc ? 0 : render_us;
    if (rc) errors++;
}

static int qclocklog(cz_tty_t *tty, int argc, char **argv)
{
    if (argc != 2 || cz_platform() != CZ_PLATFORM_HW) return 1;
    bool start = !strcmp(argv[1], "start");
    if (!start && strcmp(argv[1], "dump")) return 1;
    cz_v3d_lock();
    if (start) {
        if (!rows) rows = cz_malloc(CLOCK_CAP * sizeof(*rows));
        bool ok = rows != NULL;
        count = dropped = errors = 0;
        cz_v3d_unlock();
        cz_tty_printf(tty, "qclocklog %s\n", ok ? "started" : "allocation failed");
        return ok ? 0 : 1;
    }
    clock_row_t *table = rows;
    rows = NULL;
    unsigned n = count, lost = dropped, failed = errors;
    cz_v3d_unlock();
    if (!table) return 1;
    unsigned i;
    for (i = 0; i < n; i++) {
        const clock_row_t *r = &table[i];
        if (cz_tty_printf(tty, "qclock i=%u t=%llu us=%u pre=%u post=%u arm=%u core=%u\n",
                          i, (unsigned long long)r->start_us, r->render_us, r->pre,
                          r->post, r->arm, r->core) < 0) break;
        if (!(i % 32)) {
            cz_yield();
            if (cz_shell_interrupted(tty)) break;
        }
    }
    cz_free(table);
    if (i != n) return 1;
    if (cz_tty_printf(tty, "qclocklog done=%u dropped=%u errors=%u\n", n, lost, failed) < 0)
        return 1;
    return (!n || lost || failed) ? 1 : 0;
}

CZ_SHELL_CMD(qclocklog, "qclocklog start|dump - bracket stall draws with measured clocks", qclocklog);
#endif
