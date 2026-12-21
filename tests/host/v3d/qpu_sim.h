/* tests/host/v3d/qpu_sim.h — a small VideoCore IV QPU interpreter for host tests.
 *
 * Runs one 16-lane fragment batch of a program built by the drivers/vc shader headers:
 * the ALU subset those builders emit (FADD FSUB FMIN FMAX FTOI ITOF ADD SUB AND
 * OR XOR / FMUL with the 8a..8d colour pack), small immediates, load
 * immediate, branches with their three delay slots, uniforms (including
 * moving the uniform stream by writing its address), varyings, the SFU
 * (exact 1/x, 1/sqrt(x) and 2^x), TLB colour writes and the end of the program.
 *
 * It also stops with an error where the real QPU would silently compute
 * something else:
 *   - reading a regfile register the instruction before wrote,
 *   - reading r4 earlier than the third instruction after the SFU write,
 *   - a uniform read within two instructions of moving the uniform stream,
 *   - a branch, SB wait or program end inside branch delay slots,
 *   - setting flags under a condition, an unknown op, address or signal.
 * Timing is one instruction issue per instruction (what the counters report
 * is instructions, the QPU takes 4 cycles for each of them on 16 lanes). */
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    /* inputs */
    const uint64_t *code;
    uint32_t        words;
    const uint32_t *unif;           /* the uniform stream                         */
    uint32_t        unif_words;
    uint32_t        unif_bus;       /* bus address word 0 is served at            */
    float           vary[4][16];    /* varying k for each lane (C = 0, W = 1)     */
    /* outputs */
    uint32_t        vpm[64][16];    /* VPM rows: the inputs, then what was written */
    int             vpm_writes;
    uint32_t        color[16];      /* TLB colour write (r2)                      */
    int             color_writes;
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

static inline int qsim_run(qsim_t *s, uint64_t max_instructions)
{
    qsim_w_t ra[32][16], rb[32][16], acc[6][16];
    int zf[16], nf[16];
    memset(ra, 0, sizeof(ra));
    memset(rb, 0, sizeof(rb));
    memset(acc, 0, sizeof(acc));
    memset(zf, 0, sizeof(zf));
    memset(nf, 0, sizeof(nf));
    for (int l = 0; l < 16; l++) {
        ra[15][l].f = 1.0f;     /* payload W */
        rb[15][l].f = 0.5f;     /* payload Z */
    }
    s->err[0] = 0;
    s->color_writes = 0;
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

        if (unpack)
            QSIM_FAIL("pc %u: unpack %u not modelled", pc, unpack);
        if (sig == 4u || sig == 3u) {
            if (in_delay)
                QSIM_FAIL("pc %u: signal %u inside branch delay slots", pc, sig);
        } else if (sig != 1u && sig != 5u && sig != 13u && sig != 14u) {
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
                } else if (raddr_a == 48u) {
                    if (vr_left <= 0)
                        QSIM_FAIL("pc %u: VPM read without a read setup (or past it)", pc);
                    if (vr_addr >= 64)
                        QSIM_FAIL("pc %u: VPM read past row 63", pc);
                    for (int l = 0; l < 16; l++) va[l].u = s->vpm[vr_addr][l];
                    vr_addr++;
                    vr_left--;
                } else if (raddr_a == 35u) {
                    if (vary_pos >= 4u)
                        QSIM_FAIL("pc %u: more than 4 varyings", pc);
                    for (int l = 0; l < 16; l++) va[l].f = s->vary[vary_pos][l];
                    vary_pos++;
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
                    QSIM_FAIL("pc %u: uniform through raddr_b not modelled", pc);
                } else {
                    QSIM_FAIL("pc %u: raddr_b %u not modelled", pc, raddr_b);
                }
            }
            if (reads_r4 && now < sfu_ready)
                QSIM_FAIL("pc %u: r4 read before the SFU result is there", pc);
            (void)b_float;

            qsim_w_t in[4][16];
            for (int k = 0; k < 4; k++) {
                for (int l = 0; l < 16; l++) {
                    const uint32_t m = mux[k];
                    in[k][l] = m < 6u ? acc[m][l] : (m == 6u ? va[l] : vb[l]);
                }
            }
            for (int l = 0; l < 16; l++) {
                const qsim_w_t x = in[0][l], y = in[1][l];
                qsim_w_t r;
                r.u = 0;
                switch (op_add) {
                case 0: break;
                case 1: r.f = x.f + y.f; break;
                case 2: r.f = x.f - y.f; break;
                case 3: r.f = fminf(x.f, y.f); break;
                case 4: r.f = fmaxf(x.f, y.f); break;
                case 7: r.i = (int32_t)x.f; add_float = 0; break;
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
                if (op_mul == 1u) p.f = in[2][l].f * in[3][l].f;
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
            for (int l = 0; l < 16; l++) {
                if (!qsim_cond(cond, zf[l], nf[l]) && cond != 1u)
                    continue;
                qsim_w_t v = res[l];
                if (pipe == 1 && pm && pack >= 4u && pack <= 7u) {
                    float f = v.f;
                    f = f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
                    const uint32_t byte = (uint32_t)lrintf(f * 255.0f);
                    const uint32_t sh = (pack - 4u) * 8u;
                    if (waddr != 34u)
                        QSIM_FAIL("pc %u: colour pack only into r2", pc);
                    acc[2][l].u = (acc[2][l].u & ~(0xffu << sh)) | (byte << sh);
                    continue;
                }
                if (pipe == 1 && pm)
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
                        } else {
                            vw_addr = (int)(u & 0xffu);
                        }
                    }
                } else if (waddr == 44u) {
                    /* TLB Z: ignored */
                } else if (waddr == 46u) {
                    s->color[l] = v.u;
                    if (l == 15) s->color_writes++;
                } else if (waddr >= 52u && waddr <= 54u) {
                    const float x = v.f;
                    acc[4][l].f = waddr == 52u ? 1.0f / x : (waddr == 53u ? 1.0f / sqrtf(x) : exp2f(x));
                    if (l == 15) sfu_ready = now + 3u;
                } else {
                    QSIM_FAIL("pc %u: write address %u (%s) not modelled", pc, waddr, to_a ? "A" : "B");
                }
            }
            if (waddr < 32u) {
                if (to_a) wa_this = (int)waddr; else wb_this = (int)waddr;
            }
        }
        /* reading vary loads C (0 here) into r5 */
        for (int l = 0; l < 16; l++) acc[5][l].f = 0.0f;
        last_wa = wa_this;
        last_wb = wb_this;

        if (sig == 3u)
            end_in = 2;
        else if (end_in > 0 && --end_in == 0)
            return 0;

        pc++;
        if (delay > 0 && --delay == 0 && branch_at >= 0) {
            pc = (uint32_t)branch_at;
            branch_at = -1;
        }
    }
    QSIM_FAIL("no program end within %llu instructions", (unsigned long long)max_instructions);
#undef QSIM_FAIL
}
