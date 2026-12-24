/* drivers/vc/v3d_rt_heavy_shader.h — the heavy QPU raytracer (CZ_V3D_FS_RAYTRACE_HEAVY).
 *
 * A workload that loads the 12 QPUs for tens of milliseconds a frame, with
 * real control flow (loops, branches) and light transport the light shader
 * cannot do:
 *   - transparency: glass spheres refract (Snell, index from the sphere
 *     table), reflect by Fresnel (Schlick), totally reflect inside past the
 *     critical angle, and tint what passes through;
 *   - liquid: a rippled water surface (index 1.33) over a checkerboard
 *     floor; the floor is seen bent through it, and from below the surface
 *     shows Snell's window.  Under water, light is absorbed per channel with
 *     the distance travelled;
 *   - fog: every ray segment is ray-marched (NSTEP steps); each step tests
 *     the light against every sphere, so the fog shows light shafts and
 *     shadow volumes, in the air and (denser, blue-green) under water;
 *   - motion: the fog is a density field (banks) that the wind carries, the
 *     ripples drift with the water current (offsets from uniforms), so the
 *     shafts and the refracted floor move from frame to frame;
 *   - S samples per pixel (anti-aliasing), up to B bounces each, N spheres;
 *     a path ends when its throughput is spent, a batch when all 16 are.
 *
 * What it adds to the assembler: branches (all/any lane conditions, three
 * delay slots), labels, the SFU's exp2, and re-reading the uniform table by
 * writing the uniforms address (the driver stores the stream's own bus
 * address in word 0).
 *
 * Operands of qx_alu() may be accumulators r0..r2, regfile A/B registers or
 * small immediates; an operand pair the encoding cannot read in one
 * instruction (two different A or two different B registers, or a B register
 * next to a small immediate) goes through r3, so code here keeps r3 only
 * between instructions that need no such move.  r4 is the SFU result, r5 is
 * the varyings' C.  tests/host/v3d/rt_heavy_test.h runs this program on a
 * QPU model and compares every pixel with a C version of the same steps. */
#pragma once
#include "v3d_raytrace_shader.h"
#include <math.h>
#include "v3d_qpu_sched.h"

#define V3D_FS_RTH_MAX_WORDS 2048u

/* ---- encoding additions ---------------------------------------------------- */
enum { QPU_BR_ALL_ZS = 0, QPU_BR_ALL_ZC = 1, QPU_BR_ANY_ZS = 2, QPU_BR_ANY_ZC = 3,
       QPU_BR_ALL_NS = 4, QPU_BR_ALL_NC = 5, QPU_BR_ANY_NS = 6, QPU_BR_ANY_NC = 7,
       QPU_BR_ALWAYS = 15 };
#define QPU_SIG_BRANCH         15u
#define QPU_W_UNIFORMS_ADDRESS 40u
#define QX_UNIF_ADDR           131      /* destination id: the uniforms address */
#define QX_SFU_EXP             132      /* destination id: SFU exp2 -> r4       */
#define QX_USRC                133      /* source id: the next uniform (via A)   */
#define QX_SFU_LOG             134      /* destination id: SFU log2 -> r4       */
#define QX_SIMM(k)             (256 + (k))
#define QX_IS_SIMM(x)          ((x) >= 256)

/* Branch (sig 15): cond in bits 55:52, relative (bit 51), the link writes
 * go to NOP, the target is relative to the instruction after the three
 * delay slots, in bytes. */
static inline u64 v3d_qpu_branch(u32 cond, i32 rel_bytes)
{
    u64 w = (u64)QPU_SIG_BRANCH << V3D_QPU_SIG_SHIFT;
    w |= (u64)(cond & 15u) << 52;
    w |= 1ull << 51;
    w |= (u64)QPU_W_NOP << V3D_QPU_WADDR_ADD_SHIFT;
    w |= (u64)QPU_W_NOP << V3D_QPU_WADDR_MUL_SHIFT;
    w |= (u64)(u32)rel_bytes;
    return w;
}

/* ---- generic ALU emitter --------------------------------------------------- */
static inline void qx_alu(qpu_asm_t *a, bool mul, u32 op, u32 cond, bool sf, int dst, int s1, int s2);

static inline void qx_mov(qpu_asm_t *a, u32 cond, int dst, int src)
{
    qx_alu(a, false, QPU_OP_ADD_OR, cond, false, dst, src, src);
}

