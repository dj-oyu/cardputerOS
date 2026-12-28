/* One finite, trusted program per firmware request. No raw code or addresses
 * are accepted from a console. */
#include "lab.h"
#include "profile.h"
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>

typedef struct {
    u64 code[QLAB_WORDS];
    float input[QLAB_ROWS * QLAB_LANES];
    u32 before[16];
    float output[QLAB_LANES];
    u32 after[16];
    u32 uniforms[16];
    u32 control[16];
} job_t;

static bool running, quarantined;

static int execute(cz_tty_t *tty, job_t *job, const cz_qpu_case_t *test, unsigned group)
{
    unsigned words = cz_qlab_build(test, job->code);
    if (!words) return -CZ_ENOSPC;
    for (unsigned i = 0; i < 16; i++)
        job->before[i] = job->after[i] = 0x3ac65a91u;
    memset(job->output, 0xff, sizeof(job->output));
    cz_qlab_inputs(job->input, 0);
    job->uniforms[0] = CZ_DMA_BUS(job->input);
    job->uniforms[1] = CZ_DMA_BUS(job->output);
    job->control[0] = CZ_DMA_BUS(job->uniforms);
    job->control[1] = CZ_DMA_BUS(job->code);
    cz_v3d_perf_t perf = {.group = group};
    u64 start = cz_time_us();
    int rc = cz_vc_launch_profiled(job->control, group ? &perf : NULL);
    u64 elapsed = cz_time_us() - start;
    if (rc < 0) {
        quarantined = rc != -CZ_EBUSY && rc != -CZ_ENODEV && rc != -CZ_ENOSYS;
        cz_tty_printf(tty, "qpulab %s launch rc=%d%s\n", test->name, rc,
                      quarantined ? " (job retained until reboot)" : "");
        return rc;
    }
    for (unsigned i = 0; i < 16; i++) {
        if (job->before[i] != 0x3ac65a91u || job->after[i] != 0x3ac65a91u) {
            quarantined = true;
            cz_tty_printf(tty, "qpulab %s DMA guard changed, reboot required\n", test->name);
            return -CZ_EIO;
        }
    }
    unsigned lane;
    if (!cz_qlab_compare(test, job->input, job->output, &lane)) {
        cz_tty_printf(tty, "qpulab %s mismatch lane=%u bits=%08x\n",
                      test->name, lane, v3d_f32_bits(job->output[lane]));
        return -CZ_EIO;
    }
    cz_tty_printf(tty, "qpulab %s PASS lanes=16 words=%u launch_us=%lu\n",
                  test->name, words, elapsed);
    if (group) cz_perf_report(tty, &perf);
    return 0;
}

static int cmd_qpulab(cz_tty_t *tty, int argc, char **argv)
{
    bool profile = argc > 1 && !strcmp(argv[1], "profile");
    unsigned group = profile && argc > 2 ? cz_perf_group(argv[2]) : CZ_PERF_OFF;
    int pos = profile ? 3 : 1;
    const char *name = argc > pos ? argv[pos] : "list";
    const cz_qpu_case_t *test = NULL;
    bool list = !strcmp(name, "list"), all = !strcmp(name, "all");
    for (unsigned i = 0; i < QLAB_COUNT; i++) {
        const cz_qpu_case_t *t = cz_qlab_case(i);
        if (!strcmp(t->name, name)) test = t;
    }
    if (argc > pos+1 || (profile && (!group || list)) || (!list && !all && !test)) {
        cz_tty_printf(tty, "usage: qpulab list | [profile core|raster] NAME|all\n");
        return 1;
    }
    if (list) {
        for (unsigned i = 0; i < QLAB_COUNT; i++)
            cz_tty_printf(tty, "%s\n", cz_qlab_case(i)->name);
        return 0;
    }
    if (running || quarantined) {
        cz_tty_printf(tty, "qpulab: %s\n", running ? "busy" : "reboot required");
        return 1;
    }
    running = true;
    int rc = 0;
    if (cz_platform() != CZ_PLATFORM_HW || cz_v3d_init() < 0 ||
        cz_v3d_get_info()->qpu_enable_err < 0) {
        cz_tty_printf(tty, "qpulab: QPU unavailable\n");
        rc = -CZ_ENODEV;
    } else {
        job_t *job = cz_dma_alloc(sizeof(*job), 64);
        if (!job) {
            cz_tty_printf(tty, "qpulab: DMA allocation failed\n");
            rc = -CZ_ENOMEM;
        } else {
            memset(job, 0, sizeof(*job));
            for (unsigned i = 0; i < (all ? QLAB_COUNT : 1u); i++) {
                rc = execute(tty, job, all ? cz_qlab_case(i) : test, group);
                if (rc || !all) break;
                cz_yield();
                if (cz_shell_interrupted(tty)) {
                    rc = -CZ_ECANCELED;
                    break;
                }
            }
            if (!quarantined) cz_dma_free(job);
        }
    }
    running = false;
    return rc ? 1 : 0;
}

CZ_SHELL_CMD(qpulab, "qpulab list | [profile core|raster] NAME|all - standalone QPU checks", cmd_qpulab);
