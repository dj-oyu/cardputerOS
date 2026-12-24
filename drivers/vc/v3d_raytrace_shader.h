/* drivers/vc/v3d_raytrace_shader.h — VideoCore IV QPU hardware raytracing shader.
 *
 * Renders a full-screen 3D raytraced scene 100% on the BCM2710A1's 12 QPUs:
 *   - 2 animated spheres:
 *       Sphere 1: ruby-gold mirror sphere with real 1-bounce raytraced reflection
 *                 (reflecting Sphere 2, the checkerboard ground plane, and sky)
 *       Sphere 2: cyan-emerald glossy sphere
 *   - Infinite perspective checkerboard ground plane with distance horizon fog
 *   - Hard cast shadows from both spheres onto the ground plane & each other
 *   - Phong diffuse + specular highlights (shininess ^16)
 *   - Vertical sky gradient + glowing sun disc
 *
 * Inputs:
 *   - 2 interpolated varyings (from full-screen quad, rhw = 1.0):
 *       vary 0: sx in [-aspect, +aspect]
 *       vary 1: sy in [-1.0, +1.0]
 *   - 16 float uniforms (CZ_V3D_RT_U_* in <cz/v3d.h>)
 *
 * Branchless SIMD design:
 *   All 16 pixel lanes execute in lockstep with predicated moves (NS/NC/ZS/ZC)
 *   and FMIN/FMAX clamps — zero control-flow divergence, zero infinite-loop risk,
 *   and guaranteed NaN-free SFU inputs (sfu_rsqrt / sfu_recip clamped away from 0).
 *   Single-threaded mode (flag_bits = 0x01) provides full ra0..ra31 & rb0..rb31
 *   register files (ra15 = payload_W and rb15 = payload_Z are strictly preserved).
 */
#pragma once
#include "v3d_qpu_sched.h"
#include <cz/v3d.h>

#define V3D_FS_RAYTRACE_MAX_WORDS 1024u

/* ---- Symbolic register encoding for the inline QPU assembler -------------- */
enum {
    QR_R0 = 0, QR_R1 = 1, QR_R2 = 2, QR_R3 = 3, QR_R4 = 4, QR_R5 = 5,
    QR_RA_BASE = 32,   /* 32..63 -> ra0..ra31                                 */
    QR_RB_BASE = 64,   /* 64..95 -> rb0..rb31                                 */
    QR_NOP     = 128,  /* discard result (QPU_W_NOP)                          */
    QR_SFU_RCP = 129,  /* QPU_W_SFU_RECIP   -> result in r4 after 2 cycles    */
    QR_SFU_RSQ = 130,  /* QPU_W_SFU_RECIPSQRT -> result in r4 after 2 cycles  */
    /* 131..133 are the heavy raytracer's (v3d_rt_heavy_shader.h) */
    QR_VPM_RD  = 134,  /* source: the next VPM row (raddr 48, through A)      */
    QR_VPM_WR  = 135,  /* destination: the next VPM row (waddr 48)            */
    QR_VR_SETUP = 136, /* destination: VPM read setup (waddr 49, regfile A)   */
    QR_VW_SETUP = 137, /* destination: VPM write setup (waddr 49, regfile B)  */
};
#define QPU_R_VPM        48u
#define QPU_W_VPM        48u
#define QPU_W_VPM_SETUP  49u

#define QRA(n) (QR_RA_BASE + (n))
#define QRB(n) (QR_RB_BASE + (n))

/* ---- Register allocation (ra15 = W, rb15 = Z are NEVER modified) ---------- */
enum {
    /* Regfile A: scene uniforms + hit point/normal + output colors */
    RA_CAM_Y   = QRA(0),  RA_CAM_Z   = QRA(1),
    RA_S1_X    = QRA(2),  RA_S1_Y    = QRA(3),  RA_S1_Z = QRA(4),
    RA_S1_R2   = QRA(5),  RA_S1_IR   = QRA(6),
    RA_S2_X    = QRA(7),  RA_S2_Y    = QRA(8),  RA_S2_Z = QRA(9),
    RA_S2_R2   = QRA(10), RA_S2_IR   = QRA(11),
    RA_L_X     = QRA(12), RA_L_Y     = QRA(13), RA_L_Z  = QRA(14),
    /* QRA(15) RESERVED for hardware payload_W */
    RA_PLANE_Y = QRA(16),
    RA_HP_X    = QRA(17), RA_HP_Y    = QRA(18), RA_HP_Z = QRA(19),
    RA_HN_X    = QRA(20), RA_HN_Y    = QRA(21), RA_HN_Z = QRA(22),
    RA_COL_R   = QRA(23), RA_COL_G   = QRA(24), RA_COL_B = QRA(25),
    RA_REF_R   = QRA(26), RA_REF_G   = QRA(27), RA_REF_B = QRA(28),
    RA_SO_X    = QRA(29), RA_SO_Y    = QRA(30), RA_SO_Z  = QRA(31),

    /* Regfile B: ray state + intersection scratch + shading */
    RB_RD_X    = QRB(0),  RB_RD_Y    = QRB(1),  RB_RD_Z  = QRB(2),
    RB_BEST_T  = QRB(3),  RB_HIT_ID  = QRB(4),
    RB_ALB_R   = QRB(5),  RB_ALB_G   = QRB(6),  RB_ALB_B = QRB(7),
    RB_SHAD    = QRB(8),  RB_SPEC    = QRB(9),
    RB_RR_X    = QRB(10), RB_RR_Y    = QRB(11), RB_RR_Z  = QRB(12),
    RB_DIFF    = QRB(13), RB_FOG     = QRB(14),
    /* QRB(15) RESERVED for hardware payload_Z */
    RB_OC_X    = QRB(16), RB_OC_Y    = QRB(17), RB_OC_Z  = QRB(18),
    RB_B       = QRB(19), RB_C       = QRB(20), RB_DISC  = QRB(21),
    RB_T0      = QRB(22), RB_T1      = QRB(23), RB_T2    = QRB(24),
};

