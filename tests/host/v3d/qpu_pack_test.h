/* tests/host/v3d/qpu_pack_test.h — v3d_qpu_schedule() keeps what a program does.
 *
 * Every shader of ours, and a lot of random programs, run on qpu_sim.h as
 * emitted (one operation per instruction) and as packed; the VPM, the colour
 * and the depth they write must be the same bit for bit.  The model stops on
 * what the hardware does not allow, so it also checks the packed programs
 * against the reference guide's instruction restrictions.
 * Included by test_v3d.c (uses its CHECK). */
#include "v3d_vs_shader.h"
#include "v3d_fx_shader.h"

static u32 qpt_seed = 1u;
static u32 qpt_rnd(void)
{
    qpt_seed ^= qpt_seed << 13;
    qpt_seed ^= qpt_seed >> 17;
    qpt_seed ^= qpt_seed << 5;
    return qpt_seed;
}
static float qpt_f(float lo, float hi) { return lo + (hi - lo) * (float)(qpt_rnd() & 0xffffffu) / 16777216.0f; }

/* 0: same results; else why not */
static const char *qpt_compare(const u64 *raw, u32 nraw, const u64 *packed, u32 npacked, const qsim_t *in,
                               u64 *raw_n, u64 *packed_n)
{
    static qsim_t a, b;
    a = b = *in;
    a.code = raw; a.words = nraw;
    b.code = packed; b.words = npacked;
    static char msg[240];
    if (qsim_run(&a, 100000) != 0) { snprintf(msg, sizeof(msg), "as emitted: %s", a.err); return msg; }
    if (qsim_run(&b, 100000) != 0) { snprintf(msg, sizeof(msg), "packed: %s", b.err); return msg; }
    *raw_n += a.instructions;
    *packed_n += b.instructions;
    if (b.vpm_early) return "VPM read too early after its setup";
    if (a.color_writes != b.color_writes || a.depth_writes != b.depth_writes || a.vpm_writes != b.vpm_writes)
        return "a different number of writes";
    if (memcmp(a.vpm, b.vpm, sizeof(a.vpm))) return "the VPM differs";
    if (a.color_writes && memcmp(a.color, b.color, sizeof(a.color))) return "the colour differs";
    if (a.depth_writes && memcmp(a.depth, b.depth, sizeof(a.depth))) return "the depth differs";
    return NULL;
}

