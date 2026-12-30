/* NV specialization of main's FX fragment shader and tiled texture layout.
 * No vertex shader or vertex repacking. T and S consume TMU P0 and P1.
 * A0..3 = source RGBA, A4..5 = ST, B0..3 = sample, B4..7 = destination.
 * The destination is RGB565 and its alpha is always treated as one. */
#pragma once
#include <cz/v3d_batch.h>
#include "v3d_shaders.h"

enum { BATCH_WORDS = 64, BATCH_BYTES = 256 * 1024 };

static inline u64 batch_add(unsigned op, unsigned dst, unsigned l, unsigned r,
                            unsigned ra, unsigned rb, unsigned signal)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(signal);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = op;
    i.waddr_add = dst;
    i.mux_add_a = l;
    i.mux_add_b = r;
    i.raddr_a = ra;
    i.raddr_b = rb;
    return v3d_qpu_msf(&i);
}

static inline u64 batch_mul(unsigned dst, unsigned l, unsigned r, unsigned ra, unsigned rb)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_mul = QPU_COND_ALWAYS;
    i.op_mul = QPU_OP_MUL_FMUL;
    i.ws = true;
    i.waddr_mul = dst;
    i.mux_mul_a = l;
    i.mux_mul_b = r;
    i.raddr_a = ra;
    i.raddr_b = rb;
    return v3d_qpu_msf(&i);
}

static inline unsigned batch_unpack(u64 *dst, unsigned offset)
{
    dst[0] = v3d_qpu_nop(QPU_SIG_NONE);
    for (unsigned k = 0; k < 4; k++) {
        v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
        i.pm = i.ws = true;
        i.unpack = 4 + k;
        i.cond_add = QPU_COND_ALWAYS;
        i.op_add = QPU_OP_ADD_FMAX;
        i.waddr_add = offset + k;
        i.mux_add_a = i.mux_add_b = QPU_MUX_R4;
        dst[k+1] = v3d_qpu_msf(&i);
    }
    return 5;
}

static inline unsigned batch_shader(u64 *dst, unsigned blend)
{
    enum { N = QPU_R_NOP, A = QPU_MUX_A, B = QPU_MUX_B, T = 57, S = 56 };
    unsigned n = 0;
    dst[n++] = v3d_qpu_load_w();
    for (unsigned k = 0; k < 6; k++) {
        dst[n++] = v3d_qpu_vary_mul_w();
        dst[n++] = batch_add(QPU_OP_ADD_FADD, k, QPU_MUX_R0, QPU_MUX_R5, N, N, QPU_SIG_NONE);
    }
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = batch_add(QPU_OP_ADD_OR, T, A, A, 5, N, QPU_SIG_NONE);
    dst[n++] = batch_add(QPU_OP_ADD_OR, S, A, A, 4, N, QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(10); /* load TMU0 */
    n += batch_unpack(dst+n, 0);
    for (unsigned k = 0; k < 4; k++)
        dst[n++] = batch_mul(k, A, B, k, k);
    dst[n++] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    if (blend) {
        dst[n++] = v3d_qpu_nop(8); /* load tile colour */
        n += batch_unpack(dst+n, 4);
        dst[n++] = batch_add(QPU_OP_ADD_FSUB, QPU_W_ACC3, B, A, 3, QPU_SIMM_1_0, QPU_SIG_SMALL_IMM);
    }
    for (unsigned k = 0; k < 3; k++) {
        if (blend) {
            dst[n++] = batch_mul(QPU_W_ACC0, B, QPU_MUX_R3, N, 4+k);
            if (blend == CZ_V3D_BATCH_STRAIGHT) {
                dst[n++] = batch_add(QPU_OP_ADD_OR, QPU_W_ACC1, A, A, 3, N, QPU_SIG_NONE);
                dst[n++] = batch_mul(QPU_W_ACC1, A, QPU_MUX_R1, k, N);
            }
            dst[n++] = batch_add(QPU_OP_ADD_FADD, QPU_W_ACC1,
                                 blend == CZ_V3D_BATCH_STRAIGHT ? QPU_MUX_R1 : A,
                                 QPU_MUX_R0, k, N, QPU_SIG_NONE);
        } else {
            dst[n++] = batch_add(QPU_OP_ADD_OR, QPU_W_ACC1, A, A, k, N, QPU_SIG_NONE);
        }
        dst[n++] = v3d_qpu_pack_lane(QPU_MUX_R1, k);
    }
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_B, 3);
    dst[n++] = v3d_qpu_write_tlb_z(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_write_tlb_color(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(QPU_SIG_PROG_END);
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_sb_unlock();
    return n;
}

/* AG100-R Tables 26-27. Configure both faces, full mask, ALWAYS, KEEP on
 * fail and use the selected operation on pass. Z testing always passes,
 * and its writes stay disabled so the packed depth bits remain zero. */
static inline unsigned batch_stencil_shader(u64 *dst)
{
    unsigned n = 0;
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    dst[n++] = batch_add(QPU_OP_ADD_OR, 43, QPU_MUX_A, QPU_MUX_A,
                         QPU_R_UNIF, QPU_R_NOP, QPU_SIG_NONE);
    dst[n++] = v3d_qpu_write_tlb_z(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(QPU_SIG_PROG_END);
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_sb_unlock();
    return n;
}

/* Per-level LT/T addressing, including the padded pitch for smaller mips. */
static inline unsigned batch_pixel(unsigned x, unsigned y, unsigned pitch, bool lt)
{
    unsigned in = (y & 3) * 4 + (x & 3);
    if (lt) return (y >> 2) * pitch * 4 + (x >> 2) * 16 + in;
    static const u8 order[2][4] = {{0,3,1,2},{2,1,3,0}};
    unsigned across = pitch >> 5, odd = (y >> 5) & 1;
    unsigned tx = odd ? across - 1 - (x >> 5) : x >> 5;
    return 1024 * ((y >> 5) * across + tx) +
           256 * order[odd][((y >> 4) & 1) * 2 + ((x >> 4) & 1)] +
           (((y >> 2) & 3) * 4 + ((x >> 2) & 3)) * 16 + in;
}
