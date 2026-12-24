/* drivers/vc/v3d_fx_shader.h — fragment programs for what the Gouraud shader
 * cannot do: textures, fog, the alpha test, blending and colour masks.
 *
 * The V3D has no fixed units for these.  A draw's `shader` word
 * (CZ_V3D_FX_*, cz/v3d.h) says what its pixels need, and one program is built
 * for each word that occurs (drivers/vc/v3d.c keeps them).
 *
 * Varyings: r g b a, then s t with a texture.  Uniforms, in this order and
 * only those the word asks for:
 *   texture   P0, P1 (each TMU coordinate write takes the next one)
 *   env       r g b                    (CZ_V3D_FX_ENV_BLEND)
 *   alpha     the reference value
 *   fog       scale, then the offset (linear only), then r g b
 *
 * The payload's W is the eye-space distance under a perspective projection, so
 * fog needs no varying.  Blending reads the pixel from the tile buffer
 * (signal 8, into r4) after the scoreboard wait and before the Z write.  A
 * pixel that fails the alpha test writes neither Z nor colour.
 *
 * References: VideoCore IV 3D architecture guide, sections 3 and 4 (signals,
 * r4 unpacking, texture lookups); Mesa's vc4_program.c for the order of
 * texture coordinates and their parameters. */
#pragma once
#include "v3d_vs_shader.h"

#define V3D_FX_MAX_WORDS  160u
#define V3D_FX_UNIF_AT    V3D_GLU_POS_WORDS     /* behind the vertex shader's */
#define V3D_FX_MAX_UNIF   20u

enum { QPU_SIG_COLOR_LOAD = 8, QPU_SIG_LOAD_TMU0 = 10, QPU_W_TMU0_S = 56, QPU_W_TMU0_T = 57, QPU_UNPACK_R4_8A = 4 };

/* mov waddr, reg, under a condition */
static inline void v3d_fx_out(qpu_asm_t *a, u32 waddr, int reg, u32 cond)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    int ra = -1, rb = -1;
    bool r4 = false;
    const u32 m = qa_src_mux(reg, &ra, &rb, &r4);
    qa_guard(a, ra, rb, r4, false);
    i.cond_add = cond;
    i.op_add = QPU_OP_ADD_OR;
    i.waddr_add = waddr;
    i.mux_add_a = i.mux_add_b = m;
    if (ra >= 0) i.raddr_a = (u32)ra;
    if (rb >= 0) i.raddr_b = (u32)rb;
    qa_raw(a, v3d_qpu_msf(&i), -1, -1, false);
}

/* The four bytes of r4 as floats 0..1 into regfile B from register `to`. */
static inline void v3d_fx_unpack(qpu_asm_t *a, int to)
{
    qa_nop(a, QPU_SIG_NONE);
    for (u32 k = 0; k < 4u; k++) {
        v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
        i.pm = true;                     /* unpack r4, not a regfile A read   */
        i.unpack = QPU_UNPACK_R4_8A + k;
        i.cond_add = QPU_COND_ALWAYS;
        i.op_add = QPU_OP_ADD_FMAX;
        i.waddr_add = (u32)to + k;
        i.ws = true;
        i.mux_add_a = i.mux_add_b = QPU_MUX_R4;
        qa_raw(a, v3d_qpu_msf(&i), -1, to + (int)k, false);
    }
}

/* out = value * factor for channel k: source in ra0..3, destination rb4..7. */
static inline void v3d_fx_term(qpu_asm_t *a, int out, int value, u32 factor, int k)
{
    const int s = QRA(k), d = QRB(4 + k), sa = QRA(3), da = QRB(7);
    int f = QR_R2;
    switch (factor) {
    case CZ_V3D_BLEND_ZERO: QX_LDF(out, 0.f); return;
    case CZ_V3D_BLEND_ONE: QX_MOV(out, value); return;
    case CZ_V3D_BLEND_SRC_COLOR: f = s; break;
    case CZ_V3D_BLEND_INV_SRC_COLOR: QX_A(FSUB, QR_R2, S1F, s); break;
    case CZ_V3D_BLEND_DST_COLOR: f = d; break;
    case CZ_V3D_BLEND_INV_DST_COLOR: QX_A(FSUB, QR_R2, S1F, d); break;
    case CZ_V3D_BLEND_SRC_ALPHA: f = sa; break;
    case CZ_V3D_BLEND_INV_SRC_ALPHA: QX_A(FSUB, QR_R2, S1F, sa); break;
    case CZ_V3D_BLEND_DST_ALPHA: f = da; break;
    case CZ_V3D_BLEND_INV_DST_ALPHA: QX_A(FSUB, QR_R2, S1F, da); break;
    default:                             /* SRC_ALPHA_SATURATE                */
        if (k == 3) { QX_MOV(out, value); return; }
        QX_A(FSUB, QR_R2, S1F, da);
        QX_A(FMIN, QR_R2, QR_R2, sa);
        break;
    }
    QX_MUL(out, value, f);
}