static void test_pack_shaders(void)
{
    {
        u64 pair[16];
        qpu_asm_t emit = {pair, 0, 16, -1, -1, 0};
        qpu_asm_t *a = &emit;
        /* The first copy reserves ADD. The only possible pair needs it
         * to change to V8MIN while keeping its original destination. */
        QX_MOV(QR_R0, QR_R1);
        QX_A(FADD, QR_R2, QR_R3, QR_R3);
        u32 packed = v3d_qpu_schedule(pair, a->n);
        CHECK(packed == 1 && ((pair[0] >> 29) & 7u) == QPU_OP_MUL_V8MIN &&
              ((pair[0] >> 24) & 31u) == QPU_OP_ADD_FADD, "reconsider copy on first pipe");

        /* Scheduling the port-free MUL first would strand the last
         * ADD and MUL on different A ports. Reserve it for ra2. */
        a->n = 0;
        for (int i = 0; i < 3; i++)
            QX_A(FADD, QRA(10+i), QRA(i), QR_R3);
        QX_MUL(QRB(10), QR_R0, QR_R3);
        QX_MUL(QRB(11), QRA(1), QR_R3);
        QX_MUL(QRB(12), QRA(0), QR_R3);
        packed = v3d_qpu_schedule(pair, a->n);
        CHECK(packed == 3, "pair all independent ALUs across A-port conflicts");

        /* Raise the flag setter ahead of an independent three-add chain.
         * One add settles the flags, two execute in delay slots. */
        a->n = 0;
        for (int i = 0; i < 3; i++) QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_FLAGS(SUB, QR_R2, QR_R3);
        qx_branch_fwd(a, QPU_BR_ALL_ZS);
        packed = v3d_qpu_schedule(pair, a->n);
        CHECK(packed == 6 && pair[2] >> 60 == 15u && !qs_is_nop(pair[3]) &&
              !qs_is_nop(pair[4]), "use independent work to fill conditional delay slots");

        /* Even though delay slots run unconditionally, the driver
         * requires the FIFO prefix to end before the branch itself. */
        a->n = 0;
        QX_FLAGS(SUB, QR_R2, QR_R3);
        QX_MOV(QR_R0, QX_USRC);
        QX_MOV(QR_R1, QX_USRC);
        qx_branch_fwd(a, QPU_BR_ALL_ZS);
        packed = v3d_qpu_schedule(pair, a->n);
        unsigned reads = 0;
        for (u32 i = 0; i + 4 < packed; i++)
            reads += ((pair[i] >> 18) & 63u) == QPU_R_UNIF ||
                     ((pair[i] >> 12) & 63u) == QPU_R_UNIF;
        CHECK(reads == 2 && packed >= 6 && pair[packed-4] >> 60 == 15u &&
              qs_is_nop(pair[packed-3]) && qs_is_nop(pair[packed-2]) &&
              qs_is_nop(pair[packed-1]), "finish uniform reads before branch");

        /* The T and S writes consume two implicit uniforms. Both must
         * follow the explicit uniform and precede the independent adds. */
        a->n = 0;
        QX_MOV(QR_R3, QX_USRC);
        for (int i = 0; i < 4; i++) QX_A(FADD, QR_R0, QR_R0, QR_R1);
        v3d_fx_out(a, QPU_W_TMU0_T, QR_R2, QPU_COND_ALWAYS);
        v3d_fx_out(a, QPU_W_TMU0_S, QR_R3, QPU_COND_ALWAYS);
        qa_nop(a, QPU_SIG_LOAD_TMU0);
        packed = v3d_qpu_schedule(pair, a->n);
        CHECK(packed >= 7 && ((pair[1] >> 38) & 63u) == QPU_W_TMU0_T &&
              ((pair[2] >> 38) & 63u) == QPU_W_TMU0_S &&
              pair[packed-1] >> 60 == QPU_SIG_LOAD_TMU0, "prefetch TMU in FIFO order");

        /* A second lookup may pass the first result, never the
         * operation that computes one of its coordinates. */
        for (int dependent = 0; dependent < 2; dependent++) {
            a->n = 0;
            v3d_fx_out(a, QPU_W_TMU0_T, QR_R0, QPU_COND_ALWAYS);
            v3d_fx_out(a, QPU_W_TMU0_S, QR_R1, QPU_COND_ALWAYS);
            qa_nop(a, QPU_SIG_LOAD_TMU0);
            QX_MOV(QR_R2, QR_R4);
            v3d_fx_out(a, QPU_W_TMU0_T, QR_R0, QPU_COND_ALWAYS);
            v3d_fx_out(a, QPU_W_TMU0_S, dependent ? QR_R2 : QR_R1, QPU_COND_ALWAYS);
            qa_nop(a, QPU_SIG_LOAD_TMU0);
            packed = v3d_qpu_schedule(pair, a->n);
            int due = 0, peak = 0;
            for (u32 i = 0; i < packed; i++) {
                if (((pair[i] >> 38) & 63u) == QPU_W_TMU0_S) due++;
                if (pair[i] >> 60 == QPU_SIG_LOAD_TMU0) due--;
                if (due > peak) peak = due;
            }
            CHECK(!due && peak == 2 - dependent, "bounded independent TMU prefetch");
        }
    }
    static u64 raw[V3D_QS_MAX_WORDS], code[V3D_QS_MAX_WORDS];
    static const char *const name[6] = { "gouraud", "panel", "coordinate", "vertex lit", "vertex", "raytracer" };
    static const u32 limit[6] = { 12u, 30u, 38u, 68u, 42u, 341u };   /* not to get worse */
    for (int k = 0; k < 6; k++) {
        const u32 n = k == 0 ? v3d_fs_gouraud_emit(raw) : k == 1 ? v3d_fs_gouraud_panel_emit(raw) :
                      k == 2 ? v3d_cs_emit(raw) : k == 3 ? v3d_vs_emit(raw, true) :
                      k == 4 ? v3d_vs_emit(raw, false) : v3d_fs_raytrace_build_upto(raw, 99u);
        memcpy(code, raw, n * sizeof(u64));
        const u32 m = v3d_qpu_schedule(code, n);
        CHECK(m > 0u && m <= limit[k], "%s: %u -> %u words (at most %u)", name[k], n, m, limit[k]);
        if (shim_verbose)
            printf("  %-10s %4u -> %4u words\n", name[k], n, m);
        CHECK(((code[m - 3u] >> 60) & 15u) == QPU_SIG_PROG_END, "%s ends with thrend and two slots", name[k]);
        u64 ra = 0, rb = 0;
        const char *bad = NULL;
        for (int run = 0; run < 400 && !bad; run++) {
            static qsim_t in;
            static u32 unif[64];
            memset(&in, 0, sizeof(in));
            in.payload = 1;
            for (int l = 0; l < 16; l++) {
                in.w[l] = qpt_f(0.05f, 3.0f);
                in.z[l] = qpt_f(0.0f, 1.0f);
                for (int v = 0; v < 4; v++) {
                    in.vary[v][l] = qpt_f(-0.6f, 0.6f);
                    in.vary_c[v][l] = qpt_f(-0.2f, 1.0f);
                }
                for (int r = 0; r < 9; r++) {
                    const float f = qpt_f(-2.0f, 2.0f);
                    memcpy(&in.vpm[r][l], &f, 4);
                }
            }
            for (int u = 0; u < 64; u++)
                unif[u] = v3d_f32_bits(qpt_f(-2.0f, 2.0f));
            unif[15] = v3d_f32_bits(9.0f);          /* keeps w away from 0 */
            in.unif = unif;
            in.unif_words = 64;
            bad = qpt_compare(raw, n, code, m, &in, &ra, &rb);
        }
        CHECK(!bad, "%s packed: %s", name[k], bad);
    }
}