static inline void qx_alu(qpu_asm_t *a, bool mul, u32 op, u32 cond, bool sf, int dst, int s1, int s2)
{
    const bool simm = QX_IS_SIMM(s1) || QX_IS_SIMM(s2);
    /* the uniform and VPM ports read through raddr_a like an A register */
    const bool p1 = s1 == QX_USRC || s1 == QR_VPM_RD, p2 = s2 == QX_USRC || s2 == QR_VPM_RD;
    if (p1 && s1 != s2 && (qa_is_ra(s2) || p2)) { qx_mov(a, QPU_COND_ALWAYS, QR_R3, s2); s2 = QR_R3; }
    else if (p2 && s1 != s2 && qa_is_ra(s1)) { qx_mov(a, QPU_COND_ALWAYS, QR_R3, s1); s1 = QR_R3; }
    if (simm) {
        if (qa_is_rb(s1)) { qx_mov(a, QPU_COND_ALWAYS, QR_R3, s1); s1 = QR_R3; }
        if (qa_is_rb(s2)) { qx_mov(a, QPU_COND_ALWAYS, QR_R3, s2); s2 = QR_R3; }
    } else if (s1 != s2 && ((qa_is_ra(s1) && qa_is_ra(s2)) || (qa_is_rb(s1) && qa_is_rb(s2)))) {
        qx_mov(a, QPU_COND_ALWAYS, QR_R3, s2);
        s2 = QR_R3;
    }

    int ra = -1, rb = -1;
    bool r4 = false;
    u32 simm_k = QPU_R_NOP;
    u32 m[2];
    const int src[2] = { s1, s2 };
    for (int k = 0; k < 2; k++) {
        if (QX_IS_SIMM(src[k])) {
            m[k] = QPU_MUX_B;
            simm_k = (u32)(src[k] - 256);
        } else if (src[k] == QX_USRC) {
            m[k] = QPU_MUX_A;
            ra = QPU_R_UNIF;
        } else {
            m[k] = qa_src_mux(src[k], &ra, &rb, &r4);
        }
    }

    u32 waddr = QPU_W_NOP;
    bool ws = false, sfu = false;
    int wr_a = -1, wr_b = -1;
    if (dst == QX_UNIF_ADDR) {
        waddr = QPU_W_UNIFORMS_ADDRESS;
        ws = mul;                        /* the regfile-A map, either pipe   */
    } else if (dst == QX_SFU_EXP) {
        waddr = QPU_W_SFU_EXP;
        sfu = true;
    } else if (dst == QX_SFU_LOG) {
        waddr = QPU_W_SFU_LOG;
        sfu = true;
    } else if (mul) {
        qa_dest_mul(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    } else {
        qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    }
    qa_guard(a, ra, simm ? -1 : rb, r4, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(simm ? QPU_SIG_SMALL_IMM : QPU_SIG_NONE);
    i.ws = ws;
    if (mul) {
        i.cond_mul = cond;
        i.op_mul = op;
        i.waddr_mul = waddr;
        i.mux_mul_a = m[0];
        i.mux_mul_b = m[1];
    } else {
        i.cond_add = cond;
        i.sf = sf;
        i.op_add = op;
        i.waddr_add = waddr;
        i.mux_add_a = m[0];
        i.mux_add_b = m[1];
    }
    if (ra >= 0) i.raddr_a = (u32)ra;
    if (simm) i.raddr_b = simm_k;
    else if (rb >= 0) i.raddr_b = (u32)rb;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

#define QX_A(op, d, x, y)  qx_alu(a, false, QPU_OP_ADD_##op, QPU_COND_ALWAYS, false, (d), (x), (y))
#define QX_AC(c, op, d, x, y) qx_alu(a, false, QPU_OP_ADD_##op, QPU_COND_##c, false, (d), (x), (y))
#define QX_FLAGS(op, x, y) qx_alu(a, false, QPU_OP_ADD_##op, QPU_COND_ALWAYS, true, QR_NOP, (x), (y))
#define QX_MUL(d, x, y)    qx_alu(a, true, QPU_OP_MUL_FMUL, QPU_COND_ALWAYS, false, (d), (x), (y))
#define QX_MULC(c, d, x, y) qx_alu(a, true, QPU_OP_MUL_FMUL, QPU_COND_##c, false, (d), (x), (y))
#define QX_MOV(d, s)       qx_mov(a, QPU_COND_ALWAYS, (d), (s))
#define QX_MOVC(c, d, s)   qx_mov(a, QPU_COND_##c, (d), (s))
#define QX_LDF(d, f)       qa_ldi_f32(a, QPU_COND_ALWAYS, (d), (f))
#define QX_LDFC(c, d, f)   qa_ldi_f32(a, QPU_COND_##c, (d), (f))
#define QX_LDU(d, u)       qa_ldi_u32(a, QPU_COND_ALWAYS, (d), (u))

static inline void qx_unif(qpu_asm_t *a, u32 cond, int dst)
{
    bool ws = false, sfu = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, -1, -1, false, sfu);
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_add = cond;
    i.ws = ws;
    i.waddr_add = waddr;
    i.op_add = QPU_OP_ADD_OR;
    i.raddr_a = QPU_R_UNIF;
    i.mux_add_a = QPU_MUX_A;
    i.mux_add_b = QPU_MUX_A;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* Point the uniform stream at the address in `src` (lane 0); two
 * instructions pass before the next uniform read. */
static inline void qx_unif_seek(qpu_asm_t *a, int src)
{
    qx_mov(a, QPU_COND_ALWAYS, QX_UNIF_ADDR, src);
    qa_nop(a, QPU_SIG_NONE);
    qa_nop(a, QPU_SIG_NONE);
}

static inline u32 qx_here(const qpu_asm_t *a) { return a->n; }

/* Branch to instruction index `target` (backward or already known); returns
 * the index of the branch word. */
static inline u32 qx_branch(qpu_asm_t *a, u32 cond, u32 target)
{
    if (cond != QPU_BR_ALWAYS)
        qa_nop(a, QPU_SIG_NONE);       /* flags settle before the branch reads them */
    const u32 at = a->n;
    const i32 rel = ((i32)target - (i32)(at + 4u)) * 8;
    qa_raw(a, v3d_qpu_branch(cond, rel), -1, -1, false);
    for (int k = 0; k < 3; k++)
        qa_nop(a, QPU_SIG_NONE);       /* delay slots */
    return at;
}

/* Forward branch: returns its index for qx_patch(). */
static inline u32 qx_branch_fwd(qpu_asm_t *a, u32 cond)
{
    return qx_branch(a, cond, a->n + 5u);
}

static inline void qx_patch(qpu_asm_t *a, u32 at, u32 target)
{
    if (at < a->cap) {
        const u32 cond = (u32)(a->buf[at] >> 52) & 15u;
        a->buf[at] = v3d_qpu_branch(cond, ((i32)target - (i32)(at + 4u)) * 8);
    }
}

static inline void qx_sfu(qpu_asm_t *a, int which, int src)
{
    qx_mov(a, QPU_COND_ALWAYS, which, src);
}

/* dst = x1*x2 + y1*y2 + z1*z2, through r0 and r1. */
static inline void qx_dot3(qpu_asm_t *a, int dst, int x1, int y1, int z1, int x2, int y2, int z2)
{
    QX_MUL(QR_R0, x1, x2);
    QX_MUL(QR_R1, y1, y2);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_MUL(QR_R1, z1, z2);
    QX_A(FADD, dst, QR_R0, QR_R1);
}

/* The uniform layout is CZ_V3D_RTH_U_* in <cz/v3d.h>. */

/* The uniform layout is CZ_V3D_RTH_U_* in <cz/v3d.h>. */

/* ---- scene constants (the C model in tests/host/v3d uses the same) -------- */
#define RTH_EPS        0.03125f   /* ray offset off a surface                  */
#define RTH_FOG_MAX    20.0f      /* fog is marched over at most this distance */
#define RTH_WATER_IOR  1.33f
#define RTH_WAVE_AMP   0.42f     /* swell along the current                 */
#define RTH_WAVE_AMP2  0.30f     /* long streaks, drawn out along it        */
#define RTH_CHOP_AMP   0.20f     /* two short waves at angles, faster than  */
#define RTH_CHOP_AMP2  0.16f     /* the current: a river's broken surface   */
#define RTH_WAKE_AMP   1.40f     /* the turbulence behind an obstacle       */
#define RTH_HIT_FLOOR  1.0f
#define RTH_HIT_SPHERE 2.0f
#define RTH_HIT_WATER  4.0f

static const float rth_sky_base[3]  = { 0.50f, 0.66f, 0.88f };
static const float rth_sky_slope[3] = { -0.44f, -0.50f, -0.52f };
static const float rth_sun_col[3]   = { 1.0f, 0.9f, 0.5f };
static const float rth_fog_air[3]   = { 1.00f, 0.92f, 0.78f };   /* in-scatter colour */
static const float rth_fog_water[3] = { 0.16f, 0.38f, 0.30f };   /* green river water */
static const float rth_absorb[3]    = { 1.60f, 0.55f, 0.35f };   /* x water sigma     */
static const float rth_water_tint[3] = { 0.88f, 0.96f, 0.90f };
static const float rth_chk0[3]      = { 0.90f, 0.88f, 0.80f };
static const float rth_chk1[3]      = { 0.18f, 0.22f, 0.30f };

/* ---- registers ------------------------------------------------------------- */
enum {
    /* regfile A */
    H_BASE = QRA(0), H_CAM_Y = QRA(1), H_CAM_Z = QRA(2),
    H_LX = QRA(3), H_LY = QRA(4), H_LZ = QRA(5), H_FLOOR = QRA(6), H_WATER = QRA(7),
    H_NSPH = QRA(8), H_NBOUNCE = QRA(9), H_INVS = QRA(10),
    H_SX = QRA(11), H_SY = QRA(12), H_JPTR = QRA(13), H_CNT_S = QRA(14),
    /* QRA(15): payload W */
    H_ACC_R = QRA(16), H_ACC_G = QRA(17), H_ACC_B = QRA(18), H_CNT_B = QRA(19),
    H_RO_X = QRA(20), H_RO_Y = QRA(21), H_RO_Z = QRA(22),
    H_THR_R = QRA(23), H_THR_G = QRA(24), H_THR_B = QRA(25),
    H_COL_R = QRA(26), H_COL_G = QRA(27), H_COL_B = QRA(28),
    H_CNT_K = QRA(29), H_WAVE = QRA(30), H_NSTEP = QRA(31),
    /* regfile B */
    H_RD_X = QRB(0), H_RD_Y = QRB(1), H_RD_Z = QRB(2), H_BEST_T = QRB(3), H_HIT = QRB(4),
    H_HC_X = QRB(5), H_HC_Y = QRB(6), H_HC_Z = QRB(7),
    H_SC_X = QRB(8), H_SC_Y = QRB(9), H_SC_Z = QRB(10),
    H_OC_X = QRB(11), H_OC_Y = QRB(12), H_OC_Z = QRB(13), H_B = QRB(14),
    /* QRB(15): payload Z */
    H_HM_R = QRB(16), H_HM_G = QRB(17), H_HM_B = QRB(18), H_HM_F = QRB(19),
    H_P_X = QRB(20), H_P_Y = QRB(21), H_P_Z = QRB(22),
    H_N_X = QRB(23), H_N_Y = QRB(24), H_N_Z = QRB(25), H_SHAD = QRB(26),
    H_RR_X = QRB(27), H_RR_Y = QRB(28), H_RR_Z = QRB(29), H_T1 = QRB(30), H_T2 = QRB(31),
};

#define S0     QX_SIMM(QPU_SIMM_0)
#define S1F    QX_SIMM(QPU_SIMM_1_0)
#define S2F    QX_SIMM(QPU_SIMM_2_0)
#define S4F    QX_SIMM(QPU_SIMM_4_0)
#define SHALF  QX_SIMM(QPU_SIMM_0_5)
#define SQUART QX_SIMM(QPU_SIMM_0_25)
#define SEPS   QX_SIMM(QPU_SIMM_0_03125)

/* Point the uniform stream at word k of itself. */
static inline void qx_seek_word(qpu_asm_t *a, u32 k)
{
    QX_LDU(QR_R0, k * 4u);
    QX_A(ADD, QR_R0, H_BASE, QR_R0);
    qx_unif_seek(a, QR_R0);
}

/* Nearest hit of the ray (H_RO, H_RD) with the sphere in H_SC_* (radius^2 in
 * r2), from outside or from inside.  Leaves N set on the lanes where it is the
 * nearest hit so far, after updating H_BEST_T, H_HIT and H_HC_*. */
static inline void qx_hit_sphere(qpu_asm_t *a)
{
    QX_A(FSUB, H_OC_X, H_RO_X, H_SC_X);
    QX_A(FSUB, H_OC_Y, H_RO_Y, H_SC_Y);
    QX_A(FSUB, H_OC_Z, H_RO_Z, H_SC_Z);
    qx_dot3(a, H_B, H_OC_X, H_OC_Y, H_OC_Z, H_RD_X, H_RD_Y, H_RD_Z);
    qx_dot3(a, QR_R0, H_OC_X, H_OC_Y, H_OC_Z, H_OC_X, H_OC_Y, H_OC_Z);
    QX_A(FSUB, QR_R1, QR_R0, QR_R2);            /* c = |oc|^2 - r^2       */
    QX_MUL(QR_R0, H_B, H_B);
    QX_A(FSUB, QR_R0, QR_R0, QR_R1);            /* disc = b^2 - c         */
    QX_LDF(QR_R1, 1e-6f);
    QX_A(FMAX, QR_R1, QR_R0, QR_R1);
    qx_sfu(a, QR_SFU_RSQ, QR_R1);
    QX_A(FSUB, QR_R2, S0, H_B);                 /* -b                     */
    QX_MUL(QR_R1, QR_R1, QR_R4);                /* sqrt(disc)             */
    QX_A(FADD, H_B, QR_R2, QR_R1);              /* far root               */
    QX_A(FSUB, QR_R2, QR_R2, QR_R1);            /* near root              */
    QX_FLAGS(FSUB, QR_R2, SEPS);                /* behind: inside, far    */
    QX_MOVC(NS, QR_R2, H_B);
    QX_FLAGS(FSUB, QR_R0, S0);                  /* disc < 0: miss         */
    QX_LDFC(NS, QR_R2, 1000.0f);
    QX_FLAGS(FSUB, QR_R2, SEPS);
    QX_LDFC(NS, QR_R2, 1000.0f);
    QX_FLAGS(FSUB, QR_R2, H_BEST_T);
    QX_MOVC(NS, H_BEST_T, QR_R2);
    QX_LDFC(NS, H_HIT, RTH_HIT_SPHERE);
    QX_MOVC(NS, H_HC_X, H_SC_X);
    QX_MOVC(NS, H_HC_Y, H_SC_Y);
    QX_MOVC(NS, H_HC_Z, H_SC_Z);
}

/* H_SHAD = light reaching the point (pu, pv, pl) given in the sun's frame
 * (U, V, L), with the uniform stream at the shadow table: per sphere
 * {c.U, c.V, r^2 - 1e-4, c.L - 1e-4, factor}.  The ray towards the sun is
 * blocked when the sphere lies ahead (pl < c.L) and the point is within its
 * radius across (|p - c| in U, V < r): max of the two differences < 0.
 * 9 instructions a sphere, unrolled for nsph spheres. */
/* The sun's visibility from the point (pu, pv, pl) in the sun's frame, into
 * H_SHAD: the product of the factors of the spheres ahead of it along L whose
 * disc covers it (light passing through several is dimmed by each).  The disc
 * test is expanded, (A u + K) + (B v + q) < 0 with A = -2 cu, B = -2 cv and
 * q = u^2 + v^2 once a point, so that much of it runs on the mul pipe and
 * each sphere's chain is short.  Neighbouring spheres take the temporaries
 * t[0], t[1] and t[2], t[3] in turn, so that the scheduler overlaps them
 * (one set would make each wait for the last).  t[0] and t[2] must not be in
 * regfile A (uniforms arrive through it; an A operand next to one costs a
 * copy); q is a regfile-A register. */
static inline void qx_light_ls_regs(qpu_asm_t *a, u32 nsph, int pu, int pv, int pl,
                                    const int t[4], int q)
{
    QX_LDF(H_SHAD, 1.0f);
    QX_MUL(t[0], pu, pu);
    QX_MUL(t[1], pv, pv);
    QX_A(FADD, q, t[0], t[1]);
    for (u32 k = 0; k < nsph; k++) {
        const int x = t[2 * (k & 1)], y = t[2 * (k & 1) + 1];
        QX_MUL(x, pu, QX_USRC);                 /* A u                    */
        QX_MUL(y, pv, QX_USRC);                 /* B v                    */
        QX_A(FADD, x, x, QX_USRC);              /* + K                    */
        QX_A(FADD, y, y, q);                    /* + q                    */
        QX_A(FADD, x, x, y);                    /* < 0: inside the disc   */
        if (k)                                  /* the last sphere's factor */
            QX_MULC(NS, H_SHAD, H_SHAD, QX_USRC);
        QX_A(FSUB, y, pl, QX_USRC);             /* < 0: ahead along L     */
        qx_alu(a, false, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, true, QR_NOP, x, y);
    }
    QX_MULC(NS, H_SHAD, H_SHAD, QX_USRC);
}

static inline void qx_light_ls(qpu_asm_t *a, u32 nsph, int pu, int pv, int pl)
{
    static const int t[4] = { QR_R0, QR_R1, QR_R0, QR_R1 };
    qx_light_ls_regs(a, nsph, pu, pv, pl, t, QR_R2);
}

/* The words the driver derives from the scene before every frame: the sun's
 * frame (U, V twice: the shader reads it as a stream) and the shadow table. */
/* The shadow table in the order the test reads it: sphere k's A, B, K, then
 * the factor of sphere k-1, then k's c.L; the last factor comes last.  (Read
 * one sphere late, a factor does not hold up the next sphere's reads while
 * its own test finishes: the uniform stream is read strictly in order.)  Five
 * words a sphere. */
static inline u32 rth_shadow_word(u32 n, u32 k, u32 field)   /* 0 A 1 B 2 K 3 c.L 4 factor */
{
    const u32 base = k ? 5u * k - 1u : 0u;
    if (field < 3u)
        return base + field;
    if (field == 3u)
        return base + 3u + (k ? 1u : 0u);
    return k + 1u < n ? rth_shadow_word(n, k + 1u, 0) + 3u : 5u * n - 1u;
}

static inline u32 v3d_rth_derive(u32 *u)
{
    float L[3], U[3], V[3];
    for (int i = 0; i < 3; i++)
        memcpy(&L[i], &u[CZ_V3D_RTH_U_L_X + i], 4);
    /* U = normalize(up x L), up = Y unless the sun is near the zenith */
    float up[3] = { 0.0f, 1.0f, 0.0f };
    if (L[1] > 0.95f || L[1] < -0.95f) { up[0] = 1.0f; up[1] = 0.0f; }
    U[0] = up[1] * L[2] - up[2] * L[1];
    U[1] = up[2] * L[0] - up[0] * L[2];
    U[2] = up[0] * L[1] - up[1] * L[0];
    const float ul = 1.0f / sqrtf(U[0] * U[0] + U[1] * U[1] + U[2] * U[2]);
    for (int i = 0; i < 3; i++) U[i] *= ul;
    V[0] = L[1] * U[2] - L[2] * U[1];
    V[1] = L[2] * U[0] - L[0] * U[2];
    V[2] = L[0] * U[1] - L[1] * U[0];
    for (int rep = 0; rep < 2; rep++) {
        for (int i = 0; i < 3; i++) {
            memcpy(&u[CZ_V3D_RTH_U_BASIS + 6 * rep + i], &U[i], 4);
            memcpy(&u[CZ_V3D_RTH_U_BASIS + 6 * rep + 3 + i], &V[i], 4);
        }
    }
    float nf;
    memcpy(&nf, &u[CZ_V3D_RTH_U_NSPH], 4);
    int n = (int)nf;
    if (n < 1) n = 1;
    if (n > CZ_V3D_RTH_MAX_SPHERES) n = CZ_V3D_RTH_MAX_SPHERES;
    for (int k = 0; k < n; k++) {
        const u32 *sp = &u[CZ_V3D_RTH_U_SPHERES + CZ_V3D_RTH_SPHERE_WORDS * k];
        float c[3], r2, m;
        memcpy(c, sp, 12);
        memcpy(&r2, &sp[3], 4);
        memcpy(&m, &sp[7], 4);
        const float cu = c[0] * U[0] + c[1] * U[1] + c[2] * U[2];
        const float cv = c[0] * V[0] + c[1] * V[1] + c[2] * V[2];
        /* (u-cu)^2 + (v-cv)^2 - r^2 = q - 2 cu u - 2 cv v + K, q = u^2 + v^2
         * once a point: the products go to the mul pipe */
        const float w[5] = {
            -2.0f * cu,
            -2.0f * cv,
            cu * cu + cv * cv - (r2 - 1e-4f),
            (c[0] * L[0] + c[1] * L[1] + c[2] * L[2]) - 1e-4f,
            m < 1.0f ? 0.25f : 0.7f,           /* glass lets light through */
        };
        for (u32 f = 0; f < 5u; f++)
            memcpy(&u[CZ_V3D_RTH_U_SHADOW + rth_shadow_word((u32)n, (u32)k, f)], &w[f], 4);
    }
    /* the current: direction, how far it has carried the water */
    float vx, vz, time, wy;
    memcpy(&vx, &u[CZ_V3D_RTH_U_FLOW_VX], 4);
    memcpy(&vz, &u[CZ_V3D_RTH_U_FLOW_VZ], 4);
    memcpy(&time, &u[CZ_V3D_RTH_U_TIME], 4);
    memcpy(&wy, &u[CZ_V3D_RTH_U_WATER_Y], 4);
    const float speed = sqrtf(vx * vx + vz * vz);
    const float fx = speed > 1e-6f ? vx / speed : 1.0f, fz = speed > 1e-6f ? vz / speed : 0.0f;
    const float hdr[5] = { fx, fz, vx * time, vz * time, speed * time };
    memcpy(&u[CZ_V3D_RTH_U_FLOWHDR], hdr, sizeof(hdr));
    memcpy(&u[CZ_V3D_RTH_U_FLOW_X], &hdr[2], 8);
    /* every sphere through the surface is an obstacle with a wake; a faster
     * current draws a longer one */
    u32 nw = 0;
    for (int k = 0; k < n && nw < CZ_V3D_RTH_MAX_WAKES; k++) {
        const u32 *sp = &u[CZ_V3D_RTH_U_SPHERES + CZ_V3D_RTH_SPHERE_WORDS * k];
        float cy, r2, cx, cz;
        memcpy(&cx, &sp[0], 4);
        memcpy(&cy, &sp[1], 4);
        memcpy(&cz, &sp[2], 4);
        memcpy(&r2, &sp[3], 4);
        const float R2 = r2 - (cy - wy) * (cy - wy);
        if (R2 < 0.0025f)
            continue;
        const float ir = 1.0f / sqrtf(R2);
        const float w[6] = { cx, cz, ir, ir * ir * (1.0f / 2.25f), ir / (3.0f + 3.0f * speed), -1.0f };
        if (nw)                                  /* the one before goes on */
            memcpy(&u[CZ_V3D_RTH_U_WAKE + 6 * nw - 1], &(float){ 1.0f }, 4);
        memcpy(&u[CZ_V3D_RTH_U_WAKE + 6 * nw], w, sizeof(w));
        nw++;
    }
    return nw;
}

/* Sky + sun along (dx, dy, dz) into (ox, oy, oz); uses r0..r3. */
static inline void qx_sky(qpu_asm_t *a, int dx, int dy, int dz, int ox, int oy, int oz)
{
    qx_dot3(a, QR_R2, dx, dy, dz, H_LX, H_LY, H_LZ);
    QX_A(FMAX, QR_R2, QR_R2, S0);
    for (int k = 0; k < 5; k++)
        QX_MUL(QR_R2, QR_R2, QR_R2);            /* sun = max(.,0)^32      */
    QX_LDF(QR_R1, 1.5f);
    QX_MUL(QR_R1, dy, QR_R1);
    QX_A(FADD, QR_R1, QR_R1, SQUART);
    QX_A(FMAX, QR_R1, QR_R1, S0);
    QX_A(FMIN, QR_R1, QR_R1, S1F);              /* ty                     */
    const int out[3] = { ox, oy, oz };
    for (int c = 0; c < 3; c++) {
        QX_LDF(QR_R0, rth_sky_slope[c]);
        QX_MUL(QR_R0, QR_R0, QR_R1);
        QX_LDF(QR_R3, rth_sky_base[c]);
        QX_A(FADD, QR_R0, QR_R0, QR_R3);
        QX_LDF(QR_R3, rth_sun_col[c]);
        QX_MUL(QR_R3, QR_R3, QR_R2);
        QX_A(FADD, out[c], QR_R0, QR_R3);
    }
}

/* r0 = slope of a smooth ripple at phase r0: f = fract(x), s = 2f - 1,
 * s * (1 - s^2) (a sine-like period); uses r1. */
static inline void qx_ripple_frac(qpu_asm_t *a);
static inline void qx_ripple(qpu_asm_t *a)
{
    QX_LDF(QR_R1, 4096.0f);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    qx_ripple_frac(a);
}

/* The same for a phase that already carries the +4096 (positive). */
static inline void qx_ripple_frac(qpu_asm_t *a)
{
    QX_A(FTOI, QR_R1, QR_R0, QR_R0);
    QX_A(ITOF, QR_R1, QR_R1, QR_R1);
    QX_A(FSUB, QR_R0, QR_R0, QR_R1);            /* fract                  */
    QX_MUL(QR_R0, QR_R0, S2F);
    QX_A(FSUB, QR_R0, QR_R0, S1F);              /* s in [-1, 1)           */
    QX_MUL(QR_R1, QR_R0, QR_R0);
    QX_A(FSUB, QR_R1, S1F, QR_R1);
    QX_MUL(QR_R0, QR_R0, QR_R1);
}

/* A forward branch over a material's code when no live lane of the batch has
 * that material: opaque (mirror share H_HM_F < 1) or, with opaque false,
 * glass/water (index >= 1).  A lane is live while it still carries light
 * (thr.r + thr.g + thr.b != 0).  Returns the branch for qx_patch(). */
static inline u32 qx_skip_unless(qpu_asm_t *a, bool opaque)
{
    QX_A(FADD, QR_R1, H_THR_R, H_THR_G);
    QX_A(FADD, QR_R1, QR_R1, H_THR_B);
    QX_A(FSUB, QR_R0, H_HM_F, S1F);             /* < 0: opaque            */
    QX_FLAGS(FSUB, QR_R1, S0);                  /* Z: no light left       */
    QX_LDFC(ZS, QR_R0, opaque ? 0.0f : -1.0f);  /* make it not count      */
    qx_alu(a, false, QPU_OP_ADD_OR, QPU_COND_ALWAYS, true, QR_NOP, QR_R0, QR_R0);
    return qx_branch_fwd(a, opaque ? QPU_BR_ALL_NC : QPU_BR_ALL_NS);
}

/* Build the program for nsph spheres (the sphere loops are unrolled) into
 * dst (at most V3D_FS_RTH_MAX_WORDS); returns its words. */
static const float rth_foam[3] = { 0.85f, 0.90f, 0.95f };

/* Words skipped at the start of the program (an experiment knob: shifts
 * every address, to see how the instruction cache maps the code). */
static u32 v3d_rth_pad_words;

static inline u32 v3d_fs_rt_heavy_emit(u64 *dst, u32 nsph, u32 nwake)
{
    if (nwake > CZ_V3D_RTH_MAX_WAKES) nwake = CZ_V3D_RTH_MAX_WAKES;
    enum { H_FX = H_CNT_K, H_FZ = H_NSPH };     /* free once the loops are unrolled */
    if (nsph < 1u) nsph = 1u;
    if (nsph > CZ_V3D_RTH_MAX_SPHERES) nsph = CZ_V3D_RTH_MAX_SPHERES;
    qpu_asm_t A = { dst, 0u, V3D_FS_RTH_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &A;
    static const int thr[3] = { H_THR_R, H_THR_G, H_THR_B };
    static const int col[3] = { H_COL_R, H_COL_G, H_COL_B };
    static const int acc[3] = { H_ACC_R, H_ACC_G, H_ACC_B };
    static const int hm[3] = { H_HM_R, H_HM_G, H_HM_B };
    static const int hc[3] = { H_HC_X, H_HC_Y, H_HC_Z };
    static const int rd[3] = { H_RD_X, H_RD_Y, H_RD_Z };
    static const int rr[3] = { H_RR_X, H_RR_Y, H_RR_Z };
    static const int ro[3] = { H_RO_X, H_RO_Y, H_RO_Z };
    static const int pp[3] = { H_P_X, H_P_Y, H_P_Z };
    static const int nn[3] = { H_N_X, H_N_Y, H_N_Z };

    /* ---- header uniforms (words 0..13, in order) ---- */
    qx_unif(a, QPU_COND_ALWAYS, H_BASE);
    qx_unif(a, QPU_COND_ALWAYS, H_CAM_Y);
    qx_unif(a, QPU_COND_ALWAYS, H_CAM_Z);
    qx_unif(a, QPU_COND_ALWAYS, H_LX);
    qx_unif(a, QPU_COND_ALWAYS, H_LY);
    qx_unif(a, QPU_COND_ALWAYS, H_LZ);
    qx_unif(a, QPU_COND_ALWAYS, H_FLOOR);
    qx_unif(a, QPU_COND_ALWAYS, H_WATER);
    qx_unif(a, QPU_COND_ALWAYS, H_NSPH);
    qx_unif(a, QPU_COND_ALWAYS, H_CNT_S);       /* samples                */
    qx_unif(a, QPU_COND_ALWAYS, H_NBOUNCE);
    qx_unif(a, QPU_COND_ALWAYS, H_INVS);
    qx_unif(a, QPU_COND_ALWAYS, H_WAVE);
    qx_unif(a, QPU_COND_ALWAYS, H_NSTEP);

    if (v3d_rth_pad_words) {
        const u32 br = qx_branch_fwd(a, QPU_BR_ALWAYS);
        for (u32 k = 0; k < v3d_rth_pad_words; k++)
            QX_LDF(QR_R0, 0.0f);                /* never run: only takes space */
        qx_patch(a, br, qx_here(a));
    }

    /* ---- varyings: screen coordinates of the pixel ---- */
    qa_raw(a, v3d_qpu_load_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
    QX_MOV(H_SX, QR_R1);
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
    QX_MOV(H_SY, QR_R1);

    for (int c = 0; c < 3; c++) {
        QX_LDF(acc[c], 0.0f);
        QX_LDF(hc[c], 0.0f);                    /* keep unused lanes finite */
        QX_LDF(hm[c], 0.0f);
    }
    QX_LDF(H_HM_F, 0.0f);
    QX_LDU(QR_R0, CZ_V3D_RTH_U_JITTER * 4u);
    QX_A(ADD, H_JPTR, H_BASE, QR_R0);

    /* ================= sample loop ================= */
    const u32 l_sample = qx_here(a);
    qx_unif_seek(a, H_JPTR);
    qx_unif(a, QPU_COND_ALWAYS, QR_R0);         /* jitter x */
    qx_unif(a, QPU_COND_ALWAYS, QR_R1);         /* jitter y */
    QX_LDU(QR_R2, 8u);
    QX_A(ADD, H_JPTR, H_JPTR, QR_R2);
    QX_A(FADD, H_RD_X, H_SX, QR_R0);
    QX_A(FADD, QR_R1, H_SY, QR_R1);
    QX_LDF(QR_R0, -0.18f);                      /* slight downward pitch  */
    QX_A(FADD, H_RD_Y, QR_R1, QR_R0);
    QX_LDF(H_RD_Z, -1.65f);                     /* focal length           */
    qx_dot3(a, QR_R2, H_RD_X, H_RD_Y, H_RD_Z, H_RD_X, H_RD_Y, H_RD_Z);
    qx_sfu(a, QR_SFU_RSQ, QR_R2);
    QX_LDF(H_RO_X, 0.0f);
    QX_MOV(H_RO_Y, H_CAM_Y);
    QX_MUL(H_RD_X, H_RD_X, QR_R4);
    QX_MUL(H_RD_Y, H_RD_Y, QR_R4);
    QX_MUL(H_RD_Z, H_RD_Z, QR_R4);
    QX_MOV(H_RO_Z, H_CAM_Z);
    for (int c = 0; c < 3; c++) {
        QX_LDF(thr[c], 1.0f);
        QX_LDF(col[c], 0.0f);
    }
    QX_MOV(H_CNT_B, H_NBOUNCE);

    /* ================= bounce loop ================= */
    const u32 l_bounce = qx_here(a);
    QX_LDF(H_BEST_T, 1000.0f);
    QX_LDF(H_HIT, 0.0f);

    /* floor, from above */
    QX_MOV(QR_R0, H_RD_Y);
    QX_LDF(QR_R1, -1e-4f);
    QX_A(FMIN, QR_R2, QR_R0, QR_R1);
    qx_sfu(a, QR_SFU_RCP, QR_R2);
    QX_A(FSUB, QR_R2, H_FLOOR, H_RO_Y);
    QX_MUL(QR_R2, QR_R2, QR_R4);
    QX_FLAGS(FSUB, QR_R0, QR_R1);               /* rd.y < -1e-4 ?         */
    QX_LDFC(NC, QR_R2, 1000.0f);
    QX_FLAGS(FSUB, QR_R2, SEPS);
    QX_LDFC(NS, QR_R2, 1000.0f);
    QX_FLAGS(FSUB, QR_R2, H_BEST_T);
    QX_MOVC(NS, H_BEST_T, QR_R2);
    QX_LDFC(NS, H_HIT, RTH_HIT_FLOOR);

    /* water surface, from either side */
    QX_MOV(QR_R0, H_RD_Y);
    QX_A(FSUB, QR_R1, S0, QR_R0);
    QX_A(FMAX, QR_R1, QR_R0, QR_R1);            /* |rd.y|                 */
    QX_LDF(QR_R2, 1e-4f);
    QX_FLAGS(FSUB, QR_R1, QR_R2);
    QX_MOVC(NS, QR_R0, QR_R2);                  /* never 1/0              */
    QX_LDF(H_T1, 0.0f);
    QX_LDFC(NS, H_T1, 1.0f);                    /* parallel to it         */
    qx_sfu(a, QR_SFU_RCP, QR_R0);
    QX_A(FSUB, QR_R2, H_WATER, H_RO_Y);
    QX_MUL(QR_R2, QR_R2, QR_R4);
    QX_FLAGS(FSUB, H_T1, S0);
    QX_LDFC(ZC, QR_R2, 1000.0f);
    QX_FLAGS(FSUB, QR_R2, SEPS);
    QX_LDFC(NS, QR_R2, 1000.0f);
    QX_FLAGS(FSUB, QR_R2, H_BEST_T);
    QX_MOVC(NS, H_BEST_T, QR_R2);
    QX_LDFC(NS, H_HIT, RTH_HIT_WATER);

    /* spheres: a rolled loop (it runs once a bounce; unrolled it would not
     * stay in the QPU instruction cache) */
    qx_seek_word(a, CZ_V3D_RTH_U_SPHERES);
    QX_LDF(H_CNT_K, (float)nsph);
    const u32 l_sph = qx_here(a);
    {
        qx_unif(a, QPU_COND_ALWAYS, H_SC_X);
        qx_unif(a, QPU_COND_ALWAYS, H_SC_Y);
        qx_unif(a, QPU_COND_ALWAYS, H_SC_Z);
        qx_unif(a, QPU_COND_ALWAYS, QR_R2);
        qx_hit_sphere(a);
        qx_unif(a, QPU_COND_NS, H_HM_R);        /* material of the nearest */
        qx_unif(a, QPU_COND_NS, H_HM_G);
        qx_unif(a, QPU_COND_NS, H_HM_B);
        qx_unif(a, QPU_COND_NS, H_HM_F);
    }
    QX_A(FSUB, H_CNT_K, H_CNT_K, S1F);
    QX_FLAGS(FSUB, H_CNT_K, S0);
    qx_branch(a, QPU_BR_ANY_ZC, l_sph);

    /* ================= fog: march the segment ================= */
    QX_MOV(QR_R0, H_BEST_T);
    QX_LDF(QR_R1, RTH_FOG_MAX);
    QX_A(FMIN, QR_R0, QR_R0, QR_R1);            /* segment length         */
    qx_sfu(a, QR_SFU_RCP, H_NSTEP);
    QX_MUL(H_RR_Z, QR_R0, QR_R4);               /* dt                     */
    qx_seek_word(a, 14u);
    qx_unif(a, QPU_COND_ALWAYS, QR_R1);         /* sigma in the air       */
    qx_unif(a, QPU_COND_ALWAYS, QR_R2);         /* sigma under water      */
    QX_FLAGS(FSUB, H_RO_Y, H_WATER);
    QX_MOVC(NS, QR_R1, QR_R2);
    QX_MOV(H_T2, QR_R1);                        /* sigma of this segment  */
    QX_MUL(H_T1, QR_R1, H_RR_Z);                /* sigma * dt             */
    /* density phases, stepped by forward differences (they are linear in
     * the distance): world step and first sample point */
    for (int c = 0; c < 3; c++)
        QX_MUL(nn[c], rd[c], H_RR_Z);
    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R1, nn[c], SHALF);
        QX_A(FADD, pp[c], ro[c], QR_R1);
    }
    qx_seek_word(a, CZ_V3D_RTH_U_WIND_X);
    QX_A(FSUB, QR_R0, H_P_X, QX_USRC);          /* x - wind x             */
    QX_LDF(QR_R1, 0.9f);
    QX_MUL(QR_R0, QR_R0, QR_R1);
    QX_LDF(QR_R2, 4096.0f);
    QX_A(FADD, H_SC_X, QR_R0, QR_R2);           /* phase A                */
    QX_MUL(H_SC_Z, H_N_X, QR_R1);               /* its step               */
    QX_A(FSUB, QR_R0, H_P_Z, QX_USRC);          /* z - wind z             */
    QX_LDF(QR_R1, 0.7f);
    QX_MUL(QR_R0, QR_R0, QR_R1);
    QX_MUL(H_OC_X, H_N_Z, QR_R1);
    QX_LDF(QR_R1, 0.6f);
    QX_MUL(QR_R2, H_P_Y, QR_R1);
    QX_A(FADD, QR_R0, QR_R0, QR_R2);
    QX_MUL(QR_R2, H_N_Y, QR_R1);
    QX_A(FADD, H_OC_X, H_OC_X, QR_R2);          /* step of phase B        */
    QX_LDF(QR_R2, 4096.0f);
    QX_A(FADD, H_SC_Y, QR_R0, QR_R2);           /* phase B                */
    QX_MOV(H_OC_Y, QX_USRC);                    /* density variation      */
    /* the march itself runs in the sun's frame: point and step */
    qx_seek_word(a, CZ_V3D_RTH_U_BASIS);
    for (int c = 0; c < 2; c++) {               /* rd.U, rd.V             */
        QX_MUL(QR_R0, H_RD_X, QX_USRC);
        QX_MUL(QR_R1, H_RD_Y, QX_USRC);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_MUL(QR_R1, H_RD_Z, QX_USRC);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_MUL(nn[c], QR_R0, H_RR_Z);
    }
    for (int c = 0; c < 2; c++) {               /* ro.U, ro.V             */
        QX_MUL(QR_R0, H_RO_X, QX_USRC);
        QX_MUL(QR_R1, H_RO_Y, QX_USRC);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_MUL(QR_R1, H_RO_Z, QX_USRC);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_MUL(QR_R1, nn[c], SHALF);
        QX_A(FADD, pp[c], QR_R0, QR_R1);
    }
    qx_dot3(a, QR_R0, H_RD_X, H_RD_Y, H_RD_Z, H_LX, H_LY, H_LZ);
    QX_MUL(H_N_Z, QR_R0, H_RR_Z);
    qx_dot3(a, QR_R0, H_RO_X, H_RO_Y, H_RO_Z, H_LX, H_LY, H_LZ);
    QX_MUL(QR_R1, H_N_Z, SHALF);
    QX_A(FADD, H_P_Z, QR_R0, QR_R1);
    QX_LDF(H_RR_X, 1.0f);                       /* T                      */
    QX_LDF(H_RR_Y, 0.0f);                       /* in-scattered light     */
    QX_MOV(H_RR_Z, H_NSTEP);                    /* steps left             */
    const u32 l_fog = qx_here(a);
    qx_seek_word(a, CZ_V3D_RTH_U_SHADOW);
    {
        /* registers of its own: the density below runs beside it */
        static const int t[4] = { QR_R0, QR_R1, QR_R0, QR_R1 };
        qx_light_ls_regs(a, nsph, H_P_X, H_P_Y, H_P_Z, t, QR_R2);
    }
    /* local density: two ripples carried by the wind */
    QX_MOV(QR_R0, H_SC_X);
    qx_ripple_frac(a);
    QX_MOV(QR_R2, QR_R0);
    QX_MOV(QR_R0, H_SC_Y);
    qx_ripple_frac(a);
    QX_A(FADD, QR_R2, QR_R2, QR_R0);
    QX_MUL(QR_R2, QR_R2, H_OC_Y);
    QX_A(FADD, QR_R2, QR_R2, S1F);
    QX_LDF(QR_R1, 0.05f);
    QX_A(FMAX, QR_R2, QR_R2, QR_R1);            /* density / sigma        */
    QX_MUL(QR_R0, H_RR_X, H_SHAD);
    QX_MUL(QR_R0, QR_R0, QR_R2);
    QX_A(FADD, H_RR_Y, H_RR_Y, QR_R0);
    QX_MUL(QR_R0, H_T1, QR_R2);
    QX_A(FSUB, QR_R0, S0, QR_R0);
    qx_sfu(a, QX_SFU_EXP, QR_R0);
    QX_A(FADD, H_SC_X, H_SC_X, H_SC_Z);
    QX_MUL(H_RR_X, H_RR_X, QR_R4);
    QX_A(FADD, H_SC_Y, H_SC_Y, H_OC_X);
    for (int c = 0; c < 3; c++)
        QX_A(FADD, pp[c], pp[c], nn[c]);
    QX_A(FSUB, H_RR_Z, H_RR_Z, S1F);
    QX_FLAGS(FSUB, H_RR_Z, S0);
    qx_branch(a, QPU_BR_ANY_ZC, l_fog);

    /* in-scatter: INS * dt * sigma * phase, coloured by the medium */
    qx_dot3(a, QR_R0, H_RD_X, H_RD_Y, H_RD_Z, H_LX, H_LY, H_LZ);
    QX_A(FMAX, QR_R0, QR_R0, S0);
    for (int k = 0; k < 3; k++)
        QX_MUL(QR_R0, QR_R0, QR_R0);            /* ^8                     */
    QX_LDF(QR_R1, 1.6f);
    QX_MUL(QR_R0, QR_R0, QR_R1);
    QX_LDF(QR_R1, 0.55f);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);            /* phase                  */
    QX_MUL(QR_R0, QR_R0, H_RR_Y);
    QX_MUL(QR_R0, QR_R0, H_T2);
    QX_MOV(QR_R1, H_BEST_T);
    QX_LDF(QR_R2, RTH_FOG_MAX);
    QX_A(FMIN, QR_R1, QR_R1, QR_R2);
    QX_MOV(H_T1, QR_R1);                        /* segment length         */
    qx_sfu(a, QR_SFU_RCP, H_NSTEP);
    QX_MUL(QR_R2, QR_R1, QR_R4);                /* dt                     */
    QX_MUL(QR_R0, QR_R0, QR_R2);                /* amount                 */
    QX_FLAGS(FSUB, H_RO_Y, H_WATER);            /* N: under water         */
    for (int c = 0; c < 3; c++) {
        QX_LDF(QR_R1, rth_fog_air[c]);
        QX_LDFC(NS, QR_R1, rth_fog_water[c]);
        QX_MUL(QR_R1, QR_R1, QR_R0);
        QX_MUL(QR_R1, QR_R1, thr[c]);
        QX_A(FADD, col[c], col[c], QR_R1);
    }
    /* transmittance: grey in the air, per channel under water */
    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R0, H_T2, H_T1);
        QX_LDF(QR_R1, rth_absorb[c]);
        QX_MUL(QR_R0, QR_R0, QR_R1);
        QX_A(FSUB, QR_R0, S0, QR_R0);
        qx_sfu(a, QX_SFU_EXP, QR_R0);
        QX_MOV(QR_R1, H_RR_X);
        QX_MOVC(NS, QR_R1, QR_R4);
        QX_MUL(thr[c], thr[c], QR_R1);
    }

    /* ================= a miss: the sky ================= */
    qx_sky(a, H_RD_X, H_RD_Y, H_RD_Z, H_SC_X, H_SC_Y, H_SC_Z);
    QX_FLAGS(FSUB, H_HIT, S0);                  /* Z: missed everything   */
    {
        const int sk[3] = { H_SC_X, H_SC_Y, H_SC_Z };
        for (int c = 0; c < 3; c++) {
            QX_MUL(QR_R0, sk[c], thr[c]);
            QX_AC(ZS, FADD, col[c], col[c], QR_R0);
        }
        for (int c = 0; c < 3; c++)
            QX_LDFC(ZS, thr[c], 0.0f);
    }

    /* ================= hit point, normal, material ================= */
    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R0, H_BEST_T, rd[c]);
        QX_A(FADD, pp[c], ro[c], QR_R0);
    }
    for (int c = 0; c < 3; c++)
        QX_A(FSUB, nn[c], pp[c], hc[c]);
    qx_dot3(a, QR_R2, H_N_X, H_N_Y, H_N_Z, H_N_X, H_N_Y, H_N_Z);
    QX_LDF(QR_R1, 1e-8f);
    QX_A(FMAX, QR_R2, QR_R2, QR_R1);
    qx_sfu(a, QR_SFU_RSQ, QR_R2);
    for (int c = 0; c < 3; c++)
        QX_MUL(nn[c], nn[c], QR_R4);            /* sphere normal          */

    /* floor: checkerboard, matte, normal up */
    QX_MUL(QR_R0, H_P_X, S2F);
    QX_LDF(QR_R1, 4096.0f);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_A(FTOI, QR_R0, QR_R0, QR_R0);
    QX_MUL(QR_R2, H_P_Z, S2F);
    QX_A(FADD, QR_R2, QR_R2, QR_R1);
    QX_A(FTOI, QR_R2, QR_R2, QR_R2);
    QX_A(XOR, QR_R0, QR_R0, QR_R2);
    QX_A(AND, QR_R0, QR_R0, QX_SIMM(QPU_SIMM_1_INT));
    QX_A(ITOF, QR_R0, QR_R0, QR_R0);            /* 0 or 1                 */
    QX_FLAGS(FSUB, H_HIT, S1F);                 /* Z: the floor           */
    for (int c = 0; c < 3; c++) {
        QX_LDF(QR_R1, rth_chk1[c] - rth_chk0[c]);
        QX_MUL(QR_R1, QR_R1, QR_R0);
        QX_LDF(QR_R2, rth_chk0[c]);
        QX_AC(ZS, FADD, hm[c], QR_R1, QR_R2);
    }
    QX_LDFC(ZS, H_HM_F, 0.0f);
    QX_LDFC(ZS, H_N_X, 0.0f);
    QX_LDFC(ZS, H_N_Y, 1.0f);
    QX_LDFC(ZS, H_N_Z, 0.0f);

    /* water: a swell along the current and fine streaks across it, carried
     * downstream, give the normal; behind every obstacle (a sphere through
     * the surface) a wake of vortices adds turbulence and foam.  Glass-like
     * with index 1.33.  Skipped when no lane of the batch hit the water. */
    QX_FLAGS(FSUB, H_HIT, S4F);
    const u32 br_nowater = qx_branch_fwd(a, QPU_BR_ALL_ZC);
    qx_seek_word(a, CZ_V3D_RTH_U_FLOWHDR);
    QX_MOV(H_FX, QX_USRC);
    QX_MOV(H_FZ, QX_USRC);
    QX_A(FSUB, H_OC_X, H_P_X, QX_USRC);         /* carried position       */
    QX_A(FSUB, H_OC_Y, H_P_Z, QX_USRC);
    QX_MOV(H_OC_Z, QX_USRC);                    /* offset along the flow  */
    QX_MUL(QR_R0, H_OC_X, H_FX);
    QX_MUL(QR_R1, H_OC_Y, H_FZ);
    QX_A(FADD, H_SC_X, QR_R0, QR_R1);           /* along                  */
    QX_MUL(QR_R0, H_OC_Y, H_FX);
    QX_MUL(QR_R1, H_OC_X, H_FZ);
    QX_A(FSUB, H_SC_Y, QR_R0, QR_R1);           /* across                 */
    QX_LDF(QR_R1, 1.7f);
    QX_MUL(QR_R0, H_SC_X, QR_R1);
    QX_A(FADD, QR_R0, QR_R0, H_WAVE);
    qx_ripple(a);
    QX_LDF(QR_R1, -RTH_WAVE_AMP);
    QX_MUL(H_T1, QR_R0, QR_R1);                 /* slope along            */
    QX_LDF(QR_R1, 5.0f);
    QX_MUL(QR_R0, H_SC_Y, QR_R1);
    QX_LDF(QR_R1, 0.25f);
    QX_MUL(QR_R1, H_SC_X, QR_R1);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_LDF(QR_R1, 0.5f);
    QX_MUL(QR_R1, H_WAVE, QR_R1);
    QX_A(FSUB, QR_R0, QR_R0, QR_R1);
    qx_ripple(a);
    QX_LDF(QR_R1, -RTH_WAVE_AMP2);
    QX_MUL(H_T2, QR_R0, QR_R1);                 /* slope across           */
    /* chop: two short waves at angles to the current, running faster than
     * it, break the regular pattern up (slopes along their own direction) */
    for (int k = 0; k < 2; k++) {
        static const float ka[2] = { 4.1f, 3.3f }, kc[2] = { 2.3f, -3.9f }, kw[2] = { 2.6f, 1.9f };
        static const float da[2] = { 0.87f, 0.65f }, dc[2] = { 0.49f, -0.76f };
        QX_LDF(QR_R1, ka[k]);
        QX_MUL(QR_R0, H_SC_X, QR_R1);
        QX_LDF(QR_R1, kc[k]);
        QX_MUL(QR_R1, H_SC_Y, QR_R1);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_LDF(QR_R1, kw[k]);
        QX_MUL(QR_R1, H_WAVE, QR_R1);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        qx_ripple(a);
        QX_LDF(QR_R1, k ? -RTH_CHOP_AMP2 : -RTH_CHOP_AMP);
        QX_MUL(QR_R2, QR_R0, QR_R1);
        QX_LDF(QR_R1, da[k]);
        QX_MUL(QR_R1, QR_R2, QR_R1);
        QX_A(FADD, H_T1, H_T1, QR_R1);
        QX_LDF(QR_R1, dc[k]);
        QX_MUL(QR_R1, QR_R2, QR_R1);
        QX_A(FADD, H_T2, H_T2, QR_R1);
    }
    QX_MUL(QR_R0, H_T1, H_FX);
    QX_MUL(QR_R1, H_T2, H_FZ);
    QX_A(FSUB, H_OC_X, QR_R0, QR_R1);           /* n.x                    */
    QX_MUL(QR_R0, H_T1, H_FZ);
    QX_MUL(QR_R1, H_T2, H_FX);
    QX_A(FADD, H_T2, QR_R0, QR_R1);             /* n.z                    */
    QX_MOV(H_T1, H_OC_X);
    QX_LDF(H_OC_Y, 0.0f);                       /* foam                   */
    const u32 l_wake = qx_here(a);              /* stream: the wake table */
    if (nwake) {
        QX_A(FSUB, QR_R0, H_P_X, QX_USRC);
        QX_A(FSUB, QR_R1, H_P_Z, QX_USRC);
        QX_MOV(H_OC_X, QX_USRC);                /* 1 / R                  */
        QX_MUL(QR_R2, QR_R0, H_FX);
        QX_MUL(QR_R3, QR_R1, H_FZ);
        QX_A(FADD, H_SC_X, QR_R2, QR_R3);       /* a: downstream          */
        QX_MUL(QR_R2, QR_R1, H_FX);
        QX_MUL(QR_R3, QR_R0, H_FZ);
        QX_A(FSUB, H_SC_Y, QR_R2, QR_R3);       /* b: across              */
        QX_MUL(QR_R0, H_SC_X, H_OC_X);
        QX_A(FADD, QR_R0, QR_R0, S1F);
        QX_A(FMAX, QR_R0, QR_R0, S0);
        QX_A(FMIN, QR_R0, QR_R0, S1F);          /* starts at the bow      */
        QX_MUL(QR_R1, H_SC_Y, H_SC_Y);
        QX_MUL(QR_R1, QR_R1, QX_USRC);
        QX_A(FSUB, QR_R1, S1F, QR_R1);
        QX_A(FMAX, QR_R1, QR_R1, S0);           /* across the width       */
        QX_MUL(QR_R0, QR_R0, QR_R1);
        QX_MUL(QR_R1, H_SC_X, QX_USRC);
        QX_A(FSUB, QR_R1, S1F, QR_R1);
        QX_A(FMAX, QR_R1, QR_R1, S0);
        QX_A(FMIN, QR_R1, QR_R1, S1F);          /* fades downstream       */
        QX_MUL(H_SC_Z, QR_R0, QR_R1);           /* g                      */
        QX_A(FSUB, QR_R0, H_SC_X, H_OC_Z);      /* carried downstream     */
        QX_MUL(QR_R0, QR_R0, H_OC_X);
        QX_LDF(QR_R1, 0.8f);
        QX_MUL(H_SC_X, QR_R0, QR_R1);           /* vortex phase           */
        QX_MUL(H_SC_Y, H_SC_Y, H_OC_X);         /* b / R                  */
        QX_LDF(QR_R1, 0.7f);
        QX_MUL(QR_R0, H_SC_Y, QR_R1);
        QX_A(FADD, QR_R0, QR_R0, H_SC_X);
        qx_ripple(a);                           /* t1                     */
        QX_LDF(QR_R1, 0.4f);
        QX_A(FADD, QR_R1, QR_R0, QR_R1);
        QX_MUL(QR_R1, QR_R1, H_SC_Z);
        QX_MUL(QR_R1, QR_R1, S2F);
        QX_A(FMAX, H_OC_Y, H_OC_Y, QR_R1);      /* foam                   */
        QX_MUL(QR_R0, QR_R0, H_SC_Z);
        QX_LDF(QR_R1, RTH_WAKE_AMP);
        QX_MUL(H_OC_X, QR_R0, QR_R1);           /* slope along            */
        QX_LDF(QR_R1, 1.37f);
        QX_MUL(QR_R0, H_SC_X, QR_R1);
        QX_LDF(QR_R1, 1.2f);
        QX_MUL(QR_R1, H_SC_Y, QR_R1);
        QX_A(FSUB, QR_R0, QR_R0, QR_R1);
        QX_A(FADD, QR_R0, QR_R0, SHALF);
        qx_ripple(a);                           /* t2                     */
        QX_MUL(QR_R0, QR_R0, H_SC_Z);
        QX_LDF(QR_R1, RTH_WAKE_AMP);
        QX_MUL(QR_R2, QR_R0, QR_R1);            /* slope across           */
        QX_MUL(QR_R0, H_OC_X, H_FX);
        QX_A(FADD, H_T1, H_T1, QR_R0);
        QX_MUL(QR_R0, QR_R2, H_FZ);
        QX_A(FSUB, H_T1, H_T1, QR_R0);
        QX_MUL(QR_R0, H_OC_X, H_FZ);
        QX_A(FADD, H_T2, H_T2, QR_R0);
        QX_MUL(QR_R0, QR_R2, H_FX);
        QX_A(FADD, H_T2, H_T2, QR_R0);
        /* the entry's last word: +1, or -1 on the last entry (a rolled loop
         * without a counter register) */
        qx_alu(a, false, QPU_OP_ADD_OR, QPU_COND_ALWAYS, true, QR_NOP, QX_USRC, QX_USRC);
        qx_branch(a, QPU_BR_ALL_NC, l_wake);
    }
    QX_LDF(QR_R1, 0.85f);
    QX_A(FMIN, H_OC_Y, H_OC_Y, QR_R1);
    QX_MUL(QR_R0, H_T1, H_T1);
    QX_MUL(QR_R1, H_T2, H_T2);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_A(FADD, QR_R0, QR_R0, S1F);
    qx_sfu(a, QR_SFU_RSQ, QR_R0);
    QX_MUL(QR_R0, H_T1, QR_R4);
    QX_MOV(QR_R1, QR_R4);
    QX_MUL(QR_R2, H_T2, QR_R4);
    QX_FLAGS(FSUB, H_HIT, S4F);                 /* Z: the water           */
    QX_MOVC(ZS, H_N_X, QR_R0);
    QX_MOVC(ZS, H_N_Y, QR_R1);
    QX_MOVC(ZS, H_N_Z, QR_R2);
    for (int c = 0; c < 3; c++)
        QX_LDFC(ZS, hm[c], rth_water_tint[c]);
    QX_LDFC(ZS, H_HM_F, RTH_WATER_IOR);
    for (int c = 0; c < 3; c++) {               /* foam scatters the light back */
        QX_MUL(QR_R1, thr[c], H_OC_Y);
        QX_LDF(QR_R2, rth_foam[c]);
        QX_MUL(QR_R2, QR_R2, QR_R1);
        QX_AC(ZS, FADD, col[c], col[c], QR_R2);
        QX_AC(ZS, FSUB, thr[c], thr[c], QR_R1);
    }
    qx_patch(a, br_nowater, qx_here(a));

    /* face the ray: cos_i = -rd.n >= 0; T1 = 1 on lanes leaving a medium */
    qx_dot3(a, QR_R0, H_RD_X, H_RD_Y, H_RD_Z, H_N_X, H_N_Y, H_N_Z);
    qx_alu(a, false, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_R1, S0, QR_R0);
    for (int c = 0; c < 3; c++)
        QX_AC(NS, FSUB, nn[c], S0, nn[c]);
    QX_AC(NS, FSUB, QR_R1, S0, QR_R1);
    QX_LDF(H_T1, 0.0f);
    QX_LDFC(NS, H_T1, 1.0f);
    QX_MOV(H_T2, QR_R1);                        /* cos_i                  */
    QX_MUL(QR_R2, QR_R1, S2F);
    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R0, nn[c], QR_R2);
        QX_A(FADD, rr[c], rd[c], QR_R0);        /* mirror direction       */
    }

    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R0, nn[c], SEPS);
        QX_A(FADD, ro[c], pp[c], QR_R0);        /* next origin, outside   */
    }

    /* ---- opaque surfaces: direct light, then the mirror part goes on.
     * Skipped when no live lane of the batch is opaque: neighbouring pixels
     * mostly hit the same kind of surface, and the code skipped is neither
     * run nor fetched into the instruction cache.  Lanes without light left
     * (thr = 0: the sky, or paths that ended) do not count. ---- */
    const u32 br_noopaque = qx_skip_unless(a, true);
    qx_seek_word(a, CZ_V3D_RTH_U_BASIS + 6u);   /* U, V, then the table   */
    for (int c = 0; c < 2; c++) {
        const int dst = c == 0 ? H_SC_X : H_SC_Y;
        QX_MUL(QR_R0, H_RO_X, QX_USRC);
        QX_MUL(QR_R1, H_RO_Y, QX_USRC);
        QX_A(FADD, QR_R0, QR_R0, QR_R1);
        QX_MUL(QR_R1, H_RO_Z, QX_USRC);
        QX_A(FADD, dst, QR_R0, QR_R1);
    }
    qx_dot3(a, H_SC_Z, H_RO_X, H_RO_Y, H_RO_Z, H_LX, H_LY, H_LZ);
    qx_light_ls(a, nsph, H_SC_X, H_SC_Y, H_SC_Z);
    qx_dot3(a, QR_R0, H_N_X, H_N_Y, H_N_Z, H_LX, H_LY, H_LZ);
    QX_A(FMAX, QR_R0, QR_R0, S0);
    QX_MUL(QR_R0, QR_R0, H_SHAD);
    QX_LDF(QR_R1, 0.85f);
    QX_MUL(QR_R0, QR_R0, QR_R1);
    QX_LDF(QR_R1, 0.15f);
    QX_A(FADD, H_OC_X, QR_R0, QR_R1);           /* light                  */
    qx_dot3(a, QR_R2, H_RR_X, H_RR_Y, H_RR_Z, H_LX, H_LY, H_LZ);
    QX_A(FMAX, QR_R2, QR_R2, S0);
    for (int k = 0; k < 4; k++)
        QX_MUL(QR_R2, QR_R2, QR_R2);            /* ^16                    */
    QX_MUL(QR_R2, QR_R2, H_SHAD);
    QX_MUL(H_OC_Y, QR_R2, SHALF);               /* specular               */
    QX_A(FSUB, QR_R1, S1F, H_HM_F);             /* diffuse share          */
    QX_FLAGS(FSUB, H_HM_F, S1F);                /* N: opaque              */
    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R0, hm[c], H_OC_X);
        QX_A(FADD, QR_R0, QR_R0, H_OC_Y);
        QX_MUL(QR_R0, QR_R0, QR_R1);
        QX_MUL(QR_R0, QR_R0, thr[c]);
        QX_AC(NS, FADD, col[c], col[c], QR_R0);
        QX_MULC(NS, thr[c], thr[c], H_HM_F);
    }
    qx_patch(a, br_noopaque, qx_here(a));

    /* ---- glass and water: Fresnel reflection of the sky, refraction.
     * Every lane takes the mirror direction first; the incoming direction is
     * kept for the refraction.  Skipped like the opaque part when no live
     * lane is glass or water. ---- */
    const int td[3] = { H_OC_X, H_OC_Y, H_SC_Z };       /* refracted direction */
    for (int c = 0; c < 3; c++) {
        QX_MOV(td[c], rd[c]);
        QX_MOV(rd[c], rr[c]);
    }
    const u32 br_noglass = qx_skip_unless(a, false);
    qx_sky(a, H_RR_X, H_RR_Y, H_RR_Z, H_HC_X, H_HC_Y, H_HC_Z);
    QX_A(FMAX, QR_R0, H_HM_F, S1F);             /* index                  */
    qx_sfu(a, QR_SFU_RCP, QR_R0);
    QX_MOV(QR_R1, QR_R4);
    QX_FLAGS(FSUB, H_T1, S1F);                  /* Z: leaving             */
    QX_MOVC(ZS, QR_R1, QR_R0);
    QX_MOV(H_OC_Z, QR_R1);                      /* eta                    */
    QX_MUL(QR_R0, H_T2, H_T2);
    QX_A(FSUB, QR_R0, S1F, QR_R0);
    QX_MUL(QR_R2, QR_R1, QR_R1);
    QX_MUL(QR_R0, QR_R0, QR_R2);
    QX_A(FSUB, H_SC_X, S1F, QR_R0);             /* k (< 0: total internal) */
    QX_A(FSUB, QR_R2, S1F, H_T2);
    QX_MUL(QR_R1, QR_R2, QR_R2);
    QX_MUL(QR_R1, QR_R1, QR_R1);
    QX_MUL(QR_R1, QR_R1, QR_R2);
    QX_LDF(QR_R2, 0.96f);
    QX_MUL(QR_R1, QR_R1, QR_R2);
    QX_LDF(QR_R2, 0.04f);
    QX_A(FADD, H_SC_Y, QR_R1, QR_R2);           /* Fresnel F              */
    QX_MOV(QR_R0, H_SC_X);
    QX_LDF(QR_R1, 1e-8f);
    QX_A(FMAX, QR_R0, QR_R0, QR_R1);
    qx_sfu(a, QR_SFU_RSQ, QR_R0);
    QX_MUL(QR_R0, QR_R0, QR_R4);                /* sqrt(k)                */
    QX_MUL(QR_R1, H_OC_Z, H_T2);
    QX_A(FSUB, QR_R1, QR_R1, QR_R0);            /* eta cos_i - sqrt(k)    */
    QX_MOV(QR_R0, H_OC_Z);
    {
        for (int c = 0; c < 3; c++) {
            QX_MUL(td[c], td[c], QR_R0);
            QX_MUL(QR_R2, nn[c], QR_R1);
            QX_A(FADD, td[c], td[c], QR_R2);
        }
        /* lanes: refract = glass and k >= 0; everything else takes the mirror */
        QX_A(FSUB, QR_R1, S1F, H_SC_Y);         /* 1 - F                  */
        QX_MOV(QR_R0, H_SC_X);
        QX_FLAGS(FSUB, H_HM_F, S1F);
        QX_LDFC(NS, QR_R0, -1.0f);
        QX_FLAGS(FSUB, QR_R0, S0);              /* C: refract             */
        for (int c = 0; c < 3; c++) {
            QX_MUL(QR_R0, hc[c], H_SC_Y);
            QX_MUL(QR_R0, QR_R0, thr[c]);
            QX_AC(NC, FADD, col[c], col[c], QR_R0);
            QX_MUL(QR_R0, QR_R1, hm[c]);
            QX_MULC(NC, thr[c], thr[c], QR_R0);
            QX_MOVC(NC, rd[c], td[c]);
            QX_MUL(QR_R0, nn[c], SEPS);
            QX_AC(NC, FSUB, ro[c], pp[c], QR_R0);   /* next origin, inside  */
        }
    }
    qx_patch(a, br_noglass, qx_here(a));

    /* a path with almost no light left ends; all 16 ended: stop bouncing */
    QX_A(FADD, QR_R0, H_THR_R, H_THR_G);
    QX_A(FADD, QR_R0, QR_R0, H_THR_B);
    QX_LDF(QR_R1, 0.02f);
    QX_FLAGS(FSUB, QR_R0, QR_R1);
    for (int c = 0; c < 3; c++)
        QX_LDFC(NS, thr[c], 0.0f);
    const u32 br_done = qx_branch_fwd(a, QPU_BR_ALL_NS);
    QX_AC(ALWAYS, FSUB, H_CNT_B, H_CNT_B, S1F);
    QX_FLAGS(FSUB, H_CNT_B, S0);
    qx_branch(a, QPU_BR_ANY_ZC, l_bounce);
    qx_patch(a, br_done, qx_here(a));

    for (int c = 0; c < 3; c++)
        QX_A(FADD, acc[c], acc[c], col[c]);
    QX_AC(ALWAYS, FSUB, H_CNT_S, H_CNT_S, S1F);
    QX_FLAGS(FSUB, H_CNT_S, S0);
    qx_branch(a, QPU_BR_ANY_ZC, l_sample);

    /* ---- average, clamp, pack, write ---- */
    for (int c = 0; c < 3; c++) {
        QX_MUL(QR_R1, acc[c], H_INVS);
        QX_A(FMAX, QR_R1, QR_R1, S0);
        QX_A(FMIN, QR_R1, QR_R1, S1F);
        qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, (u32)c), -1, -1, false);
    }
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_B, 3), -1, -1, false);
    qa_nop(a, QPU_SIG_SB_WAIT);
    qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
    qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_raw(a, v3d_qpu_sb_unlock(), -1, -1, false);
    return a->n;
}

/* The program as emitted (one operation an instruction), then packed into
 * both pipes by the generic scheduler (v3d_qpu_sched.h). */
static inline u32 v3d_fs_rt_heavy_build(u64 *dst, u32 nsph, u32 nwake)
{
    const u32 n = v3d_fs_rt_heavy_emit(dst, nsph, nwake);
    if (n > V3D_FS_RTH_MAX_WORDS)
        return n;
    const u32 packed = v3d_qpu_schedule(dst, n);
    return packed ? packed : n;
}