typedef struct {
    u64 *buf;
    u32  n;
    u32  cap;
    int  last_wr_a;    /* regfile A index written on prev cycle, or -1        */
    int  last_wr_b;    /* regfile B index written on prev cycle, or -1        */
    int  sfu_cd;       /* cycles remaining before r4 / next SFU is safe       */
} qpu_asm_t;

static inline void qa_raw(qpu_asm_t *a, u64 insn, int wr_a, int wr_b, bool starts_sfu)
{
    if (a->n < a->cap)
        a->buf[a->n] = insn;
    a->n++;
    a->last_wr_a = wr_a;
    a->last_wr_b = wr_b;
    if (starts_sfu)
        a->sfu_cd = 2;
    else if (a->sfu_cd > 0)
        a->sfu_cd--;
}

static inline void qa_nop(qpu_asm_t *a, u32 sig)
{
    qa_raw(a, v3d_qpu_nop(sig), -1, -1, false);
}

/* Insert NOPs automatically if an instruction would violate regfile RAW or SFU latency. */
static inline void qa_guard(qpu_asm_t *a, int r_a, int r_b, bool reads_r4, bool starts_sfu)
{
    while ((reads_r4 || starts_sfu) && a->sfu_cd > 0)
        qa_nop(a, QPU_SIG_NONE);
    if ((r_a >= 0 && r_a == a->last_wr_a) || (r_b >= 0 && r_b == a->last_wr_b))
        qa_nop(a, QPU_SIG_NONE);
}

static inline bool qa_is_ra(int r) { return r >= QR_RA_BASE && r < QR_RA_BASE + 32; }
static inline bool qa_is_rb(int r) { return r >= QR_RB_BASE && r < QR_RB_BASE + 32; }

static inline void qa_dest_add(int dst, u32 *waddr, bool *ws, int *wr_a, int *wr_b, bool *sfu)
{
    *ws = false;
    *wr_a = -1;
    *wr_b = -1;
    *sfu = false;
    if (dst >= QR_R0 && dst <= QR_R3) {
        *waddr = QPU_W_ACC0 + (u32)dst;
    } else if (qa_is_ra(dst)) {
        *waddr = (u32)(dst - QR_RA_BASE);
        *wr_a = (int)*waddr;
    } else if (qa_is_rb(dst)) {
        *waddr = (u32)(dst - QR_RB_BASE);
        *ws = true;
        *wr_b = (int)*waddr;
    } else if (dst == QR_SFU_RCP) {
        *waddr = QPU_W_SFU_RECIP;
        *sfu = true;
    } else if (dst == QR_SFU_RSQ) {
        *waddr = QPU_W_SFU_RECIPSQRT;
        *sfu = true;
    } else if (dst == QR_VPM_WR) {
        *waddr = QPU_W_VPM;
    } else if (dst == QR_VR_SETUP) {
        *waddr = QPU_W_VPM_SETUP;
    } else if (dst == QR_VW_SETUP) {
        *waddr = QPU_W_VPM_SETUP;
        *ws = true;
    } else {
        *waddr = QPU_W_NOP;
    }
}

static inline void qa_dest_mul(int dst, u32 *waddr, bool *ws, int *wr_a, int *wr_b, bool *sfu)
{
    *ws = false;
    *wr_a = -1;
    *wr_b = -1;
    *sfu = false;
    if (dst >= QR_R0 && dst <= QR_R3) {
        *waddr = QPU_W_ACC0 + (u32)dst;
    } else if (qa_is_rb(dst)) {
        *waddr = (u32)(dst - QR_RB_BASE);
        *wr_b = (int)*waddr;
    } else if (qa_is_ra(dst)) {
        *waddr = (u32)(dst - QR_RA_BASE);
        *ws = true;
        *wr_a = (int)*waddr;
    } else if (dst == QR_SFU_RCP) {
        *waddr = QPU_W_SFU_RECIP;
        *sfu = true;
    } else if (dst == QR_SFU_RSQ) {
        *waddr = QPU_W_SFU_RECIPSQRT;
        *sfu = true;
    } else if (dst == QR_VPM_WR) {
        *waddr = QPU_W_VPM;
    } else if (dst == QR_VR_SETUP) {
        *waddr = QPU_W_VPM_SETUP;
        *ws = true;
    } else if (dst == QR_VW_SETUP) {
        *waddr = QPU_W_VPM_SETUP;
    } else {
        *waddr = QPU_W_NOP;
    }
}

static inline u32 qa_src_mux(int reg, int *ra_idx, int *rb_idx, bool *uses_r4)
{
    if (reg >= QR_R0 && reg <= QR_R5) {
        if (reg == QR_R4) *uses_r4 = true;
        return (u32)reg;
    }
    if (qa_is_ra(reg)) {
        *ra_idx = reg - QR_RA_BASE;
        return QPU_MUX_A;
    }
    if (qa_is_rb(reg)) {
        *rb_idx = reg - QR_RB_BASE;
        return QPU_MUX_B;
    }
    if (reg == QR_VPM_RD) {
        *ra_idx = (int)QPU_R_VPM;
        return QPU_MUX_A;
    }
    return QPU_MUX_R0;
}

