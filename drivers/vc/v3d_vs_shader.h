/* drivers/vc/v3d_vs_shader.h — vertex work on the QPUs (GL shader mode).
 *
 * With a GL shader record the V3D runs two programs per batch of up to 16
 * vertices: the coordinate shader while binning (the binner needs the
 * clip-space and screen positions to clip, cull and sort the triangles into
 * tiles), and the vertex shader while rendering (screen position, depth, 1/w
 * and the varyings the fragment shader interpolates).  Both read the vertex
 * attributes the vertex cache DMA put in the VPM and write their results back
 * to the VPM, one row (16 lanes, one 32-bit value per vertex) at a time.
 *
 * Inputs (one interleaved array, cz_v3d_gl_vertex_t, 36 bytes):
 *   x y z  nx ny nz  r g b          (object space, the colour in 0..1)
 * The coordinate shader selects only the position (12 bytes, rows 0..2), the
 * vertex shader both parts (rows 0..8).
 *
 * Outputs (vc4 layout, as Mesa's vc4_program.c writes them):
 *   coordinate shader: Xc Yc Zc Wc, XsYs, Zs, 1/Wc
 *   vertex shader:     XsYs, Zs, 1/Wc, r g b
 * XsYs is screen X and Y relative to the viewport centre in 12.4 fixed point,
 * X in the low 16 bits; the binner adds the Viewport Offset packet.
 *
 * Uniforms (one stream for both shaders: the coordinate shader reads the
 * first V3D_GLU_POS_WORDS of it):
 *   0..15  projection * modelview, column-major
 *   16 17  X and Y scale: 16 * w / 2 and -16 * h / 2 (rows point down)
 *   18 19  Z scale and offset (0.5, 0.5: NDC z -> 0..1)
 *   lit vertex shader only:
 *   20..28 the modelview's upper 3x3, column-major (normals)
 *   29..31 -L, L the eye-space direction the light shines along
 *   32..37 diffuse and ambient per channel: dR aR dG aG dB aB
 * The lighting is TinyGL's GL_LIGHT0 (gl_frontend.c shade_vertex): the
 * normal is transformed, normalized, d = max(0, n . -L), and each channel is
 * min(1, c * (ambient + d * diffuse)). */
#pragma once
#include "v3d_rt_heavy_shader.h"

#define V3D_GLU_POS_WORDS 20u
#define V3D_GLU_LIT_WORDS 38u
#define V3D_VS_MAX_WORDS  128u

/* VPM generic block setup (VideoCore IV reference, 7.x): horizontal rows of
 * 32-bit values, stride 1, `num` rows from row `addr` (num 16 is written 0). */
static inline u32 v3d_vpm_setup(u32 num, u32 addr)
{
    return ((num & 15u) << 20) | (1u << 12) | (1u << 11) | (2u << 8) | (addr & 0xffu);
}

/* clip = M * (x, y, z, 1) for the inputs in rb0..rb2, into rb4..rb7; the
 * uniform stream gives M one column at a time. */
static inline void v3d_vs_emit_position(qpu_asm_t *a)
{
    const int in[3] = { QRB(0), QRB(1), QRB(2) };
    for (int r = 0; r < 4; r++)
        QX_MUL(QRB(4 + r), in[0], QX_USRC);
    for (int c = 1; c < 3; c++) {
        for (int r = 0; r < 4; r++) {
            QX_MUL(QR_R0, in[c], QX_USRC);
            QX_A(FADD, QRB(4 + r), QRB(4 + r), QR_R0);
        }
    }
    for (int r = 0; r < 4; r++)
        QX_A(FADD, QRB(4 + r), QRB(4 + r), QX_USRC);
    /* 1/Wc into ra4 */
    QX_MOV(QR_SFU_RCP, QRB(7));
    QX_MOV(QRA(4), QR_R4);
}

/* XsYs, Zs, 1/Wc into the VPM (uniforms 16..19). */
static inline void v3d_vs_emit_screen(qpu_asm_t *a)
{
    QX_LDU(QRA(5), 0xffffu);
    QX_MUL(QR_R0, QRB(4), QRA(4));
    QX_MUL(QR_R0, QR_R0, QX_USRC);              /* x scale */
    QX_A(FTOI, QR_R1, QR_R0, QR_R0);
    QX_A(AND, QR_R1, QR_R1, QRA(5));
    QX_MUL(QR_R0, QRB(5), QRA(4));
    QX_MUL(QR_R0, QR_R0, QX_USRC);              /* y scale */
    QX_A(FTOI, QR_R2, QR_R0, QR_R0);
    QX_A(SHL, QR_R2, QR_R2, QX_SIMM(16));       /* small immediate 16 is -16: shifts by 16 */
    QX_A(OR, QR_VPM_WR, QR_R1, QR_R2);
    QX_MUL(QR_R0, QRB(6), QRA(4));
    QX_MUL(QR_R0, QR_R0, QX_USRC);              /* z scale */
    QX_A(FADD, QR_VPM_WR, QR_R0, QX_USRC);      /* z offset */
    QX_MOV(QR_VPM_WR, QRA(4));
}

