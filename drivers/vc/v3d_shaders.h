/* drivers/vc/v3d_shaders.h — pre-assembled VideoCore IV QPU microcode.
 *
 * Targets Broadcom VideoCore IV (V3D 2.x) 64-bit QPU ALU instruction format
 * (Broadcom VideoCore IV 3D Architecture Reference Guide, Section 3).
 *
 * Varying interpolation contract:
 *   Reading QPU_R_VARY (raddr 35) returns A*(x-x0) + B*(y-y0) and loads C into
 *   r5 on the NEXT cycle.  Multiplying `vary` by payload W (raddr_a 15) and
 *   adding r5 in the next instruction yields perspective-correct v in [0, 1].
 *   FMUL with pm=1 and pack=8A..8D converts float [0.0, 1.0] into saturated
 *   uint8 [0, 255] in RGBA8888 byte lanes 0..3 of r2.  SB_WAIT acquires the
 *   tile scoreboard before TLB_Z / TLB_COLOR_ALL writes; PROG_END is followed
 *   by two delay slots ending with SB_UNLOCK. */
#pragma once
#include <cz/types.h>
#include <string.h>

/* ---- 64-bit QPU ALU instruction bit fields -------------------------------- */
#define V3D_QPU_SIG_SHIFT        60u
#define V3D_QPU_UNPACK_SHIFT     57u
#define V3D_QPU_PM               (1ULL << 56)
#define V3D_QPU_PACK_SHIFT       52u
#define V3D_QPU_COND_ADD_SHIFT   49u
#define V3D_QPU_COND_MUL_SHIFT   46u
#define V3D_QPU_SF               (1ULL << 45)
#define V3D_QPU_WS               (1ULL << 44)
#define V3D_QPU_WADDR_ADD_SHIFT  38u
#define V3D_QPU_WADDR_MUL_SHIFT  32u
#define V3D_QPU_OP_MUL_SHIFT     29u
#define V3D_QPU_OP_ADD_SHIFT     24u
#define V3D_QPU_RADDR_A_SHIFT    18u
#define V3D_QPU_RADDR_B_SHIFT    12u
#define V3D_QPU_ADD_A_SHIFT       9u
#define V3D_QPU_ADD_B_SHIFT       6u
#define V3D_QPU_MUL_A_SHIFT       3u
#define V3D_QPU_MUL_B_SHIFT       0u

enum { QPU_SIG_NONE = 1, QPU_SIG_THRSW = 2, QPU_SIG_PROG_END = 3,
       QPU_SIG_SB_WAIT = 4, QPU_SIG_SB_UNLOCK = 5, QPU_SIG_LAST_THRSW = 6,
       QPU_SIG_SMALL_IMM = 13, QPU_SIG_LOAD_IMM = 14 };
enum { QPU_MUX_R0 = 0, QPU_MUX_R1 = 1, QPU_MUX_R2 = 2, QPU_MUX_R3 = 3,
       QPU_MUX_R4 = 4, QPU_MUX_R5 = 5, QPU_MUX_A = 6, QPU_MUX_B = 7 };
enum { QPU_R_PAYLOAD_W = 15, QPU_R_UNIF = 32, QPU_R_VARY = 35,
       QPU_R_NOP = 39,
       /* Table 5 small immediates (when sig == QPU_SIG_SMALL_IMM): */
       QPU_SIMM_0 = 0, QPU_SIMM_1_INT = 1, QPU_SIMM_2_INT = 2, QPU_SIMM_3_INT = 3,
       QPU_SIMM_1_0 = 32, QPU_SIMM_2_0 = 33, QPU_SIMM_4_0 = 34, QPU_SIMM_8_0 = 35,
       QPU_SIMM_0_03125 = 43, QPU_SIMM_0_0625 = 44, QPU_SIMM_0_125 = 45,
       QPU_SIMM_0_25 = 46, QPU_SIMM_0_5 = 47 };
