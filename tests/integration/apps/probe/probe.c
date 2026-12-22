/* Test app for test_appmod.py: uses the parts of the app interface that need
 * the loader to be right, and crashes on request. */
#include <cz/gfx.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/tty.h>
#include <cz/ui.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int cz_probe_no_such_function(void) __attribute__((weak));

static const cz_font_t *const font = &cz_font_8x16;      /* data -> kernel data */
static const char *const names[] = { "zero", "one", "two" };   /* data -> own data */
static int (*volatile const fn)(const char *, const char *) = strcmp;    /* data -> kernel code */
static volatile u8 zeroed[100000];
static int initialised = 42;

static cz_sem_t sem;
static cz_timer_t timer;
static void on_timer(cz_timer_t *t, void *arg) { cz_sem_post(&sem); }

static u32 sums[64];
static void unit(void *arg, int i)
{
    for (u32 k = 0; k < 20000; k++)
        sums[i] += k ^ (u32)i;
}

static int by_value(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static int check(void)
{
    if (font->height != 16 || strcmp(names[2], "two") || fn("a", "a") || initialised != 42)
        return 1;
    for (size_t i = 0; i < sizeof(zeroed); i++)
        if (zeroed[i])
            return 2;
    cz_sem_init(&sem, 0);
    cz_timer_start(&timer, 20, 0, on_timer, NULL);
    if (cz_sem_wait(&sem, 1000) != 0)
        return 3;
    cz_pool_spec_t job = { .unit = unit, .n = 64 };
    if (cz_pool_run(&job) != 0)
        return 4;
    for (u32 i = 0; i < 64; i++) {
        u32 want = 0;
        for (u32 k = 0; k < 20000; k++)
            want += k ^ i;
        if (sums[i] != want)
            return 5;
    }
    int v[5] = { 5, 3, 9, 1, 7 };
    qsort(v, 5, sizeof(v[0]), by_value);
    if (v[0] != 1 || v[4] != 9 || fabsf(sinf(1.0f) - 0.841471f) > 1e-5f)
        return 6;
    void *volatile p = (void *)cz_probe_no_such_function;
    return p ? 7 : 0;
}

static volatile uintptr_t bad = 8;       /* page 0 is unmapped */

static int cmd_probe(cz_tty_t *tty, int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "crash") == 0)
        *(volatile int *)bad = 1;
    cz_tty_printf(tty, "probe: check=%d\n", check());
    return 0;
}
CZ_SHELL_CMD(probe, "probe [crash] - loader test", cmd_probe);

static void probe_main(void *arg) { cz_ui_message("Probe", "ok"); }
CZ_APP(probe, .title = "Probe", .main = probe_main, .flags = CZ_APP_F_HIDDEN);