/* ADD ALU binary op: dst = op(s1, s2).  s1/s2 may not be two distinct ra or two distinct rb. */
static inline void qa_add_c(qpu_asm_t *a, u32 op, u32 cond, bool sf, int dst, int s1, int s2)
{
    int ra = -1, rb = -1;
    bool r4 = false, sfu = false, ws = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    u32 ma = qa_src_mux(s1, &ra, &rb, &r4);
    u32 mb = qa_src_mux(s2, &ra, &rb, &r4);
    qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, ra, rb, r4, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_add = cond;
    i.sf = sf;
    i.ws = ws;
    i.waddr_add = waddr;
    i.op_add = op;
    i.mux_add_a = ma;
    i.mux_add_b = mb;
    if (ra >= 0) i.raddr_a = (u32)ra;
    if (rb >= 0) i.raddr_b = (u32)rb;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* ADD ALU binary op with small immediate in B: dst = op(s1, simm).  s1 must NOT be rb*. */
static inline void qa_add_imm(qpu_asm_t *a, u32 op, u32 cond, bool sf, int dst, int s1, u32 simm)
{
    int ra = -1, rb = -1;
    bool r4 = false, sfu = false, ws = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    u32 ma = qa_src_mux(s1, &ra, &rb, &r4);
    qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, ra, -1, r4, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
    i.cond_add = cond;
    i.sf = sf;
    i.ws = ws;
    i.waddr_add = waddr;
    i.op_add = op;
    i.mux_add_a = ma;
    i.mux_add_b = QPU_MUX_B;
    if (ra >= 0) i.raddr_a = (u32)ra;
    i.raddr_b = simm;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* ADD ALU binary op with small immediate in A: dst = op(simm, s2).  s2 must NOT be rb*. */
static inline void qa_imm_add(qpu_asm_t *a, u32 op, u32 cond, bool sf, int dst, u32 simm, int s2)
{
    int ra = -1, rb = -1;
    bool r4 = false, sfu = false, ws = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    u32 mb = qa_src_mux(s2, &ra, &rb, &r4);
    qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, ra, -1, r4, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
    i.cond_add = cond;
    i.sf = sf;
    i.ws = ws;
    i.waddr_add = waddr;
    i.op_add = op;
    i.mux_add_a = QPU_MUX_B;
    i.mux_add_b = mb;
    if (ra >= 0) i.raddr_a = (u32)ra;
    i.raddr_b = simm;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* MUL ALU FMUL: dst = s1 * s2. */
static inline void qa_fmul_c(qpu_asm_t *a, u32 cond, int dst, int s1, int s2)
{
    int ra = -1, rb = -1;
    bool r4 = false, sfu = false, ws = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    u32 ma = qa_src_mux(s1, &ra, &rb, &r4);
    u32 mb = qa_src_mux(s2, &ra, &rb, &r4);
    qa_dest_mul(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, ra, rb, r4, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_mul = cond;
    i.ws = ws;
    i.waddr_mul = waddr;
    i.op_mul = QPU_OP_MUL_FMUL;
    i.mux_mul_a = ma;
    i.mux_mul_b = mb;
    if (ra >= 0) i.raddr_a = (u32)ra;
    if (rb >= 0) i.raddr_b = (u32)rb;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* MUL ALU FMUL with small immediate: dst = s1 * simm.  s1 must NOT be rb*. */
static inline void qa_fmul_imm(qpu_asm_t *a, u32 cond, int dst, int s1, u32 simm)
{
    int ra = -1, rb = -1;
    bool r4 = false, sfu = false, ws = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    u32 ma = qa_src_mux(s1, &ra, &rb, &r4);
    qa_dest_mul(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, ra, -1, r4, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
    i.cond_mul = cond;
    i.ws = ws;
    i.waddr_mul = waddr;
    i.op_mul = QPU_OP_MUL_FMUL;
    i.mux_mul_a = ma;
    i.mux_mul_b = QPU_MUX_B;
    if (ra >= 0) i.raddr_a = (u32)ra;
    i.raddr_b = simm;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* Load 32-bit float or int immediate into dst (conditional or ALWAYS). */
static inline void qa_ldi_u32(qpu_asm_t *a, u32 cond, int dst, u32 val)
{
    bool ws = false, sfu = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, -1, -1, false, sfu);
    qa_raw(a, v3d_qpu_ldi(waddr, ws, cond, val), wr_a, wr_b, sfu);
}

static inline void qa_ldi_f32(qpu_asm_t *a, u32 cond, int dst, float val)
{
    qa_ldi_u32(a, cond, dst, v3d_f32_bits(val));
}

/* Read next uniform word into dst. */
static inline void qa_unif(qpu_asm_t *a, int dst)
{
    bool ws = false, sfu = false;
    int wr_a = -1, wr_b = -1;
    u32 waddr = QPU_W_NOP;
    qa_dest_add(dst, &waddr, &ws, &wr_a, &wr_b, &sfu);
    qa_guard(a, -1, -1, false, sfu);

    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_add = QPU_COND_ALWAYS;
    i.ws = ws;
    i.waddr_add = waddr;
    i.op_add = QPU_OP_ADD_OR;
    i.raddr_a = QPU_R_UNIF;
    i.mux_add_a = QPU_MUX_A;
    i.mux_add_b = QPU_MUX_A;
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, sfu);
}

/* Convenience shorthands */
static inline void qa_mov(qpu_asm_t *a, u32 cond, int dst, int src)
{
    qa_add_c(a, QPU_OP_ADD_OR, cond, false, dst, src, src);
}
static inline void qa_fadd(qpu_asm_t *a, int dst, int s1, int s2)
{
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, dst, s1, s2);
}
static inline void qa_fsub(qpu_asm_t *a, int dst, int s1, int s2)
{
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, dst, s1, s2);
}
static inline void qa_fmin(qpu_asm_t *a, int dst, int s1, int s2)
{
    qa_add_c(a, QPU_OP_ADD_FMIN, QPU_COND_ALWAYS, false, dst, s1, s2);
}
static inline void qa_fmax(qpu_asm_t *a, int dst, int s1, int s2)
{
    qa_add_c(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, dst, s1, s2);
}
static inline void qa_fmul(qpu_asm_t *a, int dst, int s1, int s2)
{
    qa_fmul_c(a, QPU_COND_ALWAYS, dst, s1, s2);
}

/* Dot product helper: dst = x1*x2 + y1*y2 + z1*z2 (uses r0, r1).
 * Each (xi, yi, zi) pair must be compatible in a single FMUL (e.g. ra* and rb*). */
static inline void qa_dot3(qpu_asm_t *a, int dst,
                           int x1, int y1, int z1,
                           int x2, int y2, int z2)
{
    qa_fmul(a, QR_R0, x1, x2);
    qa_fmul(a, QR_R1, y1, y2);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fmul(a, QR_R1, z1, z2);
    qa_fadd(a, dst, QR_R0, QR_R1);
}

/* Sphere intersection against primary ray: origin=(0, cam_y, cam_z), dir=RB_RD_*.
 * Updates RB_BEST_T and RB_HIT_ID (= hit_id) if closer valid hit found. */
static inline void qa_hit_sphere_primary(qpu_asm_t *a, int sx, int sy, int sz,
                                         int sr2, u32 hit_id)
{
    /* oc = ro - center = (0 - sx, cam_y - sy, cam_z - sz) */
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, RB_OC_X, QPU_SIMM_0, sx);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_CAM_Y);
    qa_fsub(a, RB_OC_Y, QR_R0, sy);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_CAM_Z);
    qa_fsub(a, RB_OC_Z, QR_R0, sz);

    /* b = dot(oc, rd) — both in rb*, so move oc components through r0/r1 */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RB_OC_X);
    qa_fmul(a, QR_R0, QR_R0, RB_RD_X);
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RB_OC_Y);
    qa_fmul(a, QR_R1, QR_R1, RB_RD_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RB_OC_Z);
    qa_fmul(a, QR_R1, QR_R1, RB_RD_Z);
    qa_fadd(a, RB_B, QR_R0, QR_R1);

    /* c = dot(oc, oc) - r2 */
    qa_fmul(a, QR_R0, RB_OC_X, RB_OC_X);
    qa_fmul(a, QR_R1, RB_OC_Y, RB_OC_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fmul(a, QR_R1, RB_OC_Z, RB_OC_Z);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fsub(a, RB_C, QR_R0, sr2);

    /* disc = b*b - c */
    qa_fmul(a, QR_R0, RB_B, RB_B);
    qa_fsub(a, RB_DISC, QR_R0, RB_C);

    /* safe_disc = max(disc, 1e-6f); sqrt_d = safe_disc * rsqrt(safe_disc) */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 1e-6f);
    qa_fmax(a, QR_R0, RB_DISC, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_SFU_RSQ, QR_R0);
    /* Fill SFU 2-cycle latency by computing -b into r3 */
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RB_B);
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R3, QPU_SIMM_0, QR_R1);
    /* sqrt_d = r0 * r4; t_cand = r3 - sqrt_d */
    qa_fmul(a, QR_R1, QR_R0, QR_R4);
    qa_fsub(a, QR_R2, QR_R3, QR_R1);

    /* Reject if disc < 0.0f */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RB_DISC);
    qa_add_imm(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R0, QPU_SIMM_0);
    qa_ldi_f32(a, QPU_COND_NS, QR_R2, 1000.0f);

    /* Reject if t_cand < 0.05f */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.05f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_NS, QR_R2, 1000.0f);

    /* Update best_t & hit_id if t_cand < RB_BEST_T */
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R2, RB_BEST_T);
    qa_mov(a, QPU_COND_NS, RB_BEST_T, QR_R2);
    qa_ldi_u32(a, QPU_COND_NS, RB_HIT_ID, hit_id);
}