enum { QPU_W_ACC0 = 32, QPU_W_ACC1 = 33, QPU_W_ACC2 = 34, QPU_W_ACC3 = 35,
       QPU_W_NOP = 39, QPU_W_TLB_Z = 44,
       QPU_W_TLB_COLOR_MS = 45, QPU_W_TLB_COLOR_ALL = 46,
       QPU_W_SFU_RECIP = 52, QPU_W_SFU_RECIPSQRT = 53,
       QPU_W_SFU_EXP = 54, QPU_W_SFU_LOG = 55 };
enum { QPU_OP_ADD_NOP = 0, QPU_OP_ADD_FADD = 1, QPU_OP_ADD_FSUB = 2,
       QPU_OP_ADD_FMIN = 3, QPU_OP_ADD_FMAX = 4, QPU_OP_ADD_FTOI = 7,
       QPU_OP_ADD_ITOF = 8, QPU_OP_ADD_ADD = 12, QPU_OP_ADD_SUB = 13, QPU_OP_ADD_SHR = 14,
       QPU_OP_ADD_SHL = 17, QPU_OP_ADD_AND = 20, QPU_OP_ADD_OR = 21, QPU_OP_ADD_XOR = 22,
       QPU_OP_MUL_NOP = 0, QPU_OP_MUL_FMUL = 1, QPU_OP_MUL_V8MIN = 4 };   /* 7 is V8SUBS */
enum { QPU_PACK_NOP = 0, QPU_PACK_MUL_8A = 4, QPU_PACK_MUL_8B = 5,
       QPU_PACK_MUL_8C = 6, QPU_PACK_MUL_8D = 7,
       QPU_COND_NEVER = 0, QPU_COND_ALWAYS = 1,
       QPU_COND_ZS = 2, QPU_COND_ZC = 3,
       QPU_COND_NS = 4, QPU_COND_NC = 5,
       QPU_COND_CS = 6, QPU_COND_CC = 7 };

typedef struct {
    u32  sig, unpack, pack;
    bool pm, ws, sf;
    u32  cond_add, waddr_add, op_add, mux_add_a, mux_add_b;
    u32  cond_mul, waddr_mul, op_mul, mux_mul_a, mux_mul_b;
    u32  raddr_a, raddr_b;
} v3d_qpu_msf_t;

static inline u64 v3d_qpu_msf(const v3d_qpu_msf_t *i)
{
    u64 w = 0;
    w |= (u64)i->sig       << V3D_QPU_SIG_SHIFT;
    w |= (u64)i->unpack    << V3D_QPU_UNPACK_SHIFT;
    if (i->pm) w |= V3D_QPU_PM;
    w |= (u64)i->pack      << V3D_QPU_PACK_SHIFT;
    w |= (u64)i->cond_add  << V3D_QPU_COND_ADD_SHIFT;
    w |= (u64)i->cond_mul  << V3D_QPU_COND_MUL_SHIFT;
    if (i->sf) w |= V3D_QPU_SF;
    if (i->ws) w |= V3D_QPU_WS;
    w |= (u64)i->waddr_add << V3D_QPU_WADDR_ADD_SHIFT;
    w |= (u64)i->waddr_mul << V3D_QPU_WADDR_MUL_SHIFT;
    w |= (u64)i->op_mul    << V3D_QPU_OP_MUL_SHIFT;
    w |= (u64)i->op_add    << V3D_QPU_OP_ADD_SHIFT;
    w |= (u64)i->raddr_a   << V3D_QPU_RADDR_A_SHIFT;
    w |= (u64)i->raddr_b   << V3D_QPU_RADDR_B_SHIFT;
    w |= (u64)i->mux_add_a << V3D_QPU_ADD_A_SHIFT;
    w |= (u64)i->mux_add_b << V3D_QPU_ADD_B_SHIFT;
    w |= (u64)i->mux_mul_a << V3D_QPU_MUL_A_SHIFT;
    w |= (u64)i->mux_mul_b << V3D_QPU_MUL_B_SHIFT;
    return w;
}

