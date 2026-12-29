/* Expand the lab's four procedural effects into long, replayable fragment
 * workloads. Extra arithmetic and samples leave the packed colour in r2
 * alone. No user-provided programs, addresses or counts. */
#if defined(CZ_LAB_SWEEP) && defined(CZ_V3D_STALL_BENCH)
#include <cz/board.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/v3d.h>
#include <cz/v3d_tex.h>
#include <cz/v3d_stall.h>
#include "training.h"
#include "cachefactor.h"
#include "branchfactor.h"
#include "texfactor.h"
#include "issuefactor.h"
#include "fetchfactor.h"

enum sweep_kind { TRAIN, FACTORS, ISSUE, OVERLAP, FETCH };

static int measure(cz_tty_t *tty, int argc, char **argv, enum sweep_kind kind)
{
    bool factors = kind != TRAIN, issue = kind == ISSUE, overlap = kind == OVERLAP;
    bool fetch = kind == FETCH;
    static bool busy;
    static u64 code[CZ_V3D_USER_MAX_WORDS];
    static const u32 extra[] = {0, 128, 384, 512, 768, 1024, 1536, 2048, 2688, 3200};
    static const u8 samples[] = {0, 1, 4, 4, 8, 8};
    static const u8 gap[] = {0, 0, 0, 16, 4, 24};
    const u8 units[8] = {0};
    if (busy || argc != 1 || cz_platform() != CZ_PLATFORM_HW || cz_v3d_init()) return 1;
    busy = true;
    int texture = cz_v3d_target_create(128, 128);
    int targets[] = {cz_v3d_target_create(96, 64), cz_v3d_target_create(256, 128)};
    int rc = texture <= 0 || targets[0] <= 0 || targets[1] <= 0;
    unsigned count = 0;
    const unsigned levels = fetch ? FETCH_CASES : overlap ? OVERLAP_CASES : issue ? ISSUE_CASES : 8 + CZ_ARRAY_SIZE(cache_stride);
    for (unsigned i = 0; !rc && i < (factors ? 4u : CZ_ARRAY_SIZE(extra)); i++) {
        for (unsigned j = 0; !rc && j < (factors ? levels : CZ_ARRAY_SIZE(samples)); j++) {
            unsigned effect = (i+j)%4;
            unsigned id = (i & 1) ? levels-1-j : j;
            unsigned axis = issue ? id / ISSUE_LEVELS : id < 4 ? 0 : id < 8 ? 1 : 2;
            unsigned level = issue ? id % ISSUE_LEVELS : id - axis*4;
            unsigned reads = overlap ? 8 : (issue || fetch) ? 0 : factors ? (axis == 0 ? 8 : 0) : samples[j];
            u32 n;
            if (fetch) n = fetch_program(code, id);
            else if (overlap) n = overlap_program(code, id);
            else if (issue) n = issue_program(code, axis, level);
            else if (!factors) n = training_code(code, effect, extra[i], reads, gap[j]);
            else if (axis == 0) n = locality_program(code, level);
            else if (axis == 1) n = branch_program(code, level);
            else n = cache_program(code, level);
            if (!n) { rc = -CZ_EINVAL; break; }
            for (unsigned k = 0; !rc && k < 2; k++) {
                const u32 phase = v3d_f32_bits(.25f);
                cz_v3d_pass_t pass = { .target = targets[k], .uniforms = &phase, .num_uniforms = 1,
                                       .tex = {texture}, .linear = {true} };
                cz_v3d_stall_t st;
                cz_v3d_lock();
                rc = cz_v3d_user_shader_tex(code, n, 1, units, reads);
                if (!rc) {
                    cz_v3d_stall_begin(&st, 1, NULL);
                    rc = cz_v3d_user_pass(&pass, NULL);
                    if (cz_v3d_stall_end() != 1) rc = -CZ_EIO;
                }
                cz_v3d_unlock();
                if (rc) break;
                if (fetch)
                    cz_tty_printf(tty, "fetch i=%u case=%u rep=%u words=%u path=%u counts=",
                                  count++, id, i, n, id%3);
                else if (overlap)
                    cz_tty_printf(tty, "overlap i=%u case=%u rep=%u words=%u stride=%u gap=%u counts=",
                                  count++, id, i, n, 16*(id%2), overlap_gap[id/2%3]);
                else if (issue)
                    cz_tty_printf(tty, "issue i=%u axis=%u level=%u rep=%u words=%u counts=",
                                  count++, axis, level, i, n);
                else if (factors)
                    cz_tty_printf(tty, "factor i=%u axis=%u level=%u rep=%u words=%u tex=%u stride=%u counts=",
                                  count++, axis, level, i, n, reads, axis == 2 ? cache_stride[level] : 0);
                else
                    cz_tty_printf(tty, "qtrain i=%u effect=%u words=%u tex=%u gap=%u counts=",
                                  count++, effect, n, reads, gap[j]);
                for (unsigned c = 0; c < 16; c++)
                    cz_tty_printf(tty, "%s%u", c ? "," : "", st.render[c]);
                cz_tty_printf(tty, "\n");
                cz_sleep_ms(2);
            }
        }
    }
    if (texture > 0) cz_v3d_tex_free(texture);
    for (unsigned k = 0; k < 2; k++) if (targets[k] > 0) cz_v3d_tex_free(targets[k]);
    cz_tty_printf(tty, "%s done=%u rc=%d\n", argv[0], count, rc);
    busy = false;
    return rc ? 1 : 0;
}
static int qfactor(cz_tty_t *tty, int argc, char **argv)
{
    return measure(tty, argc, argv, FACTORS);
}

static int qtrain(cz_tty_t *tty, int argc, char **argv)
{
    return measure(tty, argc, argv, TRAIN);
}

static int qissue(cz_tty_t *tty, int argc, char **argv)
{
    return measure(tty, argc, argv, ISSUE);
}

static int qoverlap(cz_tty_t *tty, int argc, char **argv)
{
    return measure(tty, argc, argv, OVERLAP);
}

static int qfetch(cz_tty_t *tty, int argc, char **argv)
{
    return measure(tty, argc, argv, FETCH);
}

CZ_SHELL_CMD(qfetch, "qfetch - texture-free instruction footprints and paths", qfetch);
CZ_SHELL_CMD(qoverlap, "qoverlap - cross instruction footprint, texture stride and result gap", qoverlap);
CZ_SHELL_CMD(qissue, "qissue - vary SFU distance, path, branch target and register use", qissue);
CZ_SHELL_CMD(qfactor, "qfactor - vary texture locality, branches and instruction placement", qfactor);
CZ_SHELL_CMD(qtrain, "qtrain - vary lab fragment code length and TMU spacing", qtrain);
#endif
