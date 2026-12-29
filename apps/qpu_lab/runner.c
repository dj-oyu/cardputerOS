/* One finite, trusted program per firmware request. No raw code or addresses
 * are accepted from a console. */
#include "lab.h"
#include "profile.h"
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>

#ifdef CZ_LAB_SWEEP
enum { PREFIX_WORDS = 32, VARIANTS = 4 };
#define QLAB_USAGE "qpulab list | [profile core|raster] NAME|all | sweep"
#else
enum { PREFIX_WORDS = 0, VARIANTS = 1 };
#define QLAB_USAGE "qpulab list | [profile core|raster] NAME|all"
#endif

typedef struct {
    u64 code[QLAB_WORDS + PREFIX_WORDS];
    float input[QLAB_ROWS * QLAB_LANES];
    u32 before[16];
    float output[QLAB_LANES];
    u32 after[16];
    u32 uniforms[16];
    u32 control[16];
} job_t;

static bool running, quarantined;

static int execute(cz_tty_t *tty, job_t *job, const cz_qpu_case_t *test, unsigned group,
                   unsigned variant)
{
    unsigned pattern = 0, pad = 0;
#ifdef CZ_LAB_SWEEP
    /* Variant zero is the regular command. Cross two input patterns with
     * a fixed, independent ALU prefix. Leave uniforms, flags, VPM, r4,
     * and the program's result unchanged. */
    if (variant) {
        pattern = (variant - 1) & 2u;
        if ((variant - 1) & 1u) {
            qpu_asm_t a = {job->code, 0, PREFIX_WORDS, -1, -1, 0};
            qa_ldi_f32(&a, QPU_COND_ALWAYS, QR_R1, .5f);
            for (unsigned i = 1; i < PREFIX_WORDS; ++i) {
                if (i & 1u) qa_fadd(&a, QR_R2, QR_R1, QR_R1);
                else qa_fmul(&a, QR_R3, QR_R1, QR_R1);
            }
            if (a.n != PREFIX_WORDS) return -CZ_ENOSPC;
            pad = PREFIX_WORDS;
        }
    }
#else
    (void)variant;
#endif
    unsigned words = cz_qlab_build(test, job->code + pad);
    if (!words) return -CZ_ENOSPC;
    words += pad;
    for (unsigned i = 0; i < 16; i++)
        job->before[i] = job->after[i] = 0x3ac65a91u;
    memset(job->output, 0xff, sizeof(job->output));
    cz_qlab_inputs(job->input, pattern);
    job->uniforms[0] = CZ_DMA_BUS(job->input);
    job->uniforms[1] = CZ_DMA_BUS(job->output);
    job->control[0] = CZ_DMA_BUS(job->uniforms);
    job->control[1] = CZ_DMA_BUS(job->code);
    cz_v3d_perf_t perf = {.group = group};
    u64 start = cz_time_us();
    int rc;
#ifdef CZ_LAB_SWEEP
    if (variant) rc = cz_vc_sweep_profiled(job->control, &perf);
    else
#endif
        rc = cz_vc_launch_profiled(job->control, group ? &perf : NULL);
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
#ifdef CZ_LAB_SWEEP
    if (variant) {
        if (perf.samples != 1) return -CZ_EIO;
        cz_tty_printf(tty, "qsweep name=%s pattern=%u pad=%u rows=%u words=%u launch_us=%lu "
                      "valid=%lu tmu=%lu ic=%lu vdw=%lu vcd=%lu\n",
                      test->name, pattern, pad, test->rows, words, elapsed, perf.totals[16],
                      perf.totals[17], perf.totals[21], perf.totals[26], perf.totals[27]);
        return 0;
    }
#endif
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
    bool sweep = false;
#ifdef CZ_LAB_SWEEP
    if (!profile && !strcmp(name, "sweep")) {
        sweep = all = true;
        group = CZ_PERF_CORE;
    }
#endif
    for (unsigned i = 0; i < QLAB_COUNT; i++) {
        const cz_qpu_case_t *t = cz_qlab_case(i);
        if (!strcmp(t->name, name)) test = t;
    }
    if (argc > pos+1 || (profile && (!group || list)) || (!list && !all && !test)) {
        cz_tty_printf(tty, "usage: " QLAB_USAGE "\n");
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
            unsigned variants = sweep ? VARIANTS : 1u;
            unsigned count = (all ? QLAB_COUNT : 1u) * variants;
            for (unsigned i = 0; i < count; i++) {
                rc = execute(tty, job, all ? cz_qlab_case(i / variants) : test, group,
                             sweep ? 1u + i % variants : 0u);
                if (rc || !all) break;
                if (sweep) cz_sleep_ms(2);
                else cz_yield();
                if (cz_shell_interrupted(tty)) {
                    rc = -CZ_ECANCELED;
                    break;
                }
            }
#ifdef CZ_LAB_SWEEP
            if (!rc && sweep) cz_tty_printf(tty, "qsweep done=%u\n", count);
#endif
            if (!quarantined) cz_dma_free(job);
        }
    }
    running = false;
    return rc ? 1 : 0;
}

CZ_SHELL_CMD(qpulab, QLAB_USAGE " - standalone QPU checks", cmd_qpulab);
