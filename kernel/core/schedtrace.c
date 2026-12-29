/* What the scheduler did since the boot (sched.c, NOTE), as formal/side/Replay.lean reads it.  The self test prints it to the
 * log; `schedtrace FILE` writes it, with -D CZ_SCHED_TRACE=STEPS in a kernel for the device. */
#include "sched_priv.h"
#ifdef CZ_SCHED_TRACE
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>

static u32 recorded;

bool cz__sched_text(u32 *i, char *line, size_t size)
{
    static const struct { char what; const char *word; char who, n; } W[] = {      /* n: 'n'umber, 'd'ate or none, 'r'eady, 'm'utex or none, two 'h'alves, the lower one a 'q'ueue */
        { 'i', "boot", 1, 'n' }, { 'n', "new", 1, 'n' },   { 'r', "ready", 1, 'r' }, { 'b', "block", 1, 'd' }, { 's', "sleep", 0, 'n' },
        { 'x', "exit", 0, 0 },   { '1', "one", 1, 0 },     { 'a', "all", 1, 0 },     { 'B', "abort", 1, 0 },   { 'l', "late", 0, 'n' },
        { 'g', "give", 0, 'n' }, { 'y', "stay", 0, 'n' },  { 'k', "kick", 0, 0 },    { 'p', "prio", 1, 'n' },  { 'h', "hog", 0, 'n' },
        { 'K', "pick", 2, 'n' }, { 'A', "arm", 0, 'd' },   { 'f', "fired", 0, 0 },
        { 'o', "base", 1, 'n' }, { 't', "take", 1, 0 },    { '+', "again", 1, 0 },   { '#', "busy", 1, 0 },    { 'w', "wait", 1, 0 },
        { 'u', "unlock", 1, 0 },
        /* the state as it is (runq.h, look_...) */
        { 'T', "is", 1, 'n' },   { 'D', "until", 1, 'n' }, { 'v', "in", 1, 'q' },    { 'V', "for", 1, 'm' },   { 'O', "owns", 1, 'q' },
        { 'H', "holds", 1, 'n' }, { 'N', "threads", 0, 'n' }, { 'Q', "queue", 0, 'h' }, { 'q', "place", 1, 'h' },
    };
    if (!recorded) {
        cz_irqflags_t f = cz_irq_save();
        recorded = cz__sched_nsteps;
        cz__sched_nsteps = CZ_SCHED_TRACE;       /* no more */
        cz_irq_restore(f);
        while (recorded > 1 && cz__sched_steps[recorded - 1].what != 'K')     /* full in the middle: up to the last pick */
            recorded--;
    }
    size_t at = 0;
    while (*i < recorded && at + 50 < size) {
        const cz_sched_step_t *s = &cz__sched_steps[(*i)++];
        int w = 0;
        while (W[w].what != s->what)
            w++;
        at += snprintf(line + at, size - at, at ? ";%s" : "%s", W[w].word);
        if (W[w].who == 1)
            at += snprintf(line + at, size - at, " %x", s->who);
        if (W[w].n == 'r')
            at += snprintf(line + at, size - at, " %llu %u", (unsigned long long)(s->n >> 1), (unsigned)(s->n & 1));
        else if (W[w].n == 'd' && s->n == ~0ull)
            at += snprintf(line + at, size - at, " -");
        else if (W[w].n == 'q')
            at += snprintf(line + at, size - at, " %u %x", (unsigned)(s->n >> 32), (unsigned)s->n);
        else if (W[w].n == 'h')
            at += snprintf(line + at, size - at, " %u %u", (unsigned)(s->n >> 32), (unsigned)s->n);
        else if (W[w].n == 'm')
            at += snprintf(line + at, size - at, s->n ? " %x" : " -", (unsigned)s->n);
        else if (W[w].n)
            at += snprintf(line + at, size - at, " %llu", (unsigned long long)s->n);
        if (W[w].who == 2)
            at += snprintf(line + at, size - at, s->who ? " %x" : " -", s->who);
    }
    return at > 0;
}

static int cmd_schedtrace(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 2) {
        cz_tty_printf(t, "%u of %u steps recorded; schedtrace FILE writes them and ends the recording\n",
                      recorded ? recorded : cz__sched_nsteps, (unsigned)CZ_SCHED_TRACE);
        return 0;
    }
    cz_file_t *f = NULL;
    int e = cz_open(argv[1], CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    static char buf[4096];
    size_t n = 0;
    for (u32 i = 0; !e && cz__sched_text(&i, buf + n, 512); ) {
        n += strlen(buf + n);
        buf[n++] = '\n';
        if (n > sizeof(buf) - 512 || i == recorded) {
            if (cz_write(f, buf, n) != (ssize_t)n)
                e = -CZ_EIO;
            n = 0;
            cz_yield();
        }
    }
    if (f && cz_close(f) < 0)
        e = -CZ_EIO;
    cz_tty_printf(t, e ? "%s: error %d\n" : "%s: %u steps\n", argv[1], e ? e : (int)recorded);
    return e ? 1 : 0;
}
CZ_SHELL_CMD(schedtrace, "schedtrace [FILE] - what the scheduler did since the boot (docs/modules/kernel.md)", cmd_schedtrace);
#endif