/* A random program: arithmetic on accumulators and both regfiles, small and
 * load immediates, flags and conditions, SFU, uniforms, varyings, VPM rows,
 * colour packs, copies, forward branches and a counted loop; then it writes
 * every register it used to the VPM. */
static u32 qpt_program(u64 *dst, u32 cap, bool fragment)
{
    qpu_asm_t A = { dst, 0u, cap, -1, -1, 0 };
    qpu_asm_t *a = &A;
    enum { NREG = 6 };                              /* ra0.. and rb0.. in use */
    static const u32 aop[] = { QPU_OP_ADD_FADD, QPU_OP_ADD_FSUB, QPU_OP_ADD_FMIN, QPU_OP_ADD_FMAX,
                               QPU_OP_ADD_ITOF, QPU_OP_ADD_ADD, QPU_OP_ADD_SUB, QPU_OP_ADD_SHR,
                               QPU_OP_ADD_SHL, QPU_OP_ADD_AND, QPU_OP_ADD_OR, QPU_OP_ADD_XOR };
#define QPT_REG() (qpt_rnd() % 3u == 0u ? (int)(qpt_rnd() & 3u) : \
                   (qpt_rnd() & 1u) ? QRA((int)(qpt_rnd() % NREG)) : QRB((int)(qpt_rnd() % NREG)))
    QX_LDU(QR_VR_SETUP, v3d_vpm_setup(8u, 0u));
    QX_LDU(QR_VW_SETUP, v3d_vpm_setup(0u, 0u));
    for (int k = 0; k < NREG; k++) {
        QX_LDU(QRA(k), qpt_rnd());
        QX_LDF(QRB(k), qpt_f(-4.0f, 4.0f));
    }
    for (int k = 0; k < 4; k++)
        QX_LDF(k, qpt_f(-1.0f, 2.0f));
    int unifs = 0, rows = 0, vary = 0, nbr = 0;
    bool r4 = false, r5 = false, wrote = false;
    u32 loop_at = 0;
    const bool loop = qpt_rnd() % 3u == 0u;
    if (loop) {
        QX_LDU(QRA(10), 3u);
        loop_at = qx_here(a);
    }
    const int nops = 8 + (int)(qpt_rnd() % 60u);
    u32 patch = 0;
    int patch_in = -1;
    for (int i = 0; i < nops; i++) {
        const u32 cond = qpt_rnd() % 4u ? QPU_COND_ALWAYS : QPU_COND_ZS + qpt_rnd() % 4u;
        const int d = QPT_REG(), x = QPT_REG(), y = QPT_REG();
        const bool in_loop_or_skip = loop || patch_in >= 0;    /* streams run once */
        switch (qpt_rnd() % 16u) {
        case 0: case 1: case 2: case 3:
            qx_alu(a, false, aop[qpt_rnd() % (sizeof(aop) / 4)], cond, false, d, x, y);
            break;
        case 4: case 5: case 6:
            qx_alu(a, true, qpt_rnd() % 4u ? QPU_OP_MUL_FMUL : QPU_OP_MUL_MUL24, cond, false, d, x, y);
            break;
        case 7: qx_mov(a, cond, d, x); break;
        case 8: qx_alu(a, false, aop[qpt_rnd() % 4u], cond, false, d, x, QX_SIMM((int)(qpt_rnd() % 48u))); break;
        case 9: qx_alu(a, false, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, x, y); break;
        case 10: qa_ldi_u32(a, cond, d, qpt_rnd() & 1u ? qpt_rnd() : qpt_rnd() & 15u); break;
        case 11:
            qx_mov(a, QPU_COND_ALWAYS, qpt_rnd() & 1u ? QR_SFU_RCP : QX_SFU_EXP, x);
            r4 = true;
            break;
        case 12:
            if (r4) QX_MUL(d, QR_R4, x);
            else if (r5) QX_A(FADD, d, QR_R5, x);
            break;
        case 13:
            if (!in_loop_or_skip && unifs < 20) { QX_MUL(d, x, QX_USRC); unifs++; }
            break;
        case 14:
            if (in_loop_or_skip) break;
            if (qpt_rnd() & 1u) {
                if (rows < 8 && !wrote) { QX_MOV(d, QR_VPM_RD); rows++; }
                else { QX_MOV(QR_VPM_WR, x); wrote = true; }
            } else if (vary < 4) {
                qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
                qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
                vary++;
                r5 = true;
            }
            break;
        default:
            if (qpt_rnd() & 1u) {
                qa_raw(a, v3d_qpu_pack_lane(qpt_rnd() & 3u, qpt_rnd() & 3u), -1, -1, false);
            } else if (patch_in < 0 && nbr < 3) {
                QX_FLAGS(SUB, x, y);
                patch = qx_branch_fwd(a, qpt_rnd() % 8u);
                patch_in = 1 + (int)(qpt_rnd() % 9u);
                nbr++;
            }
            break;
        }
        if (patch_in >= 0 && patch_in-- == 0) {
            a->last_wr_a = a->last_wr_b = -1;
            qa_nop(a, QPU_SIG_NONE);
            qa_nop(a, QPU_SIG_NONE);                /* the skipped code's latencies */
            qx_patch(a, patch, qx_here(a));
        }
    }
    if (patch_in >= 0) {
        qa_nop(a, QPU_SIG_NONE);
        qa_nop(a, QPU_SIG_NONE);
        qx_patch(a, patch, qx_here(a));
    }
    if (loop) {
        QX_A(SUB, QRA(10), QRA(10), QX_SIMM(1));
        qx_alu(a, false, QPU_OP_ADD_OR, QPU_COND_ALWAYS, true, QR_NOP, QRA(10), QRA(10));
        qx_branch(a, QPU_BR_ANY_ZC, loop_at);
    }
    if (r4) QX_MOV(QR_VPM_WR, QR_R4);
    if (r5) QX_MOV(QR_VPM_WR, QR_R5);
    for (int k = 0; k < 4; k++)
        QX_MOV(QR_VPM_WR, k);
    for (int k = 0; k < NREG; k++) {
        QX_MOV(QR_VPM_WR, QRA(k));
        QX_MOV(QR_VPM_WR, QRB(k));
    }
    if (fragment) {
        qa_nop(a, QPU_SIG_SB_WAIT);
        qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
        qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    }
    v3d_vs_emit_end(a);
