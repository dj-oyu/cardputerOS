/* tests/host/v3d/qpu_sim.h — a small VideoCore IV QPU interpreter for host tests.
 *
 * Runs one 16-lane fragment batch of a program built by the drivers/vc shader headers:
 * the ALU subset those builders emit (FADD FSUB FMIN FMAX FTOI ITOF ADD SUB AND
 * OR XOR / FMUL with the 8888 and 8a..8d colour packs, MUL24, V8MIN), small immediates, load
 * immediate, branches with their three delay slots, uniforms (including
 * moving the uniform stream by writing its address), varyings, the SFU
 * (exact 1/x, 1/sqrt(x) and 2^x), TLB colour and depth writes (a condition masks
 * lanes), the TLB colour load, TMU0 lookups (through a callback), the 8a..8d
 * unpacks of r4 and the end of the program.
 *
 * It also stops with an error where the real QPU would silently compute
 * something else:
 *   - reading a regfile register the instruction before wrote,
 *   - reading r4 earlier than the third instruction after the SFU write,
 *   - a uniform read within two instructions of moving the uniform stream,
 *   - a branch, SB wait or program end inside branch delay slots,
 *   - a TLB access in the first two instructions or without the scoreboard,
 *     colour before depth, a depth write in the last instruction,
 *   - uniforms, varyings, the VPM or the TLB in the last three instructions,
 *     regfile writes with the program end, address 14 from there on,
 *   - two peripheral accesses in one instruction, r4 started again too early,
 *   - setting flags under a condition, an unknown op, address or signal.
 * qsim_run_perf can also account for instruction issue and estimated
 * waits. Keep hazard checks and the watchdog in instruction units. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "qpu_perf.h"

/* exact arithmetic, unless the test has the V3D's (lib/tgl/shader.h) */
#ifndef QSIM_SUM
#define QSIM_SUM(exact, f) (f)
#define QSIM_MUL(a, b) ((a) * (b))
#define QSIM_FN(f, of) (f)
#endif
typedef struct {
    /* inputs */
    const uint64_t *code;
    uint32_t        words;
    const uint32_t *unif;           /* the uniform stream                         */
    uint32_t        unif_words;
    uint32_t        unif_bus;       /* bus address word 0 is served at            */
    float           vary[8][16];    /* varying k for each lane: what a read gives */
    float           vary_c[8][16];  /* its C, in r5 from the next instruction on  */
    int             payload;        /* 0: W = 1, Z = 0.5                          */
    float           w[16], z[16];
    uint32_t        x_pixel[16], y_pixel[16]; /* top-down, before center offset */
    uint32_t        dst[16];        /* the tile buffer's colours (TLB colour load) */
    /* one TMU lookup of 16 lanes with the two configuration words */
    void          (*tmu)(void *ctx, const float s[16], const float t[16], const uint32_t p[2], uint32_t out[16]);
    void          (*cube)(void *ctx, const float s[16], const float t[16], const float r[16],
                          const uint32_t p[3], uint32_t out[16]);
    void           *tmu_ctx;
    const uint32_t *gather;
    uint32_t gather_bus, gather_words;
    /* outputs */
    uint32_t        vpm[64][16];    /* VPM rows: the inputs, then what was written */
    int             vpm_writes;
    uint32_t        color[16];      /* TLB colour write (r2)                      */
    int             color_writes;
    uint32_t        color_mask, depth_mask;     /* the lanes that were written        */
    uint32_t        depth[16];      /* TLB Z write                                */
    int             depth_writes;
    int             vpm_early;      /* VPM rows read < 3 instructions after setup */
    uint64_t        instructions;   /* executed, delay slots and NOPs included    */
    char            err[160];
} qsim_t;

typedef union { float f; uint32_t u; int32_t i; } qsim_w_t;

static inline float qsim_simm_f(uint32_t k, uint32_t *u, int *is_float)
{
    qsim_w_t w;
    *is_float = 0;
    if (k < 16u) { w.i = (int32_t)k; }
    else if (k < 32u) { w.i = (int32_t)k - 32; }
    else if (k < 40u) { w.f = ldexpf(1.0f, (int)k - 32); *is_float = 1; }
    else { w.f = ldexpf(1.0f, (int)k - 48); *is_float = 1; }
    *u = w.u;
    return w.f;
}