/* 32-bit Load Immediate (Broadcom VideoCore IV Arch Ref §3.2, sig = 14). */
static inline u64 v3d_qpu_ldi(u32 waddr_add, bool ws, u32 cond_add, u32 imm32)
{
    u64 w = (u64)QPU_SIG_LOAD_IMM << V3D_QPU_SIG_SHIFT;
    w |= (u64)cond_add        << V3D_QPU_COND_ADD_SHIFT;
    w |= (u64)QPU_COND_NEVER  << V3D_QPU_COND_MUL_SHIFT;
    if (ws) w |= V3D_QPU_WS;
    w |= (u64)waddr_add       << V3D_QPU_WADDR_ADD_SHIFT;
    w |= (u64)QPU_W_NOP       << V3D_QPU_WADDR_MUL_SHIFT;
    w |= (u64)imm32;
    return w;
}

static inline u32 v3d_f32_bits(float f)
{
    u32 u;
    memcpy(&u, &f, 4);
    return u;
}

static inline v3d_qpu_msf_t v3d_qpu_idle_pair(u32 sig)
{
    v3d_qpu_msf_t i = {0};
    i.sig = sig;
    i.cond_add = QPU_COND_NEVER;
    i.cond_mul = QPU_COND_NEVER;
    i.waddr_add = QPU_W_NOP;
    i.waddr_mul = QPU_W_NOP;
    i.raddr_a = QPU_R_NOP;
    i.raddr_b = QPU_R_NOP;
    return i;
}

static inline u64 v3d_qpu_nop(u32 sig)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(sig);
    return v3d_qpu_msf(&i);
}

static inline u64 v3d_qpu_sb_unlock(void) { return v3d_qpu_nop(QPU_SIG_SB_UNLOCK); }

/* mov r3, payload_W (raddr_a = 15) */
static inline u64 v3d_qpu_load_w(void)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = QPU_OP_ADD_OR;
    i.waddr_add = QPU_W_ACC3;
    i.raddr_a = QPU_R_PAYLOAD_W;
    i.mux_add_a = QPU_MUX_A;
    i.mux_add_b = QPU_MUX_A;
    return v3d_qpu_msf(&i);
}

/* fmul r0, vary, r3 — reads varying delta & triggers hardware load of C into r5 */
static inline u64 v3d_qpu_vary_mul_w(void)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_mul = QPU_COND_ALWAYS;
    i.op_mul = QPU_OP_MUL_FMUL;
    i.waddr_mul = QPU_W_ACC0;
    i.raddr_a = QPU_R_VARY;
    i.mux_mul_a = QPU_MUX_A;
    i.mux_mul_b = QPU_MUX_R3;
    return v3d_qpu_msf(&i);
}

/* fadd r1, r0, r5 — completes perspective-correct varying interpolation */
static inline u64 v3d_qpu_vary_add_c(void)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = QPU_OP_ADD_FADD;
    i.waddr_add = QPU_W_ACC1;
    i.mux_add_a = QPU_MUX_R0;
    i.mux_add_b = QPU_MUX_R5;
    return v3d_qpu_msf(&i);
}

/* fmul.8{a,b,c,d} r2, src, 1.0f — packs float [0..1] into RGBA8888 byte lane */
static inline u64 v3d_qpu_pack_lane(u32 src_mux, u32 lane)
{
    static const u32 lane_pack[4] = { QPU_PACK_MUL_8A, QPU_PACK_MUL_8B,
                                      QPU_PACK_MUL_8C, QPU_PACK_MUL_8D };
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
    i.pm = true;
    i.pack = lane_pack[lane & 3u];
    i.cond_mul = QPU_COND_ALWAYS;
    i.op_mul = QPU_OP_MUL_FMUL;
    i.waddr_mul = QPU_W_ACC2;
    i.raddr_b = QPU_SIMM_1_0;
    i.mux_mul_a = src_mux;
    i.mux_mul_b = QPU_MUX_B;
    return v3d_qpu_msf(&i);
}

