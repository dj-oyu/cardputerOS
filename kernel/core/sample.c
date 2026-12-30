/* Where core 0 is, once a millisecond: a kernel with -D CZ_SAMPLE.  `sample start`, use the device, `sample FILE`; then
 * tools/sample.py KERNEL.elf FILE counts by thread and function.  The guard's timer is the clock, so it also sees code that
 * masks IRQs, and nothing while the CPU idles. */
#ifdef CZ_SAMPLE
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <stdio.h>
#include <string.h>
#include "../arch/arch.h"

#define MOST 65536u
typedef struct { char thread[12]; u32 pc, lr; } sample_t;       /* the image is below 4 GiB */
static sample_t *s;
static u32 n;
bool cz__sampling;

void cz__sample(const struct cz_regs *r)
{
    if (n == MOST)
        return;
    cz_thread_t *t = cz_thread_self();
    sample_t *p = &s[n++];
    strncpy(p->thread, t ? cz_thread_name(t) : "?", sizeof p->thread);
    p->pc = (u32)r->elr;
    p->lr = (u32)r->x[30];
}

static int cmd_sample(cz_tty_t *t, int argc, char **argv)
{
    if (argc < 2) {
        cz_tty_printf(t, "%u of %u samples\n", n, MOST);
        return 0;
    }
    cz__sampling = false;
    if (!strcmp(argv[1], "start")) {
        if (!s && !(s = cz_malloc(MOST * sizeof *s)))
            return 1;
        n = 0;
        cz__sampling = true;
        return 0;
    }
    cz_file_t *f = NULL;
    int e = cz_open(argv[1], CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    static char buf[4096];
    size_t at = 0;
    for (u32 i = 0; !e && i < n; i++) {
        at += snprintf(buf + at, sizeof buf - at, "%x %x %.12s\n", s[i].pc, s[i].lr, s[i].thread);
        if (at > sizeof buf - 64 || i + 1 == n) {
            if (cz_write(f, buf, at) != (ssize_t)at)
                e = -CZ_EIO;
            at = 0;
            cz_yield();
        }
    }
    if (f && cz_close(f) < 0)
        e = -CZ_EIO;
    cz_tty_printf(t, "%s: %d\n", argv[1], e ? e : (int)n);
    return e ? 1 : 0;
}
CZ_SHELL_CMD(sample, "sample start|FILE - where core 0 is, every ms (docs/modules/kernel.md)", cmd_sample);
#endif