static inline u32 v3d_fx_build(u64 *dst, u32 key)
{
    qpu_asm_t A = { dst, 0u, V3D_FX_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &A;
    const bool tex = key & CZ_V3D_FX_TEX, blend = key & CZ_V3D_FX_BLEND;
    const u32 env = CZ_V3D_FX_ENV(key), fog = CZ_V3D_FX_FOG(key), test = CZ_V3D_FX_ALPHA(key);
    const u32 mask = CZ_V3D_FX_MASK(key), eq = CZ_V3D_FX_EQ(key);
    const bool color = mask != 15u, load = color && (blend || mask);
    u32 pass = QPU_COND_ALWAYS;

    qa_raw(a, v3d_qpu_load_w(), -1, -1, false);          /* r3 = W            */
    for (int k = 0; k < (tex ? 6 : 4); k++) {
        qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);  /* r0 = vary * W     */
        QX_A(FADD, QRA(k), QR_R0, QR_R5);
    }
    if (fog)
        QX_MOV(QRB(8), QR_R3);

    if (tex) {
        v3d_fx_out(a, QPU_W_TMU0_T, QRA(5), QPU_COND_ALWAYS);
        v3d_fx_out(a, QPU_W_TMU0_S, QRA(4), QPU_COND_ALWAYS);
        qa_nop(a, QPU_SIG_LOAD_TMU0);
        v3d_fx_unpack(a, 0);
        for (int k = 0; k < 4; k++) {
            const int c = QRA(k), t = QRB(k);
            if (!(key & (k == 3 ? CZ_V3D_FX_TEX_A : CZ_V3D_FX_TEX_RGB)))
                continue;                                /* not in the format */
            if (k == 3 && env == CZ_V3D_FX_ENV_DECAL)
                continue;
            if (env == CZ_V3D_FX_ENV_REPLACE) {
                QX_MOV(c, t);
            } else if (k == 3 || env == CZ_V3D_FX_ENV_MODULATE) {
                QX_MUL(c, c, t);
            } else if (env == CZ_V3D_FX_ENV_DECAL) {
                QX_A(FSUB, QR_R0, t, c);
                QX_MUL(QR_R0, QR_R0, QRB(3));
                QX_A(FADD, c, c, QR_R0);
            } else if (env == CZ_V3D_FX_ENV_ADD) {
                QX_A(FADD, QR_R0, c, t);
                QX_A(FMIN, c, QR_R0, S1F);
            } else {
                QX_MUL(QR_R0, c, t);
                QX_A(FSUB, QR_R0, c, QR_R0);
                QX_MUL(QR_R1, t, QX_USRC);
                QX_A(FADD, c, QR_R0, QR_R1);
            }
        }
    }

    if (test) {                                          /* nothing below sets flags */
        const bool swap = test == CZ_V3D_FX_ALPHA_GREATER || test == CZ_V3D_FX_ALPHA_LEQUAL;
        QX_MOV(QR_R1, QX_USRC);
        if (swap) QX_FLAGS(FSUB, QR_R1, QRA(3)); else QX_FLAGS(FSUB, QRA(3), QR_R1);
        pass = test == CZ_V3D_FX_ALPHA_LESS || test == CZ_V3D_FX_ALPHA_GREATER ? QPU_COND_NS
             : test == CZ_V3D_FX_ALPHA_EQUAL ? QPU_COND_ZS
             : test == CZ_V3D_FX_ALPHA_NOTEQUAL ? QPU_COND_ZC : QPU_COND_NC;
    }

    if (fog && color) {
        QX_MUL(QR_R0, QRB(8), QX_USRC);
        if (fog == CZ_V3D_FX_FOG_LINEAR) {
            QX_A(FSUB, QR_R0, QX_USRC, QR_R0);
            QX_A(FMAX, QR_R0, QR_R0, S0);
        } else {
            if (fog == CZ_V3D_FX_FOG_EXP2) {
                QX_MUL(QR_R0, QR_R0, QR_R0);
                QX_A(FSUB, QR_R0, S0, QR_R0);
            }
            QX_MOV(QX_SFU_EXP, QR_R0);
            QX_MOV(QR_R0, QR_R4);
        }
        QX_A(FMIN, QRB(9), QR_R0, S1F);
        for (int k = 0; k < 3; k++) {                    /* fog + f * (c - fog) */
            QX_MOV(QR_R1, QX_USRC);
            QX_A(FSUB, QR_R2, QRA(k), QR_R1);
            QX_MUL(QR_R2, QR_R2, QRB(9));
            QX_A(FADD, QRA(k), QR_R1, QR_R2);
        }
    }

    qa_nop(a, QPU_SIG_SB_WAIT);
    if (load) {
        qa_nop(a, QPU_SIG_COLOR_LOAD);
        v3d_fx_unpack(a, 4);
    }
    for (int k = 0; k < 4 && color; k++) {
        int out = QRA(k);
        if (mask >> k & 1u) {
            QX_MOV(QRA(8 + k), QRB(4 + k));
            out = QRA(8 + k);
        } else if (blend) {
            out = QRA(8 + k);
            if (eq == CZ_V3D_FX_EQ_MIN) {
                QX_A(FMIN, out, QRA(k), QRB(4 + k));
            } else if (eq == CZ_V3D_FX_EQ_MAX) {
                QX_A(FMAX, out, QRA(k), QRB(4 + k));
            } else {
                v3d_fx_term(a, QR_R0, QRA(k), CZ_V3D_FX_SRC(key), k);
                v3d_fx_term(a, QR_R1, QRB(4 + k), CZ_V3D_FX_DST(key), k);
                if (eq == CZ_V3D_FX_EQ_ADD) QX_A(FADD, out, QR_R0, QR_R1);
                else if (eq == CZ_V3D_FX_EQ_SUB) QX_A(FSUB, out, QR_R0, QR_R1);
                else QX_A(FSUB, out, QR_R1, QR_R0);
            }
        }
        /* a byte of ra8..ra11 or ra0..ra3: packed below */
        if (out == QRA(k)) QX_MOV(QRA(8 + k), out);
    }
    for (u32 k = 0; k < 4u && color; k++) {              /* saturates          */
        qa_guard(a, (int)(8u + k), -1, false, false);
        qa_raw(a, v3d_qpu_op1(true, QPU_OP_MUL_FMUL, QPU_W_ACC2, false, QPU_MUX_A, QPU_MUX_B, 8u + k,
                              QPU_SIMM_1_0, true, QPU_PACK_MUL_8A + k), -1, -1, false);
    }
    v3d_fx_out(a, QPU_W_TLB_Z, QRB(15), pass);
    if (color)
        v3d_fx_out(a, QPU_W_TLB_COLOR_ALL, QR_R2, pass);
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_nop(a, QPU_SIG_SB_UNLOCK);
    return A.n;
}

