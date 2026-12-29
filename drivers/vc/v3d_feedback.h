/* Trusted standalone transform-feedback kernel. VDR_SETUP has a four
 * bit row count. Use up to three contiguous blocks (12, 12, 8), then a
 * single VDW_SETUP store after every attribute has been consumed.
 * AG100-R Tables 32-36. One SRQ worker owns the reserved VPM rows. */
#pragma once
#include "v3d_raytrace_shader.h"

enum { V3D_TF_BLOCK = 12 };

static inline void v3d_tf_transfer(qpu_asm_t *a, bool store, u32 setup)
{
    enum { SETUP = 49, DMA = 50, N = QPU_R_NOP };
    qa_raw(a, v3d_qpu_ldi(SETUP,store,QPU_COND_ALWAYS,setup),-1,-1,false);
    qa_raw(a, v3d_qpu_op1(false,QPU_OP_ADD_OR,DMA,store,QPU_MUX_A,QPU_MUX_A,
                          QPU_R_UNIF,N,false,0),-1,-1,false);
    u32 m = store ? QPU_MUX_B : QPU_MUX_A;
    qa_raw(a, v3d_qpu_op1(false,QPU_OP_ADD_OR,QPU_W_NOP,false,m,m,
                          store ? N : DMA,store ? DMA : N,false,0),-1,-1,false);
}

static inline void v3d_tf_load(qpu_asm_t *a, unsigned rows)
{
    for (unsigned base=0; base<rows; base+=V3D_TF_BLOCK) {
        unsigned n = CZ_MIN(rows-base, (unsigned)V3D_TF_BLOCK);
        v3d_tf_transfer(a,false,0x83001000u | (n<<16) | (base<<4));
    }
}

static inline void v3d_tf_store(qpu_asm_t *a, unsigned rows)
{
    qa_raw(a,v3d_qpu_ldi(49,true,QPU_COND_ALWAYS,0xc0000000u),-1,-1,false);
    v3d_tf_transfer(a,true,0x80104000u | (rows<<23));
}