static inline u64 v3d_qpu_write_tlb_z(u32 sig)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(sig);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = QPU_OP_ADD_OR;
    i.waddr_add = QPU_W_TLB_Z;
    i.raddr_b = QPU_R_PAYLOAD_W;
    i.mux_add_a = QPU_MUX_B;
    i.mux_add_b = QPU_MUX_B;
    return v3d_qpu_msf(&i);
}

static inline u64 v3d_qpu_write_tlb_color(u32 sig)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(sig);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = QPU_OP_ADD_OR;
    i.waddr_add = QPU_W_TLB_COLOR_ALL;
    i.mux_add_a = QPU_MUX_R2;
    i.mux_add_b = QPU_MUX_R2;
    return v3d_qpu_msf(&i);
}

#define V3D_FS_GOURAUD_WORDS 17u
#define V3D_FS_GOURAUD_PANEL_WORDS 51u
#define V3D_FS_DUMMY_WORDS   10u

/* Build the 17-word Gouraud fragment shader (3 varyings: R, G, B in [0..1]). */
static inline u32 v3d_fs_gouraud_build(u64 *dst)
{
    u32 n = 0;
    dst[n++] = v3d_qpu_load_w();                     /*  0: mov r3, W            */
    dst[n++] = v3d_qpu_vary_mul_w();                 /*  1: fmul r0, vary(R), r3 */
    dst[n++] = v3d_qpu_vary_add_c();                 /*  2: fadd r1, r0, r5      */
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_R1, 0);     /*  3: fmul.8a r2, r1, 1.0  */
    dst[n++] = v3d_qpu_vary_mul_w();                 /*  4: fmul r0, vary(G), r3 */
    dst[n++] = v3d_qpu_vary_add_c();                 /*  5: fadd r1, r0, r5      */
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_R1, 1);     /*  6: fmul.8b r2, r1, 1.0  */
    dst[n++] = v3d_qpu_vary_mul_w();                 /*  7: fmul r0, vary(B), r3 */
    dst[n++] = v3d_qpu_vary_add_c();                 /*  8: fadd r1, r0, r5      */
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_R1, 2);     /*  9: fmul.8c r2, r1, 1.0  */
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_B,  3);     /* 10: fmul.8d r2, 1.0, 1.0 */
    dst[n++] = v3d_qpu_nop(QPU_SIG_SB_WAIT);         /* 11: sbwait               */
    dst[n++] = v3d_qpu_write_tlb_z(QPU_SIG_NONE);    /* 12: mov tlbz, Z          */
    dst[n++] = v3d_qpu_write_tlb_color(QPU_SIG_NONE);/* 13: mov tlbc, r2         */
    dst[n++] = v3d_qpu_nop(QPU_SIG_PROG_END);        /* 14: thrend               */
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);            /* 15: delay slot 1         */
    dst[n++] = v3d_qpu_sb_unlock();                  /* 16: delay slot 2 + sbdone*/
    return n;
}

/* acc[dst] = acc[a] OP small-immediate k (an integer 0..15, or 16..31 = -16..-1,
 * whose low five bits are k: what a shift reads). */
static inline u64 v3d_qpu_int_imm(u32 op, u32 dst, u32 a, u32 k)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = op;
    i.waddr_add = QPU_W_ACC0 + dst;
    i.raddr_b = k & 31u;
    i.mux_add_a = a;
    i.mux_add_b = QPU_MUX_B;
    return v3d_qpu_msf(&i);
}

/* acc[dst] = acc[a] OP acc[b] */
static inline u64 v3d_qpu_int_acc(u32 op, u32 dst, u32 a, u32 b)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = op;
    i.waddr_add = QPU_W_ACC0 + dst;
    i.mux_add_a = a;
    i.mux_add_b = b;
    return v3d_qpu_msf(&i);
}