#undef QPT_REG
    return A.n;
}

static void test_pack_random(void)
{
    static u64 raw[1024], code[1024];
    u64 ra = 0, rb = 0;
    int bad = 0, longer = 0;
    const int runs = 20000;
    for (int k = 0; k < runs && bad < 3; k++) {
        qpt_seed = 0x9e3779b9u * (u32)(k + 1);
        const u32 n = qpt_program(raw, 1024u, (k & 1) != 0);
        memcpy(code, raw, n * sizeof(u64));
        const u32 m = v3d_qpu_schedule(code, n);
        if (m == 0u || n > 1024u) {
            bad++;
            CHECK(0, "random program %d (%u words) cannot be packed", k, n);
            continue;
        }
        longer += m > n;
        static qsim_t in;
        static u32 unif[32];
        memset(&in, 0, sizeof(in));
        for (int l = 0; l < 16; l++) {
            for (int v = 0; v < 4; v++) {
                in.vary[v][l] = qpt_f(-1.0f, 1.0f);
                in.vary_c[v][l] = qpt_f(-1.0f, 1.0f);
            }
            for (int r = 0; r < 8; r++)
                in.vpm[r][l] = qpt_rnd();
        }
        for (int u = 0; u < 32; u++)
            unif[u] = v3d_f32_bits(qpt_f(-2.0f, 2.0f));
        in.unif = unif;
        in.unif_words = 32;
        const char *why = qpt_compare(raw, n, code, m, &in, &ra, &rb);
        if (why) {
            bad++;
            CHECK(0, "random program %d (%u -> %u words): %s", k, n, m, why);
        }
    }
    CHECK(bad == 0, "%d random programs do the same when packed", runs);
    CHECK(longer == 0, "no packed program is longer (%d)", longer);
    if (shim_verbose)
        printf("  random programs: %llu -> %llu instructions run\n", (unsigned long long)ra,
               (unsigned long long)rb);
}