/* Shadow occlusion test from RA_SO_* along RA_L_* against one sphere.
 * Sets RB_SHAD = 0.22f if sphere lies strictly ahead (b < 0 && b*b - c > 0). */
static inline void qa_shadow_sphere(qpu_asm_t *a, int sx, int sy, int sz, int sr2)
{
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_SO_X);
    qa_fsub(a, RB_OC_X, QR_R0, sx);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_SO_Y);
    qa_fsub(a, RB_OC_Y, QR_R0, sy);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_SO_Z);
    qa_fsub(a, RB_OC_Z, QR_R0, sz);

    /* b = dot(oc, L) */
    qa_dot3(a, QR_R2, RA_L_X, RA_L_Y, RA_L_Z, RB_OC_X, RB_OC_Y, RB_OC_Z);
    /* c = dot(oc, oc) - r2 */
    qa_fmul(a, QR_R0, RB_OC_X, RB_OC_X);
    qa_fmul(a, QR_R1, RB_OC_Y, RB_OC_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fmul(a, QR_R1, RB_OC_Z, RB_OC_Z);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fsub(a, QR_R1, QR_R0, sr2);
    /* disc = b*b - c */
    qa_fmul(a, QR_R0, QR_R2, QR_R2);
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    /* neg_b = -b; occluded iff min(-b, disc) > 0 */
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R1, QPU_SIMM_0, QR_R2);
    qa_fmin(a, QR_R0, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.001f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R1, QR_R0);
    /* NS => 0.001 < min(-b, disc) => strictly occluded */
    qa_ldi_f32(a, QPU_COND_NS, RB_SHAD, 0.22f);
}

/* Build the complete QPU raytracing fragment shader into `dst` (returns word count). */
/* Bring-up: end the program before stage `stop` with a constant magenta
 * (R=1, G=0, B=1), to find the stage after which TLB writes stop landing. */
static inline u32 qa_debug_end(qpu_asm_t *a)
{
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 1.0f);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 0), -1, -1, false);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.0f);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 1), -1, -1, false);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 1.0f);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 2), -1, -1, false);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_B, 3), -1, -1, false);
    qa_nop(a, QPU_SIG_SB_WAIT);
    qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
    qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_raw(a, v3d_qpu_sb_unlock(), -1, -1, false);
    return a->n;
}