/* The vertex shader of these draws: the colour as it is, alpha from nz, and
 * with a texture s t from nx ny. */
static inline u32 v3d_vs_fx_build(u64 *dst, bool tex)
{
    qpu_asm_t A = { dst, 0u, V3D_VS_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &A;
    v3d_vs_emit_begin(a, 9u);
    for (int k = 0; k < 3; k++)
        QX_MOV(QRB(8 + k), QR_VPM_RD);
    for (int k = 0; k < 3; k++)
        QX_MOV(QRA(16 + k), QR_VPM_RD);
    v3d_vs_emit_position(a);
    v3d_vs_emit_screen(a);
    for (int k = 0; k < 3; k++)
        QX_MOV(QR_VPM_WR, QRA(16 + k));
    QX_MOV(QR_VPM_WR, QRB(10));
    for (int k = 0; k < 2 && tex; k++)
        QX_MOV(QR_VPM_WR, QRB(8 + k));
    v3d_vs_emit_end(a);
    return A.n;
}

/* The fragment uniforms of one draw; p: the TMU's two configuration words. */
static inline u32 v3d_fx_uniforms(const cz_v3d_gl_fx_t *x, const u32 p[2], u32 *u)
{
    u32 n = 0;
    const u32 key = x->shader, fog = CZ_V3D_FX_FOG(key);
    if (key & CZ_V3D_FX_TEX) {
        u[n++] = p[0];
        u[n++] = p[1];
        if (CZ_V3D_FX_ENV(key) == CZ_V3D_FX_ENV_BLEND && (key & CZ_V3D_FX_TEX_RGB))
            for (int k = 0; k < 3; k++) u[n++] = v3d_f32_bits(x->env[k]);
    }
    if (CZ_V3D_FX_ALPHA(key))
        u[n++] = v3d_f32_bits(x->alpha_ref);
    if (fog && CZ_V3D_FX_MASK(key) != 15u) {
        u[n++] = v3d_f32_bits(x->fog[0]);
        if (fog == CZ_V3D_FX_FOG_LINEAR) u[n++] = v3d_f32_bits(x->fog[1]);
        for (int k = 0; k < 3; k++) u[n++] = v3d_f32_bits(x->fog_rgb[k]);
    }
    return n;
}
