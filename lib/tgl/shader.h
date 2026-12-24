/* Fragment shaders that a sketch brings as text (tglFragmentShader).
 *
 *   shader.c      GLSL (the fragment part of GLSL ES 1.00, without textures)
 *                 to a list of scalar operations; functions are inlined
 *   shader_qpu.c  the operations to QPU instructions for drivers/vc/v3d.c
 *   shader_cpu.c  the operations on the CPU, where there is no V3D
 *
 * The QPU has no memory protection and nothing stops a program that loops
 * for ever.  So the operations below are all there is: none of them writes
 * memory or reads any but the uniforms, and every loop has a number of rounds
 * known here.  See docs/modules/tgl.md. */
#pragma once
#include "tgl_priv.h"

enum {
    SL_NOP, SL_MOV,
    SL_FADD, SL_FSUB, SL_FMIN, SL_FMAX, SL_MAXABS, SL_FTOI, SL_ITOF, SL_IADD, SL_AND, SL_OR, SL_XOR,
    SL_FMUL,
    SL_RCP, SL_RSQ, SL_EXP2, SL_LOG2,
    SL_SEL,                 /* d = cc(a) ? b : c                              */
    SL_UNIF, SL_VARY,       /* d = input a; only at the start, in order       */
    SL_LOOP, SL_ENDLOOP,    /* again while a is not 0 in any lane; c: rounds at most */
    SL_SKIP, SL_ENDSKIP,    /* past the end when cc(a) is true in no lane     */
    SL_COLOR,               /* a b c: the pixel, last                         */
};
/* What SL_SEL and SL_SKIP ask of the 32 bits of `a` (the QPU's own numbers). */
enum { SL_ZS = 2, SL_ZC = 3, SL_NS = 4, SL_NC = 5 };

/* Operands: a value (0..) or a constant (~index into k[]). */
typedef struct { u8 op, cc, closed; i32 d, a, b, c; } sl_ins_t;

enum { SL_U_TIME = 240, SL_U_W, SL_U_H, SL_U_FRAME };   /* SL_UNIF: not one of the sketch's */
#define SL_MAX_UNIFORMS 64
#define SL_MAX_COST     60000u      /* instructions for one pixel, at worst: 0.3 s a picture */

typedef struct {
    sl_ins_t *ins;
    u32  n, nv;                     /* operations; values                     */
    u32 *k;
    u32  nk;
    u32  uniforms;                  /* floats tglShader() must pass           */
    u32  cost;                      /* instructions for one pixel, at worst   */
    /* shader_qpu.c */
    u64 *code;
    u32  words;
    u8   input[SL_MAX_UNIFORMS + 4]; u32 inputs;    /* the uniform stream     */
    u64  hash;                      /* of the source                          */
    size_t len;
} sl_prog_t;

/* NULL and err (its line and column are the shader's).  Both need a stack of
 * SL_STACK: functions are compiled inside of each other. */
#define SL_STACK (128u << 10)
sl_prog_t *sl_compile(const char *src, size_t len, tgl_error_t *err);
void sl_free(sl_prog_t *p);
/* false and err: too long, or more values at a time than there are registers. */
bool sl_qpu(sl_prog_t *p, tgl_error_t *err);
/* The picture; every `step`th pixel each way.  *u are the sketch's uniforms. */
bool sl_draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, u16 *px, int w, int h, int step);
/* One input of the uniform stream as bits. */
static inline u32 sl_input(u32 id, const u32 *u, float t, u32 frame, int w, int h)
{
    const tgl_cell_t v = { .f = id == SL_U_TIME ? t : id == SL_U_W ? (float)w : id == SL_U_H ? (float)h : (float)frame };
    return id < SL_MAX_UNIFORMS ? u[id] : v.u;
}
/* One lane of one operation, also for constants. */
u32 sl_alu(u32 op, u32 a, u32 b);
static inline bool sl_cond(u32 cc, u32 v) { return cc == SL_ZS ? !v : cc == SL_ZC ? v : cc == SL_NS ? v >> 31 : !(v >> 31); }

/* The tests compute as the V3D was measured to (run 63): sums and products are
 * cut off towards zero, 0 times anything is 0, and 1/x, 1/sqrt, exp2 and log2
 * have about 13 bits; which, only the V3D knows. */
#ifdef CZ_SELFTEST_TGL
extern int sl_like_v3d;                         /* 1: cut off, 2: and rough functions */
static inline float sl_chop(double exact)
{
    tgl_cell_t r = { .f = (float)exact };
    const double got = r.f < 0 ? -(double)r.f : r.f, want = exact < 0 ? -exact : exact;
    if (got > want && got <= 3.4028234663852886e38) r.u--;      /* too large: infinite */
    return r.u << 1 >> 24 ? r.f : 0;
}
static inline float sl_product(float a, float b) { return a == 0 || b == 0 ? 0 : sl_chop((double)a * b); }
static inline float sl_rough(float f, u32 of) { return sl_like_v3d > 1 ? f * (1 + (float)((int)(of * 2654435761u >> 24) - 128) * 1e-6f) : f; }
#endif