/* stop: 2..11 ends before that stage with qa_debug_end; larger builds it all. */
static inline u32 v3d_fs_raytrace_build_upto(u64 *dst, u32 stop)
{
    qpu_asm_t A = { dst, 0u, V3D_FS_RAYTRACE_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &A;

    /* ==== 1. Load 16 uniforms into Regfile A ================================ */
    qa_unif(a, RA_CAM_Y);
    qa_unif(a, RA_CAM_Z);
    qa_unif(a, RA_S1_X);
    qa_unif(a, RA_S1_Y);
    qa_unif(a, RA_S1_Z);
    qa_unif(a, RA_S1_R2);
    qa_unif(a, RA_S1_IR);
    qa_unif(a, RA_S2_X);
    qa_unif(a, RA_S2_Y);
    qa_unif(a, RA_S2_Z);
    qa_unif(a, RA_S2_R2);
    qa_unif(a, RA_S2_IR);
    qa_unif(a, RA_L_X);
    qa_unif(a, RA_L_Y);
    qa_unif(a, RA_L_Z);
    qa_unif(a, RA_PLANE_Y);

    if (stop <= 2u) return qa_debug_end(a);
    /* ==== 2. Interpolate varyings (sx, sy) & build normalized primary ray === */
    qa_raw(a, v3d_qpu_load_w(), -1, -1, false);      /* r3 = payload_W        */
    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);  /* r0 = vary(sx) * W     */
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);  /* r1 = sx               */
    qa_mov(a, QPU_COND_ALWAYS, RB_RD_X, QR_R1);

    qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);  /* r0 = vary(sy) * W     */
    qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);  /* r1 = sy               */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R0, -0.18f);   /* slight downward pitch */
    qa_fadd(a, RB_RD_Y, QR_R1, QR_R0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_RD_Z, -1.65f); /* FOV focal length      */

    /* Normalize rd = (RB_RD_X, RB_RD_Y, RB_RD_Z) */
    qa_fmul(a, QR_R0, RB_RD_X, RB_RD_X);
    qa_fmul(a, QR_R1, RB_RD_Y, RB_RD_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fmul(a, QR_R1, RB_RD_Z, RB_RD_Z);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_SFU_RSQ, QR_R0);
    /* Fill 2-cycle SFU latency with hit-state init */
    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_BEST_T, 1000.0f);
    qa_ldi_u32(a, QPU_COND_ALWAYS, RB_HIT_ID, 0u);
    qa_fmul(a, RB_RD_X, RB_RD_X, QR_R4);
    qa_fmul(a, RB_RD_Y, RB_RD_Y, QR_R4);
    qa_fmul(a, RB_RD_Z, RB_RD_Z, QR_R4);

    if (stop <= 3u) return qa_debug_end(a);
    /* ==== 3. Primary ray intersections (Sphere 1, Sphere 2, Ground Plane) === */
    qa_hit_sphere_primary(a, RA_S1_X, RA_S1_Y, RA_S1_Z, RA_S1_R2, 2u);
    qa_hit_sphere_primary(a, RA_S2_X, RA_S2_Y, RA_S2_Z, RA_S2_R2, 3u);

    /* Infinite checkerboard ground plane y = RA_PLANE_Y (hit_id = 1) */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.001f);
    qa_fmin(a, QR_R0, RB_RD_Y, QR_R1);               /* safe_dy <= -0.001     */
    qa_mov(a, QPU_COND_ALWAYS, QR_SFU_RCP, QR_R0);
    /* Fill 2-cycle SFU latency with (plane_y - cam_y) */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_PLANE_Y);
    qa_fsub(a, QR_R0, QR_R0, RA_CAM_Y);
    qa_fmul(a, QR_R2, QR_R0, QR_R4);                 /* t_plane               */
    /* Reject if rd.y >= -0.001f (NC on rd.y - (-0.001)) */
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, RB_RD_Y, QR_R1);
    qa_ldi_f32(a, QPU_COND_NC, QR_R2, 1000.0f);
    /* Reject if t_plane < 0.05f or t_plane >= 36.0f */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.05f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_NS, QR_R2, 1000.0f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 36.0f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_NC, QR_R2, 1000.0f);
    /* Update best_t & hit_id = 1 if closer */
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R2, RB_BEST_T);
    qa_mov(a, QPU_COND_NS, RB_BEST_T, QR_R2);
    qa_ldi_u32(a, QPU_COND_NS, RB_HIT_ID, 1u);

    if (stop <= 4u) return qa_debug_end(a);
    /* ==== 4. Hit Point P = ro + best_t * rd ================================= */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RB_BEST_T);
    qa_fmul(a, RA_HP_X, QR_R0, RB_RD_X);
    qa_fmul(a, QR_R1, QR_R0, RB_RD_Y);
    qa_fadd(a, RA_HP_Y, RA_CAM_Y, QR_R1);
    qa_fmul(a, QR_R1, QR_R0, RB_RD_Z);
    qa_fadd(a, RA_HP_Z, RA_CAM_Z, QR_R1);

    if (stop <= 5u) return qa_debug_end(a);
    /* ==== 5. Surface Normal N (branchless select by hit_id) ================= */
    /* Default: ground plane N = (0, 1, 0) */
    qa_ldi_f32(a, QPU_COND_ALWAYS, RA_HN_X, 0.0f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, RA_HN_Y, 1.0f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, RA_HN_Z, 0.0f);

    /* If hit_id == 2 (Sphere 1): N = (P - S1) * S1_IR */
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, RB_HIT_ID);
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_2_INT);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HP_X);
    qa_fsub(a, QR_R0, QR_R0, RA_S1_X);
    qa_fmul_c(a, QPU_COND_ZS, RA_HN_X, QR_R0, RA_S1_IR);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HP_Y);
    qa_fsub(a, QR_R0, QR_R0, RA_S1_Y);
    qa_fmul_c(a, QPU_COND_ZS, RA_HN_Y, QR_R0, RA_S1_IR);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HP_Z);
    qa_fsub(a, QR_R0, QR_R0, RA_S1_Z);
    qa_fmul_c(a, QPU_COND_ZS, RA_HN_Z, QR_R0, RA_S1_IR);

    /* If hit_id == 3 (Sphere 2): N = (P - S2) * S2_IR */
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_3_INT);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HP_X);
    qa_fsub(a, QR_R0, QR_R0, RA_S2_X);
    qa_fmul_c(a, QPU_COND_ZS, RA_HN_X, QR_R0, RA_S2_IR);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HP_Y);
    qa_fsub(a, QR_R0, QR_R0, RA_S2_Y);
    qa_fmul_c(a, QPU_COND_ZS, RA_HN_Y, QR_R0, RA_S2_IR);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HP_Z);
    qa_fsub(a, QR_R0, QR_R0, RA_S2_Z);
    qa_fmul_c(a, QPU_COND_ZS, RA_HN_Z, QR_R0, RA_S2_IR);

    if (stop <= 6u) return qa_debug_end(a);
    /* ==== 6. Albedo (Checkerboard plane / Ruby-Gold S1 / Cyan-Emerald S2) === */
    /* Checkerboard parity: (ftoi(hp.x) ^ ftoi(hp.z)) & 1 */
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R0, RA_HP_X, RA_HP_X);
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R1, RA_HP_Z, RA_HP_Z);
    qa_add_c(a, QPU_OP_ADD_XOR,  QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R1);
    qa_add_imm(a, QPU_OP_ADD_AND, QPU_COND_ALWAYS, true, QR_NOP, QR_R0, QPU_SIMM_1_INT);
    /* Light tile (ZS) vs Dark slate tile (ZC) */
    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_ALB_R, 0.86f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_ALB_G, 0.88f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_ALB_B, 0.92f);
    qa_ldi_f32(a, QPU_COND_ZC, RB_ALB_R, 0.14f);
    qa_ldi_f32(a, QPU_COND_ZC, RB_ALB_G, 0.17f);
    qa_ldi_f32(a, QPU_COND_ZC, RB_ALB_B, 0.24f);

    /* Sphere 1 (hit_id == 2): rich ruby-gold */
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_2_INT);
    qa_ldi_f32(a, QPU_COND_ZS, RB_ALB_R, 0.96f);
    qa_ldi_f32(a, QPU_COND_ZS, RB_ALB_G, 0.28f);
    qa_ldi_f32(a, QPU_COND_ZS, RB_ALB_B, 0.18f);

    /* Sphere 2 (hit_id == 3): vivid cyan-emerald */
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_3_INT);
    qa_ldi_f32(a, QPU_COND_ZS, RB_ALB_R, 0.16f);
    qa_ldi_f32(a, QPU_COND_ZS, RB_ALB_G, 0.84f);
    qa_ldi_f32(a, QPU_COND_ZS, RB_ALB_B, 0.92f);

    if (stop <= 7u) return qa_debug_end(a);
    /* ==== 7. Shadow Ray from so = P + 0.02 * N along L ====================== */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 0.02f);
    qa_fmul(a, QR_R0, RA_HN_X, QR_R2);
    qa_fadd(a, RA_SO_X, RA_HP_X, QR_R0);
    qa_fmul(a, QR_R0, RA_HN_Y, QR_R2);
    qa_fadd(a, RA_SO_Y, RA_HP_Y, QR_R0);
    qa_fmul(a, QR_R0, RA_HN_Z, QR_R2);
    qa_fadd(a, RA_SO_Z, RA_HP_Z, QR_R0);

    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_SHAD, 1.0f);
    qa_shadow_sphere(a, RA_S1_X, RA_S1_Y, RA_S1_Z, RA_S1_R2);
    qa_shadow_sphere(a, RA_S2_X, RA_S2_Y, RA_S2_Z, RA_S2_R2);

    if (stop <= 8u) return qa_debug_end(a);
    /* ==== 8. Diffuse + Reflection vector R + Phong Specular (^16) =========== */
    /* ndotl = max(dot(N, L), 0) — both in ra*, move N through r0/r1 */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_HN_X);
    qa_fmul(a, QR_R0, QR_R0, RA_L_X);
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RA_HN_Y);
    qa_fmul(a, QR_R1, QR_R1, RA_L_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RA_HN_Z);
    qa_fmul(a, QR_R1, QR_R1, RA_L_Z);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
    /* diff = ndotl * RB_SHAD * 0.84 + 0.18 */
    qa_fmul(a, QR_R0, QR_R0, RB_SHAD);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.84f);
    qa_fmul(a, QR_R0, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.18f);
    qa_fadd(a, RB_DIFF, QR_R0, QR_R1);

    /* Reflection direction R = rd - 2 * dot(rd, N) * N */
    qa_dot3(a, QR_R0, RA_HN_X, RA_HN_Y, RA_HN_Z, RB_RD_X, RB_RD_Y, RB_RD_Z);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R2, QR_R0, QPU_SIMM_2_0); /* 2*dot(rd,N) */
    qa_fmul(a, QR_R0, QR_R2, RA_HN_X);
    qa_fsub(a, RB_RR_X, RB_RD_X, QR_R0);
    qa_fmul(a, QR_R0, QR_R2, RA_HN_Y);
    qa_fsub(a, RB_RR_Y, RB_RD_Y, QR_R0);
    qa_fmul(a, QR_R0, QR_R2, RA_HN_Z);
    qa_fsub(a, RB_RR_Z, RB_RD_Z, QR_R0);

    /* Specular = max(dot(R, L), 0)^16 * RB_SHAD * 0.75 */
    qa_dot3(a, QR_R0, RA_L_X, RA_L_Y, RA_L_Z, RB_RR_X, RB_RR_Y, RB_RR_Z);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);                 /* ^2  */
    qa_fmul(a, QR_R0, QR_R0, QR_R0);                 /* ^4  */
    qa_fmul(a, QR_R0, QR_R0, QR_R0);                 /* ^8  */
    qa_fmul(a, QR_R0, QR_R0, QR_R0);                 /* ^16 */
    qa_fmul(a, QR_R0, QR_R0, RB_SHAD);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.75f);
    qa_fmul(a, RB_SPEC, QR_R0, QR_R1);
    /* Suppress specular on matte checkerboard ground plane (hit_id == 1) */
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, RB_HIT_ID);
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_1_INT);
    qa_ldi_f32(a, QPU_COND_ZS, RB_SPEC, 0.0f);

    /* Base shaded color: col = alb * diff + spec */
    qa_mov(a, QPU_COND_ALWAYS, QR_R2, RB_DIFF);
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, RB_SPEC);
    qa_fmul(a, QR_R0, RB_ALB_R, QR_R2);
    qa_fadd(a, RA_COL_R, QR_R0, QR_R3);
    qa_fmul(a, QR_R0, RB_ALB_G, QR_R2);
    qa_fadd(a, RA_COL_G, QR_R0, QR_R3);
    qa_fmul(a, QR_R0, RB_ALB_B, QR_R2);
    qa_fadd(a, RA_COL_B, QR_R0, QR_R3);

    /* Distance horizon fog on ground plane (hit_id == 1) */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RB_BEST_T);
    qa_fmul_imm(a, QPU_COND_ALWAYS, QR_R0, QR_R0, QPU_SIMM_0_03125); /* t / 32 */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.85f);
    qa_fmin(a, RB_FOG, QR_R0, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, RB_HIT_ID);
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_1_INT);
    /* col = col + fog * (horizon - col) when hit_id == 1 */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.50f);
    qa_fsub(a, QR_R0, QR_R1, RA_COL_R);
    qa_fmul(a, QR_R0, QR_R0, RB_FOG);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_R, RA_COL_R, QR_R0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.66f);
    qa_fsub(a, QR_R0, QR_R1, RA_COL_G);
    qa_fmul(a, QR_R0, QR_R0, RB_FOG);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_G, RA_COL_G, QR_R0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.88f);
    qa_fsub(a, QR_R0, QR_R1, RA_COL_B);
    qa_fmul(a, QR_R0, QR_R0, RB_FOG);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_B, RA_COL_B, QR_R0);

    if (stop <= 9u) return qa_debug_end(a);
    /* ==== 9. 1-Bounce Raytraced Reflection (for Sphere 1, hit_id == 2) ====== */
    /* Default reflected color = sky along R.y */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RB_RR_Y);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
    qa_add_imm(a, QPU_OP_ADD_FMIN, QPU_COND_ALWAYS, false, QR_R2, QR_R0, QPU_SIMM_1_0);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.44f);
    qa_fmul(a, QR_R0, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.50f);
    qa_fadd(a, RA_REF_R, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.50f);
    qa_fmul(a, QR_R0, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.66f);
    qa_fadd(a, RA_REF_G, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.52f);
    qa_fmul(a, QR_R0, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.88f);
    qa_fadd(a, RA_REF_B, QR_R0, QR_R1);

    /* Reflection ray vs checkerboard ground plane */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.001f);
    qa_fmin(a, QR_R0, RB_RR_Y, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_SFU_RCP, QR_R0);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_PLANE_Y);
    qa_fsub(a, QR_R0, QR_R0, RA_SO_Y);
    qa_fmul(a, QR_R2, QR_R0, QR_R4);                 /* t_rp                  */
    /* Compute reflected checkerboard at so + t_rp * R */
    qa_fmul(a, QR_R0, QR_R2, RB_RR_X);
    qa_fadd(a, QR_R0, RA_SO_X, QR_R0);
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, RB_T0, QR_R0, QR_R0);
    qa_fmul(a, QR_R0, QR_R2, RB_RR_Z);
    qa_fadd(a, QR_R0, RA_SO_Z, QR_R0);
    qa_add_c(a, QPU_OP_ADD_FTOI, QPU_COND_ALWAYS, false, QR_R1, QR_R0, QR_R0);
    qa_add_c(a, QPU_OP_ADD_XOR, QPU_COND_ALWAYS, false, QR_R0, QR_R1, RB_T0);
    qa_add_imm(a, QPU_OP_ADD_AND, QPU_COND_ALWAYS, true, QR_NOP, QR_R0, QPU_SIMM_1_INT);
    /* Store checker shade in RB_T0 (0.85 light, 0.18 dark) */
    qa_ldi_f32(a, QPU_COND_ALWAYS, RB_T0, 0.85f);
    qa_ldi_f32(a, QPU_COND_ZC, RB_T0, 0.18f);
    /* Valid ground reflection iff R.y < -0.001 && 0.02 < t_rp < 35.0 */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.001f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, RB_RR_Y, QR_R1);
    qa_ldi_f32(a, QPU_COND_NC, QR_R2, -1.0f);        /* invalid if R.y >= 0   */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 35.0f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R1, QR_R2);
    qa_ldi_f32(a, QPU_COND_NS, QR_R2, -1.0f);        /* invalid if t_rp > 35  */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.02f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R1, QR_R2);
    /* NS => 0.02 < t_rp => valid ground reflection */
    qa_mov(a, QPU_COND_NS, RA_REF_R, RB_T0);
    qa_mov(a, QPU_COND_NS, RA_REF_G, RB_T0);
    qa_mov(a, QPU_COND_NS, RA_REF_B, RB_T0);

    /* Reflection ray vs Sphere 2 (shows cyan Sphere 2 reflected in Sphere 1!) */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_SO_X);
    qa_fsub(a, RB_OC_X, QR_R0, RA_S2_X);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_SO_Y);
    qa_fsub(a, RB_OC_Y, QR_R0, RA_S2_Y);
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RA_SO_Z);
    qa_fsub(a, RB_OC_Z, QR_R0, RA_S2_Z);
    /* b = dot(oc, R) */
    qa_mov(a, QPU_COND_ALWAYS, QR_R0, RB_OC_X);
    qa_fmul(a, QR_R0, QR_R0, RB_RR_X);
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RB_OC_Y);
    qa_fmul(a, QR_R1, QR_R1, RB_RR_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_mov(a, QPU_COND_ALWAYS, QR_R1, RB_OC_Z);
    qa_fmul(a, QR_R1, QR_R1, RB_RR_Z);
    qa_fadd(a, QR_R2, QR_R0, QR_R1);                 /* b                     */
    /* c = dot(oc, oc) - S2_R2 */
    qa_fmul(a, QR_R0, RB_OC_X, RB_OC_X);
    qa_fmul(a, QR_R1, RB_OC_Y, RB_OC_Y);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fmul(a, QR_R1, RB_OC_Z, RB_OC_Z);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_fsub(a, QR_R1, QR_R0, RA_S2_R2);
    /* disc = b*b - c; hit iff min(-b, disc) > 0.001 */
    qa_fmul(a, QR_R0, QR_R2, QR_R2);
    qa_fsub(a, QR_R0, QR_R0, QR_R1);
    qa_imm_add(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, false, QR_R1, QPU_SIMM_0, QR_R2);
    qa_fmin(a, QR_R0, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.001f);
    qa_add_c(a, QPU_OP_ADD_FSUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R1, QR_R0);
    qa_ldi_f32(a, QPU_COND_NS, RA_REF_R, 0.20f);
    qa_ldi_f32(a, QPU_COND_NS, RA_REF_G, 0.88f);
    qa_ldi_f32(a, QPU_COND_NS, RA_REF_B, 0.96f);

    /* Blend reflection into Sphere 1 (hit_id == 2): col = 0.55*col + 0.45*ref */
    qa_mov(a, QPU_COND_ALWAYS, QR_R3, RB_HIT_ID);
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_2_INT);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R2, 0.55f);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R3, 0.45f);
    qa_fmul(a, QR_R0, RA_COL_R, QR_R2);
    qa_fmul(a, QR_R1, RA_REF_R, QR_R3);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_R, QR_R0, QR_R1);
    qa_fmul(a, QR_R0, RA_COL_G, QR_R2);
    qa_fmul(a, QR_R1, RA_REF_G, QR_R3);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_G, QR_R0, QR_R1);
    qa_fmul(a, QR_R0, RA_COL_B, QR_R2);
    qa_fmul(a, QR_R1, RA_REF_B, QR_R3);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_B, QR_R0, QR_R1);

    if (stop <= 10u) return qa_debug_end(a);
    /* ==== 10. Sky Background + Sun Glow (when hit_id == 0) ================== */
    /* sun = max(dot(rd, L), 0)^16 */
    qa_dot3(a, QR_R0, RA_L_X, RA_L_Y, RA_L_Z, RB_RD_X, RB_RD_Y, RB_RD_Z);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, QR_R0, QR_R0, QR_R0);
    qa_fmul(a, RB_T1, QR_R0, QR_R0);                 /* sun^16                */

    /* ty = clamp(rd.y * 1.5 + 0.25, 0, 1) */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 1.5f);
    qa_fmul(a, QR_R0, RB_RD_Y, QR_R1);
    qa_add_imm(a, QPU_OP_ADD_FADD, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0_25);
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QPU_SIMM_0);
    qa_add_imm(a, QPU_OP_ADD_FMIN, QPU_COND_ALWAYS, false, QR_R2, QR_R0, QPU_SIMM_1_0);

    qa_mov(a, QPU_COND_ALWAYS, QR_R3, RB_HIT_ID);
    qa_add_imm(a, QPU_OP_ADD_SUB, QPU_COND_ALWAYS, true, QR_NOP, QR_R3, QPU_SIMM_0);
    /* sky_r = 0.50 - 0.44*ty + sun */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.44f);
    qa_fmul(a, QR_R0, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.50f);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_R, QR_R0, RB_T1);
    /* sky_g = 0.66 - 0.50*ty + 0.9*sun */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.50f);
    qa_fmul(a, QR_R0, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.66f);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.90f);
    qa_fmul(a, QR_R1, RB_T1, QR_R1);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_G, QR_R0, QR_R1);
    /* sky_b = 0.88 - 0.52*ty + 0.5*sun */
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, -0.52f);
    qa_fmul(a, QR_R0, QR_R2, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.88f);
    qa_fadd(a, QR_R0, QR_R0, QR_R1);
    qa_ldi_f32(a, QPU_COND_ALWAYS, QR_R1, 0.50f);
    qa_fmul(a, QR_R1, RB_T1, QR_R1);
    qa_add_c(a, QPU_OP_ADD_FADD, QPU_COND_ZS, false, RA_COL_B, QR_R0, QR_R1);

    if (stop <= 11u) return qa_debug_end(a);
    /* ==== 11. Clamp [0, 1], Pack RGBA8888 into r2, TLB Write & Thread End === */
    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R1, RA_COL_R, QPU_SIMM_0);
    qa_add_imm(a, QPU_OP_ADD_FMIN, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QPU_SIMM_1_0);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 0), -1, -1, false);

    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R1, RA_COL_G, QPU_SIMM_0);
    qa_add_imm(a, QPU_OP_ADD_FMIN, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QPU_SIMM_1_0);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 1), -1, -1, false);

    qa_add_imm(a, QPU_OP_ADD_FMAX, QPU_COND_ALWAYS, false, QR_R1, RA_COL_B, QPU_SIMM_0);
    qa_add_imm(a, QPU_OP_ADD_FMIN, QPU_COND_ALWAYS, false, QR_R1, QR_R1, QPU_SIMM_1_0);
    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R1, 2), -1, -1, false);

    qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_B, 3), -1, -1, false);

    qa_nop(a, QPU_SIG_SB_WAIT);
    qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
    qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_raw(a, v3d_qpu_sb_unlock(), -1, -1, false);

    return a->n;
}

/* the whole program, packed */
static inline u32 v3d_fs_raytrace_build(u64 *dst)
{
    return v3d_qpu_pack_program(dst, v3d_fs_raytrace_build_upto(dst, 99u));
}