static inline void v3d_vs_emit_end(qpu_asm_t *a)
{
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_nop(a, QPU_SIG_NONE);
}

/* The coordinate shader. */
static inline u32 v3d_cs_build(u64 *dst)
{
    qpu_asm_t A = { dst, 0u, V3D_VS_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &A;
    QX_LDU(QR_VR_SETUP, v3d_vpm_setup(3u, 0u));
    QX_LDU(QR_VW_SETUP, v3d_vpm_setup(0u, 0u));
    for (int k = 0; k < 3; k++)
        QX_MOV(QRB(k), QR_VPM_RD);
    v3d_vs_emit_position(a);
    for (int r = 0; r < 4; r++)
        QX_MOV(QR_VPM_WR, QRB(4 + r));
    v3d_vs_emit_screen(a);
    v3d_vs_emit_end(a);
    return A.n;
}

/* The vertex shader, with or without GL_LIGHT0. */
static inline u32 v3d_vs_build(u64 *dst, bool lit)
{
    qpu_asm_t A = { dst, 0u, V3D_VS_MAX_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &A;
    QX_LDU(QR_VR_SETUP, v3d_vpm_setup(9u, 0u));
    QX_LDU(QR_VW_SETUP, v3d_vpm_setup(0u, 0u));
    for (int k = 0; k < 3; k++)
        QX_MOV(QRB(k), QR_VPM_RD);
    for (int k = 0; k < 3; k++)
        QX_MOV(QRB(8 + k), QR_VPM_RD);           /* normal: rb8..rb10  */
    for (int k = 0; k < 3; k++)
        QX_MOV(QRB(16 + k), QR_VPM_RD);          /* colour: rb16..rb18 */
    v3d_vs_emit_position(a);
    v3d_vs_emit_screen(a);
    if (!lit) {
        for (int k = 0; k < 3; k++)
            QX_MOV(QR_VPM_WR, QRB(16 + k));
        v3d_vs_emit_end(a);
        return A.n;
    }
    /* n_eye = N * n into rb11..rb13 */
    for (int r = 0; r < 3; r++)
        QX_MUL(QRB(11 + r), QRB(8), QX_USRC);
    for (int c = 1; c < 3; c++) {
        for (int r = 0; r < 3; r++) {
            QX_MUL(QR_R0, QRB(8 + c), QX_USRC);
            QX_A(FADD, QRB(11 + r), QRB(11 + r), QR_R0);
        }
    }
    /* 1/|n_eye| (kept away from 1/0) */
    QX_MUL(QR_R0, QRB(11), QRB(11));
    QX_MUL(QR_R1, QRB(12), QRB(12));
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_MUL(QR_R1, QRB(13), QRB(13));
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_LDF(QRA(6), 1e-12f);
    QX_A(FMAX, QR_SFU_RSQ, QR_R0, QRA(6));
    /* d = max(0, (n_eye . -L) / |n_eye|) */
    QX_MUL(QR_R0, QRB(11), QX_USRC);
    QX_MUL(QR_R1, QRB(12), QX_USRC);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_MUL(QR_R1, QRB(13), QX_USRC);
    QX_A(FADD, QR_R0, QR_R0, QR_R1);
    QX_MUL(QR_R0, QR_R0, QR_R4);
    QX_A(FMAX, QR_R0, QR_R0, QX_SIMM(0));
    for (int k = 0; k < 3; k++) {
        QX_MUL(QR_R1, QR_R0, QX_USRC);           /* d * diffuse    */
        QX_A(FADD, QR_R1, QR_R1, QX_USRC);       /* + ambient      */
        QX_MUL(QR_R1, QR_R1, QRB(16 + k));       /* * colour       */
        QX_A(FMIN, QR_VPM_WR, QR_R1, QX_SIMM(32)); /* at most 1.0  */
    }
    v3d_vs_emit_end(a);
    return A.n;
}

/* The uniform stream of one draw (V3D_GLU_LIT_WORDS words when lit,
 * V3D_GLU_POS_WORDS otherwise); returns the word count. */
static inline u32 v3d_gl_uniforms(const cz_v3d_gl_draw_t *d, u32 *u)
{
    u32 n = 0;
    for (int k = 0; k < 16; k++)
        u[n++] = v3d_f32_bits(d->mvp[k]);
    u[n++] = v3d_f32_bits(d->vp[2] * 8.0f);
    u[n++] = v3d_f32_bits(d->vp[3] * -8.0f);
    u[n++] = v3d_f32_bits(0.5f);
    u[n++] = v3d_f32_bits(0.5f);
    if (!d->lit)
        return n;
    for (int k = 0; k < 9; k++)
        u[n++] = v3d_f32_bits(d->nmat[k]);
    for (int k = 0; k < 3; k++)
        u[n++] = v3d_f32_bits(-d->light[k]);
    for (int k = 0; k < 3; k++) {
        u[n++] = v3d_f32_bits(d->diff[k]);
        u[n++] = v3d_f32_bits(d->amb[k]);
    }
    return n;
}