/* Out of range: undefined in C, saturated here. */
static inline int32_t qsim_ftoi(float f) { return f < 2147483648.f && f >= -2147483648.f ? (int32_t)f : f < 9e18f && f > -9e18f ? (int32_t)(uint32_t)(int64_t)f : 0; }

static inline int qsim_cond(uint32_t cond, int z, int n)
{
    switch (cond) {
    case 0: return 0;
    case 1: return 1;
    case 2: return z;
    case 3: return !z;
    case 4: return n;
    case 5: return !n;
    default: return -1;
    }
}

/* Pass a zero-initialized or warm model. Discard its partial trace on error. */
static inline int qsim_run_perf(qsim_t *s, uint64_t max_instructions, qperf_t *perf)
{
    qsim_w_t ra[32][16], rb[32][16], acc[6][16];
    int zf[16], nf[16];
    memset(ra, 0, sizeof(ra));
    memset(rb, 0, sizeof(rb));
    memset(acc, 0, sizeof(acc));
    memset(zf, 0, sizeof(zf));
    memset(nf, 0, sizeof(nf));
    for (int l = 0; l < 16; l++) {
        ra[15][l].f = s->payload ? s->w[l] : 1.0f;     /* payload W */
        rb[15][l].f = s->payload ? s->z[l] : 0.5f;     /* payload Z */
    }
    s->err[0] = 0;
    s->color_writes = s->depth_writes = s->vpm_early = 0;
    s->color_mask = s->depth_mask = 0;
    int have_sb = 0, tmu_t = 0, tmu_due = 0, tmu_head = 0;
    float tmu_tv[16] = {0}, tmu_rv[16] = {0};
    uint32_t tmu_p[3] = {0}, tmu_out[2][16];
    uint64_t vr_ready = 0;
    int vary_at = -1;
    s->instructions = 0;

    uint32_t pc = 0, unif_pos = 0, vary_pos = 0;
    int last_wa = -1, last_wb = -1;            /* regfile writes of the previous instr */
    uint64_t sfu_ready = 0, unif_ready = 0;    /* first instruction allowed to read    */
    int64_t branch_at = -1;                    /* pc to jump to after the delay slots  */
    int vr_addr = 0, vr_left = -1, vw_addr = -1;   /* VPM setups (-1: none yet)     */
    s->vpm_writes = 0;
    int delay = 0, end_in = -1;

#define QSIM_FAIL(...) do { snprintf(s->err, sizeof(s->err), __VA_ARGS__); return -1; } while (0)

    while (s->instructions < max_instructions) {
        if (pc >= s->words)
            QSIM_FAIL("pc %u past the program (%u words)", pc, s->words);
        const uint64_t w = s->code[pc];
        if (perf) qperf_step(perf, pc, w);
        const uint64_t now = s->instructions++;
        const uint32_t sig = (uint32_t)(w >> 60);
        const int in_delay = delay > 0;

        int wa_this = -1, wb_this = -1;
        if (sig == 15u) {                                   /* branch */
            if (in_delay || end_in >= 0)
                QSIM_FAIL("branch at %u inside delay slots", pc);
            const uint32_t cond = (uint32_t)(w >> 52) & 15u;
            if (!((w >> 51) & 1u) || ((w >> 50) & 1u))
                QSIM_FAIL("branch at %u: only relative, no register", pc);
            int any_z = 0, all_z = 1, any_n = 0, all_n = 1;
            for (int l = 0; l < 16; l++) {
                any_z |= zf[l]; all_z &= zf[l];
                any_n |= nf[l]; all_n &= nf[l];
            }
            int take;
            switch (cond) {
            case 0: take = all_z; break;
            case 1: take = !any_z; break;
            case 2: take = any_z; break;
            case 3: take = !all_z; break;
            case 4: take = all_n; break;
            case 5: take = !any_n; break;
            case 6: take = any_n; break;
            case 7: take = !all_n; break;
            case 15: take = 1; break;
            default: QSIM_FAIL("branch at %u: condition %u", pc, cond);
            }
            const int32_t rel = (int32_t)(uint32_t)w;
            if (rel % 8 != 0)
                QSIM_FAIL("branch at %u: offset %d not a whole instruction", pc, rel);
            branch_at = take ? (int64_t)pc + 4 + rel / 8 : -1;
            delay = 3;
            pc++;
            last_wa = last_wb = -1;
            continue;
        }

        const uint32_t unpack = (uint32_t)(w >> 57) & 7u;
        const int pm = (int)((w >> 56) & 1u);
        const uint32_t pack = (uint32_t)(w >> 52) & 15u;
        const uint32_t cond_add = (uint32_t)(w >> 49) & 7u;
        const uint32_t cond_mul = (uint32_t)(w >> 46) & 7u;
        const int sf = (int)((w >> 45) & 1u);
        const int ws = (int)((w >> 44) & 1u);
        const uint32_t waddr_add = (uint32_t)(w >> 38) & 63u;
        const uint32_t waddr_mul = (uint32_t)(w >> 32) & 63u;

        if (unpack && !(pm && unpack >= 4u))
            QSIM_FAIL("pc %u: unpack %u not modelled", pc, unpack);
        if (sig == 4u || sig == 3u) {
            if (in_delay)
                QSIM_FAIL("pc %u: signal %u inside branch delay slots", pc, sig);
        } else if (sig != 1u && sig != 5u && sig != 8u && sig != 10u && sig != 13u && sig != 14u) {
            QSIM_FAIL("pc %u: signal %u not modelled", pc, sig);
        }

        qsim_w_t res_add[16], res_mul[16];
        int add_float = 1;

        if (sig == 14u) {                                   /* load immediate */
            for (int l = 0; l < 16; l++)
                res_add[l].u = res_mul[l].u = (uint32_t)w;
            if (sf)
                QSIM_FAIL("pc %u: flags from a load immediate not modelled", pc);
        } else {
            const uint32_t op_mul = (uint32_t)(w >> 29) & 7u;
            const uint32_t op_add = (uint32_t)(w >> 24) & 31u;
            const uint32_t raddr_a = (uint32_t)(w >> 18) & 63u;
            const uint32_t raddr_b = (uint32_t)(w >> 12) & 63u;
            const uint32_t mux[4] = { (uint32_t)(w >> 9) & 7u, (uint32_t)(w >> 6) & 7u,
                                      (uint32_t)(w >> 3) & 7u, (uint32_t)w & 7u };
            const int add_used = op_add != 0u;
            const int mul_used = op_mul != 0u;
            int reads_a = 0, reads_b = 0, reads_r4 = 0;
            for (int k = 0; k < 4; k++) {
                if ((k < 2 && !add_used) || (k >= 2 && !mul_used))
                    continue;
                if (mux[k] == 6u) reads_a = 1;
                if (mux[k] == 7u) reads_b = 1;
                if (mux[k] == 4u) reads_r4 = 1;
            }
            /* regfile A source */
            qsim_w_t va[16], vb[16];
            memset(va, 0, sizeof(va));
            memset(vb, 0, sizeof(vb));
            const uint32_t io = reads_a && raddr_a >= 32u ? raddr_a : 0u;
            const uint32_t iob = reads_b && sig != 13u && raddr_b >= 32u ? raddr_b : 0u;
            if (io && io == iob)
                QSIM_FAIL("pc %u: address %u read through both ports", pc, io);
            if (end_in >= 0 || sig == 3u) {
                if (io || iob)
                    QSIM_FAIL("pc %u: address %u read in the last three instructions", pc, io ? io : iob);
                if ((reads_a && raddr_a == 14u) || (reads_b && sig != 13u && raddr_b == 14u))
                    QSIM_FAIL("pc %u: register 14 read in the last three instructions", pc);
            }
            if (reads_a) {
                if (raddr_a < 32u) {
                    if ((int)raddr_a == last_wa)
                        QSIM_FAIL("pc %u: ra%u read right after its write", pc, raddr_a);
                    memcpy(va, ra[raddr_a], sizeof(va));
                } else if (raddr_a == 32u) {
                    if (now < unif_ready)
                        QSIM_FAIL("pc %u: uniform read too soon after moving the stream", pc);
                    if (unif_pos >= s->unif_words)
                        QSIM_FAIL("pc %u: uniform %u past the stream (%u words)", pc, unif_pos,
                                  s->unif_words);
                    for (int l = 0; l < 16; l++) va[l].u = s->unif[unif_pos];
                    unif_pos++;
                } else if (raddr_a == 38u) {
                    for (int l = 0; l < 16; l++) va[l].u = l;
                } else if (raddr_a == 48u) {
                    if (vr_left <= 0)
                        QSIM_FAIL("pc %u: VPM read without a read setup (or past it)", pc);
                    if (vr_addr >= 64)
                        QSIM_FAIL("pc %u: VPM read past row 63", pc);
                    if (now < vr_ready) s->vpm_early++;
                    for (int l = 0; l < 16; l++) va[l].u = s->vpm[vr_addr][l];
                    vr_addr++;
                    vr_left--;
                } else if (raddr_a == 41u) {
                    for (int l = 0; l < 16; l++) va[l].u = s->x_pixel[l];
                } else if (raddr_a == 35u) {
                    if (vary_pos >= 8u)
                        QSIM_FAIL("pc %u: more than 8 varyings", pc);
                    for (int l = 0; l < 16; l++) va[l].f = s->vary[vary_pos][l];
                    vary_at = (int)vary_pos++;
                } else {
                    QSIM_FAIL("pc %u: raddr_a %u not modelled", pc, raddr_a);
                }
            }
            int b_float = 1;
            if (reads_b) {
                if (sig == 13u) {
                    uint32_t u;
                    (void)qsim_simm_f(raddr_b, &u, &b_float);
                    for (int l = 0; l < 16; l++) vb[l].u = u;
                } else if (raddr_b < 32u) {
                    if ((int)raddr_b == last_wb)
                        QSIM_FAIL("pc %u: rb%u read right after its write", pc, raddr_b);
                    memcpy(vb, rb[raddr_b], sizeof(vb));
                } else if (raddr_b == 32u) {
                    if (now < unif_ready || unif_pos >= s->unif_words)
                        QSIM_FAIL("pc %u: uniform %u too soon or past the stream", pc, unif_pos);
                    for (int l = 0; l < 16; l++) vb[l].u = s->unif[unif_pos];
                    unif_pos++;
                } else if (raddr_b == 41u) {
                    for (int l = 0; l < 16; l++) vb[l].u = s->y_pixel[l];
                } else if (raddr_b == 35u) {
                    if (vary_pos >= 8u)
                        QSIM_FAIL("pc %u: more than 8 varyings", pc);
                    for (int l = 0; l < 16; l++) vb[l].f = s->vary[vary_pos][l];
                    vary_at = (int)vary_pos++;
                } else {
                    QSIM_FAIL("pc %u: raddr_b %u not modelled", pc, raddr_b);
                }
            }
            if (reads_r4 && now < sfu_ready)
                QSIM_FAIL("pc %u: r4 read before the SFU result is there", pc);
            (void)b_float;

            const int rotate = sig == 13u && raddr_b >= 48u && mul_used;
            if (rotate && (raddr_b == 48u || mux[2] > 3u || mux[3] > 3u))
                QSIM_FAIL("pc %u: only immediate full vector rotation modelled", pc);
            qsim_w_t in[4][16];
            for (int k = 0; k < 4; k++) {
                for (int l = 0; l < 16; l++) {
                    const uint32_t m = mux[k];
                    const int lane = k >= 2 && rotate ? (int)((l + 64 - raddr_b) & 15) : l;
                    in[k][l] = m < 6u ? acc[m][lane] : (m == 6u ? va[l] : vb[l]);
                    if (unpack && m == 4u) {        /* a byte of r4 as 0..1 */
                        if (k < 2 ? op_add < 1u || op_add > 7u : op_mul != 1u)
                            QSIM_FAIL("pc %u: unpack into an integer operation", pc);
                        in[k][l].f = (float)(in[k][l].u >> (8u * (unpack - 4u)) & 255u) / 255.0f;
                    }
                }
            }
            for (int l = 0; l < 16; l++) {
                const qsim_w_t x = in[0][l], y = in[1][l];
                qsim_w_t r;
                r.u = 0;
                switch (op_add) {
                case 0: break;
                case 1: r.f = QSIM_SUM((double)x.f + y.f, x.f + y.f); break;
                case 2: r.f = QSIM_SUM((double)x.f - y.f, x.f - y.f); break;
                case 3: r.f = fminf(x.f, y.f); break;
                case 4: r.f = fmaxf(x.f, y.f); break;
                case 6: r.f = fmaxf(fabsf(x.f), fabsf(y.f)); break;
                case 7: r.i = qsim_ftoi(x.f); add_float = 0; break;
                case 8: r.f = (float)x.i; break;
                case 12: r.u = x.u + y.u; add_float = 0; break;
                case 13: r.u = x.u - y.u; add_float = 0; break;
                case 14: r.u = x.u >> (y.u & 31u); add_float = 0; break;
                case 17: r.u = x.u << (y.u & 31u); add_float = 0; break;
                case 20: r.u = x.u & y.u; add_float = 0; break;
                case 21: r.u = x.u | y.u; add_float = 0; break;
                case 22: r.u = x.u ^ y.u; add_float = 0; break;
                default: QSIM_FAIL("pc %u: add op %u not modelled", pc, op_add);
                }
                res_add[l] = r;
                qsim_w_t p;
                p.u = 0;
                if (op_mul == 1u) p.f = QSIM_MUL(in[2][l].f, in[3][l].f);
                else if (op_mul == 2u) p.u = (in[2][l].u & 0xffffffu) * (in[3][l].u & 0xffffffu);
                else if (op_mul == 4u) {        /* V8MIN: bytewise unsigned min */
                    p.u = 0;
                    for (int b = 0; b < 32; b += 8) {
                        const uint32_t x = (in[2][l].u >> b) & 255u, y = (in[3][l].u >> b) & 255u;
                        p.u |= (x < y ? x : y) << b;
                    }
                }
                else if (op_mul != 0u) QSIM_FAIL("pc %u: mul op %u not modelled", pc, op_mul);
                res_mul[l] = p;
            }
            if (sf) {
                if (cond_add != 1u || !add_used)
                    QSIM_FAIL("pc %u: flags only from an unconditional add", pc);
            }
            if (sig == 13u && reads_b && raddr_b >= 48u)
                QSIM_FAIL("pc %u: small immediate %u (rotation) not modelled", pc, raddr_b);
        }

        /* flags */
        if (sf) {
            for (int l = 0; l < 16; l++) {
                const uint32_t u = res_add[l].u;
                zf[l] = add_float ? ((u & 0x7fffffffu) == 0u) : (u == 0u);
                nf[l] = (int)(u >> 31);
            }
        }

        /* where the two writes may go */
        int periph = 0;
        for (int pipe = 0; pipe < 2; pipe++) {
            const uint32_t cond = pipe == 0 ? cond_add : cond_mul;
            const uint32_t waddr = pipe == 0 ? waddr_add : waddr_mul;
            if (cond == 0u || waddr == 39u)
                continue;
            const int tlb = waddr >= 44u && waddr <= 46u, sfu = waddr >= 52u && waddr <= 55u;
            if (tlb) have_sb = 1;           /* a write waits for it by itself */
            periph += tlb || sfu || waddr >= 48u;
            if (sig == 3u && waddr < 32u)
                QSIM_FAIL("pc %u: regfile write with the program end", pc);
            /* VC4 permits a TLB colour write with thread end. Keep
             * other peripheral writes out of our emitted end sequence. */
            const int end_color = sig == 3u && waddr == 46u;
            if ((sig == 3u || end_in >= 0) && (waddr == 14u || waddr == 48u || waddr == 49u || (tlb && !end_color)))
                QSIM_FAIL("pc %u: address %u written in the last three instructions", pc, waddr);
            if (tlb && now < 2u)
                QSIM_FAIL("pc %u: scoreboard wait in the first two instructions", pc);
            if (waddr == 44u && s->color_writes)
                QSIM_FAIL("pc %u: depth after colour", pc);
            if (sfu && now < sfu_ready)
                QSIM_FAIL("pc %u: SFU started while r4 is on its way", pc);
        }
        if (periph > 1)
            QSIM_FAIL("pc %u: two peripheral accesses", pc);
        if (sig == 4u && now < 2u)
            QSIM_FAIL("pc %u: scoreboard wait in the first two instructions", pc);

        /* writes (both pipes; mul is written with the pack) */
        for (int pipe = 0; pipe < 2; pipe++) {
            const uint32_t cond = pipe == 0 ? cond_add : cond_mul;
            const uint32_t waddr = pipe == 0 ? waddr_add : waddr_mul;
            qsim_w_t *res = pipe == 0 ? res_add : res_mul;
            if (cond == 0u || waddr == 39u)
                continue;
            if (qsim_cond(cond, 0, 0) < 0)
                QSIM_FAIL("pc %u: condition %u not modelled", pc, cond);
            const int to_a = pipe == 0 ? !ws : ws;
            if (waddr == 56u && !tmu_t && s->gather) {
                if (cond != 1u || tmu_due >= 2 || pipe)
                    QSIM_FAIL("pc %u: invalid direct TMU read", pc);
                uint32_t *result = tmu_out[(tmu_head + tmu_due++) & 1];
                for (int l = 0; l < 16; ++l) {
                    uint32_t off = res[l].u - s->gather_bus;
                    if ((off & 3u) || off / 4u >= s->gather_words)
                        QSIM_FAIL("pc %u: direct TMU read outside uniform storage", pc);
                    result[l] = s->gather[off / 4u];
                }
                continue;
            }
            if (waddr >= 56u && waddr <= 58u) { /* TMU0 (R), T, S */
                if (cond != 1u || now < unif_ready || unif_pos >= s->unif_words ||
                    ((waddr == 58u || tmu_t >= 2) ? !s->cube : !s->tmu))
                    QSIM_FAIL("pc %u: TMU write under a condition, past the uniforms, or no texture", pc);
                if ((waddr == 58u && tmu_t) || ((waddr == 56u) != !!(tmu_t & 1)) || tmu_due >= 2)
                    QSIM_FAIL("pc %u: TMU coordinates out of order", pc);
                tmu_p[tmu_t / 2 + (tmu_t & 1)] = s->unif[unif_pos++];
                float c[16];
                for (int l = 0; l < 16; l++) c[l] = res[l].f;
                if (waddr == 58u) { memcpy(tmu_rv, c, sizeof(c)); tmu_t = 2; }
                else if (waddr == 57u) { memcpy(tmu_tv, c, sizeof(c)); tmu_t++; }
                else {
                    uint32_t *result = tmu_out[(tmu_head + tmu_due) & 1];
                    if (tmu_t == 3) s->cube(s->tmu_ctx, c, tmu_tv, tmu_rv, tmu_p, result);
                    else s->tmu(s->tmu_ctx, c, tmu_tv, tmu_p, result);
                    tmu_t = 0;
                    tmu_due++;
                }
                continue;
            }
            for (int l = 0; l < 16; l++) {
                if (!qsim_cond(cond, zf[l], nf[l]) && cond != 1u)
                    continue;
                qsim_w_t v = res[l];
                if (pipe == 1 && pm && pack >= 4u && pack <= 7u) {
                    float f = v.f;
                    /* Model NaN as zero before converting to an integer. */
                    f = !(f > 0.0f) ? 0.0f : (f > 1.0f ? 1.0f : f);
                    /* as measured on the device to 1/32 (docs/modules/tgl.md); a tie goes down there */
                    const uint32_t byte = (uint32_t)floorf(f * 256.0f + 0.5f - floorf(f * 4.0f) / 4.0f - 1.0f / 64);
                    const uint32_t sh = (pack - 4u) * 8u;
                    if (waddr != 34u)
                        QSIM_FAIL("pc %u: colour pack only into r2", pc);
                    acc[2][l].u = (acc[2][l].u & ~(0xffu << sh)) | (byte << sh);
                    continue;
                }
                if (pipe == 1 && pm && pack == 3u) {
                    const float f = !(v.f > 0.0f) ? 0.0f : (v.f > 1.0f ? 1.0f : v.f);
                    v.u = (uint32_t)floorf(f * 256.0f + 0.5f - floorf(f * 4.0f) / 4.0f - 1.0f / 64) * 0x01010101u;
                } else if (pipe == 1 && pm)
                    QSIM_FAIL("pc %u: pack %u not modelled", pc, pack);
                if (waddr < 32u) {
                    if (waddr == 15u)
                        QSIM_FAIL("pc %u: write to the payload register", pc);
                    if (to_a) ra[waddr][l] = v; else rb[waddr][l] = v;
                } else if (waddr <= 35u) {
                    acc[waddr - 32u][l] = v;
                } else if (waddr == 40u && to_a) {
                    if (l == 0) {
                        const uint32_t off = v.u - s->unif_bus;
                        if ((off & 3u) || off / 4u >= s->unif_words)
                            QSIM_FAIL("pc %u: uniform address 0x%08x outside the stream", pc, v.u);
                        unif_pos = off / 4u;
                        unif_ready = now + 3u;
                    }
                } else if (waddr == 48u) {
                    if (vw_addr < 0)
                        QSIM_FAIL("pc %u: VPM write without a write setup", pc);
                    if (vw_addr >= 64)
                        QSIM_FAIL("pc %u: VPM write past row 63", pc);
                    s->vpm[vw_addr][l] = v.u;
                    if (l == 15) { vw_addr++; s->vpm_writes++; }
                } else if (waddr == 49u) {
                    if (l == 0) {
                        const uint32_t u = v.u;
                        if (((u >> 8) & 3u) != 2u || !((u >> 11) & 1u) || ((u >> 12) & 63u) != 1u)
                            QSIM_FAIL("pc %u: VPM setup 0x%08x: only horizontal 32-bit stride 1", pc, u);
                        if (to_a) {
                            vr_addr = (int)(u & 0xffu);
                            vr_left = (int)((u >> 20) & 15u);
                            if (vr_left == 0) vr_left = 16;
                            vr_ready = now + 3u;
                        } else {
                            vw_addr = (int)(u & 0xffu);
                        }
                    }
                } else if (waddr == 44u) {
                    s->depth[l] = v.u;
                    if (!(s->depth_mask & 0xffffu)) s->depth_writes++;
                    s->depth_mask |= 1u << l;
                } else if (waddr == 46u) {
                    s->color[l] = v.u;
                    if (!(s->color_mask & 0xffffu)) s->color_writes++;
                    s->color_mask |= 1u << l;
                } else if (waddr >= 52u && waddr <= 55u) {
                    const float x = v.f;
                    acc[4][l].f = QSIM_FN(waddr == 52u ? 1.0f / x : (waddr == 53u ? 1.0f / sqrtf(x) : waddr == 54u ? exp2f(x) : log2f(x)), v.u);
                    if (l == 15) sfu_ready = now + 3u;
                } else {
                    QSIM_FAIL("pc %u: write address %u (%s) not modelled", pc, waddr, to_a ? "A" : "B");
                }
            }
            if (waddr < 32u) {
                if (to_a) wa_this = (int)waddr; else wb_this = (int)waddr;
            }
        }
        if (vary_at >= 0) {                /* reading a varying loads its C into r5 */
            for (int l = 0; l < 16; l++) acc[5][l].f = s->vary_c[vary_at][l];
            vary_at = -1;
        }
        last_wa = wa_this;
        last_wb = wb_this;
        if (sig == 8u || sig == 10u) {              /* loads r4 for the next instruction */
            if (now < sfu_ready)
                QSIM_FAIL("pc %u: r4 loaded while an SFU result is on its way", pc);
            if (sig == 8u ? !have_sb : !tmu_due)
                QSIM_FAIL("pc %u: %s", pc, sig == 8u ? "colour load without the scoreboard" : "no texture lookup to wait for");
            for (int l = 0; l < 16; l++) acc[4][l].u = sig == 8u ? s->dst[l] : tmu_out[tmu_head][l];
            if (sig == 10u) { tmu_head ^= 1; tmu_due--; }
        }
        if (sig == 4u)
            have_sb = 1;

        if (sig == 3u)
            end_in = 2;
        else if (end_in > 0 && --end_in == 0) {
            if (tmu_t || tmu_due) QSIM_FAIL("pc %u: unfinished TMU lookup", pc);
            return 0;
        }

        pc++;
        if (delay > 0 && --delay == 0 && branch_at >= 0) {
            pc = (uint32_t)branch_at;
            branch_at = -1;
        }
    }
    QSIM_FAIL("no program end within %llu instructions", (unsigned long long)max_instructions);
#undef QSIM_FAIL
}

static inline int qsim_run(qsim_t *s, uint64_t max_instructions)
{
    return qsim_run_perf(s, max_instructions, NULL);
}
