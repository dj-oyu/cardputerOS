/* lib/nn/yomi_sys.c: the reading model in the kernel: one copy for everybody, and the `yomi` shell command.
 *
 * Nothing is held while nobody has the model: no memory, no thread, no timer. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cz/kernel.h>
#include <cz/services.h>
#include <cz/smp.h>
#include <cz/tty.h>
#include <cz/types.h>
#include <cz/vfs.h>
#include <cz/yomi.h>

#define MODEL "chibi-yomi-int4.gguf"

static cz_mutex_t g_lock; /* all zero is a valid mutex */
static cz_yomi *g_model;
static int g_users;

static int load(void)
{
    static const char *const dirs[] = {"/sd/system/models/", "/sd/apps/data/chimera/"};
    char path[160], *file = NULL, *words = NULL;
    size_t size = 0, wsize = 0;
    int r = -CZ_ENOENT;
    const char *set = cz_setting_get("yomi.model", "");
    if (set[0] && strlen(set) < sizeof(path) - 16) {
        snprintf(path, sizeof(path), "%s", set);
        r = cz_read_file(path, &file, &size);
    }
    for (size_t i = 0; r && i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(path, sizeof(path), "%s" MODEL, dirs[i]);
        r = cz_read_file(path, &file, &size);
    }
    if (r)
        return r == -CZ_ENOMEM ? r : -CZ_ENOENT;
    char *slash = strrchr(path, '/'); /* the English words lie next to the model; without them letters are spelled */
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "words.tsv");
    if (cz_read_file(path, &words, &wsize))
        words = NULL;
    g_model = cz_yomi_open(file, size, words); /* copies what it needs */
    free(words);
    free(file);
    return g_model ? 0 : -CZ_EINVAL;
}

int cz_yomi_acquire(const cz_yomi **y)
{
    cz_mutex_lock(&g_lock);
    int r = g_model ? 0 : load();
    if (!r) {
        g_users++;
        *y = g_model;
    }
    cz_mutex_unlock(&g_lock);
    return r;
}

void cz_yomi_release(void)
{
    cz_mutex_lock(&g_lock);
    if (g_users > 0 && --g_users == 0) {
        cz_yomi_close(g_model);
        g_model = NULL;
    }
    cz_mutex_unlock(&g_lock);
}

static uint64_t now(void) { return cz_time_us(); }
static void parallel(int n, cz_nn_fn fn, void *arg) { cz_parallel_for(n, fn, arg); }

void cz_yomi_kernel_env(cz_nn_env *env)
{
    env->parallel = parallel;
    env->cores = CZ_NN_CORES;
    env->yield = cz_yield;
    env->now_us = now;
}

/* yomi [-1] [-f] [-b] TEXT... | -i FILE: the reading; -1 one core, -f fine, -b timings and the check value of each sentence */
static int cmd_yomi(cz_tty_t *t, int argc, char **argv)
{
    bool one = false, fine = false, bench = false;
    int a = 1;
    for (; a < argc && argv[a][0] == '-' && argv[a][1] && !argv[a][2]; a++) {
        if (argv[a][1] == '1')
            one = true;
        else if (argv[a][1] == 'f')
            fine = true;
        else if (argv[a][1] == 'b')
            bench = true;
        else
            break;
    }
    char *text = NULL;
    if (a + 1 < argc && !strcmp(argv[a], "-i")) { /* the text of a file */
        size_t n = 0;
        char *file = NULL;
        if (cz_read_file(argv[a + 1], &file, &n) || !(text = malloc(n + 1))) {
            cz_tty_printf(t, "yomi: cannot read %s\n", argv[a + 1]);
            free(file);
            return 1;
        }
        memcpy(text, file, n);
        text[n] = 0;
        free(file);
    } else if (a < argc && argv[a][0] != '-') {
        size_t len = 1;
        for (int i = a; i < argc; i++)
            len += strlen(argv[i]) + 1;
        if ((text = calloc(1, len)))
            for (int i = a; i < argc; i++) {
                strcat(text, argv[i]);
                if (i + 1 < argc)
                    strcat(text, " ");
            }
    } else {
        cz_tty_puts(t, "usage: yomi [-1] [-f] [-b] TEXT... | -i FILE\n"
                       "  the reading of Japanese text (chibi-yomi); -1: one core, -f: 16-bit inputs (as the reference),\n"
                       "  -b: phonemes with pitch, time and check value of each sentence\n");
        return 1;
    }
    cz_yomi_sentence *s = malloc(sizeof(*s));
    const cz_yomi *y = NULL;
    int r = text && s ? cz_yomi_acquire(&y) : -CZ_ENOMEM;
    if (r) {
        cz_tty_printf(t, r == -CZ_ENOENT ? "yomi: no model (/sd/system/models/" MODEL ", or CHIMERA's)\n" : "yomi: cannot load the model (%d)\n", r);
        free(text);
        free(s);
        return 1;
    }
    cz_yomi_job job = {.fine = fine};
    cz_yomi_kernel_env(&job.env);
    if (one)
        job.env.parallel = NULL, job.env.cores = 1;
    job.work_size = cz_yomi_work_size(CZ_YOMI_MAX_CHARS, job.env.cores);
    job.work = malloc(job.work_size); /* NULL: each sentence takes what it needs */
    if (!job.work)
        job.work_size = 0;
    cz_pm_request_boost(3000);
    int status = 0;
    for (const char *p = text;;) {
        uint64_t t0 = cz_time_us();
        r = cz_yomi_read(y, &job, &p, s);
        if (r <= 0) {
            if (r < 0) {
                cz_tty_printf(t, "yomi: failed (%d)\n", r);
                status = 1;
            }
            break;
        }
        cz_tty_printf(t, "%s\n", s->kana);
        if (bench) {
            for (int i = 0; i < s->n_symbols; i++) {
                cz_tty_puts(t, cz_yomi_symbol_name(s->symbols[i]));
                if (s->pitch[i])
                    cz_tty_printf(t, "%d", s->pitch[i]);
                cz_tty_puts(t, i + 1 < s->n_symbols ? " " : "\n");
            }
            cz_tty_printf(t, "%d chars, %d morae, %u ms (chars %u, slots %u, accent %u us), %d cores, check %08x\n", s->chars, s->morae,
                          (unsigned)((cz_time_us() - t0 + 500) / 1000), (unsigned)s->us[0], (unsigned)s->us[1], (unsigned)s->us[2],
                          one ? 1 : cz_smp_cores(), (unsigned)s->check);
        }
        cz_pm_request_boost(3000);
    }
    if (bench)
        cz_tty_printf(t, "model %u KB, work %u KB, selftest %d\n", (unsigned)(cz_yomi_bytes(y) / 1024), (unsigned)(job.work_size / 1024),
                      cz_nn_selftest());
    free(job.work);
    cz_yomi_release();
    free(text);
    free(s);
    return status;
}
CZ_SHELL_CMD(yomi, "yomi [-1] [-f] [-b] TEXT...|-i FILE - the reading of Japanese text (chibi-yomi model)", cmd_yomi);