/* The Gouraud shader for a panel that takes RGB565 high byte first (the
 * ST7789): it writes colours whose 565 tile store, read as little-endian
 * halfwords, is already byte-swapped, so the frame goes to SPI as it is.
 *
 * From the packed word W = R | G<<8 | B<<16 it forms v = r5<<11 | g6<<5 | b5,
 * swaps it to s = v>>8 | (v&255)<<8, and writes s's three fields back as the
 * channels the store packs: R' = s>>11, G' = (s>>5)&63, B' = s&31, each as the
 * 8-bit value with its top bits repeated below (R' << 3 | R' >> 2, G' << 2 |
 * G' >> 4).  The device's undithered store rounds, as (X - X/32 + 4) / 8 and
 * (X - X/64 + 2) / 4 (measured with `v3d storetest`), and gives back exactly
 * R' and G' from those; a store that truncates would too.  A plain R' << 3
 * came out one step low near the top (248 -> 30), which after the swap is a
 * large error.  The tile store must not dither (VC4_PIXEL_BGR565). */
static inline u32 v3d_fs_gouraud_panel_build(u64 *dst)
{
    u32 n = v3d_fs_gouraud_build(dst) - 6u;          /* up to the sbwait      */
    const u32 R0 = QPU_MUX_R0, R1 = QPU_MUX_R1, R2 = QPU_MUX_R2, R3 = QPU_MUX_R3;
    /* v = r5<<11 | g6<<5 | b5 into r0 */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 0, R2, 24);   /* r0 = W<<24        */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 1, R2, 16);   /* r1 = W<<16        */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 0, R0, 27);   /* r0 = r5           */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 1, R1, 26);   /* r1 = g6           */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 0, R0, 11);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 1, R1, 5);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 0, R0, R1);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 1, R2, 8);    /* r1 = W<<8         */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 1, R1, 27);   /* r1 = b5           */
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 0, R0, R1);    /* r0 = v            */
    /* s = ((v | v<<16) >> 8), its low 16 bits */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 1, R0, 16);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 0, R0, R1);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 0, R0, 8);    /* r0 = s (+ junk)   */
    /* R' = (s<<16)>>27 << 3, G' = (s<<21)>>26 << 10, B' = (s<<27)>>27 << 19 */
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 1, R0, 16);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 2, R0, 21);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 3, R0, 27);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 1, R1, 27);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 2, R2, 26);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 3, R3, 27);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 1, R1, 3);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 2, R2, 10);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHL, 3, R3, 19);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 1, R1, R2);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 1, R1, R3);    /* r1 = top bits     */
    /* repeat the top bits below: R and B from >> 5, G from >> 6 */
    dst[n++] = v3d_qpu_ldi(QPU_W_ACC0, false, QPU_COND_ALWAYS, 0x00070007u);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 2, R1, 5);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_AND, 2, R2, R0);
    dst[n++] = v3d_qpu_ldi(QPU_W_ACC0, false, QPU_COND_ALWAYS, 0x00000300u);
    dst[n++] = v3d_qpu_int_imm(QPU_OP_ADD_SHR, 3, R1, 6);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_AND, 3, R3, R0);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 1, R1, R2);
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 1, R1, R3);
    dst[n++] = v3d_qpu_ldi(QPU_W_ACC0, false, QPU_COND_ALWAYS, 0xff000000u);   /* alpha */
    dst[n++] = v3d_qpu_int_acc(QPU_OP_ADD_OR, 2, R1, R0);    /* r2 = W'           */
    dst[n++] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    dst[n++] = v3d_qpu_write_tlb_z(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_write_tlb_color(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(QPU_SIG_PROG_END);
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_sb_unlock();
    return n;
}

/* Solid-white diagnostic shader (0 varyings) for bring-up isolation. */
static inline u32 v3d_fs_dummy_build(u64 *dst)
{
    u32 n = 0;
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_B, 0);
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_B, 1);
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_B, 2);
    dst[n++] = v3d_qpu_pack_lane(QPU_MUX_B, 3);
    dst[n++] = v3d_qpu_nop(QPU_SIG_SB_WAIT);
    dst[n++] = v3d_qpu_write_tlb_z(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_write_tlb_color(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_nop(QPU_SIG_PROG_END);
    dst[n++] = v3d_qpu_nop(QPU_SIG_NONE);
    dst[n++] = v3d_qpu_sb_unlock();
    return n;
}
