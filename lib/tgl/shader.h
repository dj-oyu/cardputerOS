/* Fragment shaders that a sketch brings as text (tglFragmentShader).
 *
 *   shader.c      GLSL (the fragment part of GLSL ES 1.00, 2D textures at level 0)
 *                 to a list of scalar operations; functions are inlined
 *   shader_tidy.c the operations rearranged: less to do for a pixel
 *   shader_qpu.c  the operations to QPU instructions for drivers/vc/v3d.c
 *   shader_cpu.c  the operations on the CPU, where there is no V3D
 *
 * The QPU has no memory protection and nothing stops a program that loops
 * for ever.  So the operations below are all there is: none of them writes
 * memory or reads any but the uniforms and the textures that the driver knows
 * to be there, and every loop has a number of rounds
 * known here.  See docs/modules/tgl.md. */
#pragma once
#include "tgl_priv.h"
#include <cz/v3d_tex.h>

enum {
    SL_NOP, SL_MOV,
    SL_FADD, SL_FSUB, SL_FMIN, SL_FMAX, SL_MAXABS, SL_FTOI, SL_ITOF, SL_IADD, SL_AND, SL_OR, SL_XOR,
    SL_FMUL,
    SL_RCP, SL_RSQ, SL_EXP2, SL_LOG2,
    SL_BYTE,                /* d = byte cc of a, 0..1; right behind its SL_TEX */
    SL_SEL,                 /* d = cc(a) ? b : c                              */
    SL_TEX,                 /* d = the 4 bytes of texture cc at (a, b); in no loop and no region */
    SL_CUBE,                /* stage-only cube lookup at direction (a,b,c) */
    SL_UNIF, SL_VARY,       /* d = input a; only at the start, in order       */
    SL_LOOP, SL_ENDLOOP,    /* again while a is not 0 in any lane; c: rounds at most */
    SL_SKIP, SL_ENDSKIP,    /* past the end when cc(a) is true in no lane     */
    SL_ALPHA,               /* a: the pixel's alpha, when it is not 1; right before SL_COLOR */
    SL_COLOR,               /* a b c: the pixel, last                         */
    /* Graphics-stage uint values are raw words, never float carriers. */
    SL_UTOF, SL_USUB, SL_UMUL, SL_UDIV, SL_UMOD, SL_USHL, SL_USHR, SL_ULT, SL_UMIN, SL_UMAX,
    SL_LOD,                 /* stage only: retain b as LOD for the next lookup, pass a through */
    SL_DERIV,               /* stage-only unary screen derivative, cc = x/y/width */
};
/* What SL_SEL and SL_SKIP ask of the 32 bits of `a` (the QPU's own numbers). */
enum { SL_ZS = 2, SL_ZC = 3, SL_NS = 4, SL_NC = 5 };

/* Operands: a value (0..) or a constant (~index into k[]). */
typedef struct { u8 op, cc, closed; i32 d, a, b, c; } sl_ins_t;

enum { SL_UNITS = 4, SL_STAGE_UNITS = 8, SL_MAX_LOOKUPS = 64 };     /* textures; reads of them in a program */
enum { SL_U_TEX = 64, SL_U_OWN = 128, SL_U_TIME = 240, SL_U_W, SL_U_H, SL_U_FRAME };   /* SL_UNIF: not one of the sketch's; from TEX on: width, height of each texture; from OWN on: own[] */
#define SL_MAX_UNIFORMS 64
#define SL_MAX_INPUTS   (SL_MAX_UNIFORMS + 4 + 2 * SL_UNITS + 48)
#define SL_PRE_INPUT    0x10000     /* in pre[]: an input, not an operation */
#define SL_MAX_COST     100000u     /* instructions for one pixel, at worst: 0.4 s a picture, V3D_WAIT_MS is 0.9 s */

/* Fullscreen specializations use the sign of a uniform or its difference
 * with a literal. The mask is a branch outcome, never a float cache key. */
typedef struct { u32 slot, literal, reverse, raw; } sl_guard_t;
enum { SL_GUARDS = 2, SL_VARIANTS = 1 << SL_GUARDS };

typedef struct sl_prog {
    sl_ins_t *ins;
    u32  n, nv;                     /* operations; values                     */
    u32 *k;
    u32  nk;
    u32  uniforms;                  /* floats tglShader() must pass           */
    u32  cost;                      /* instructions for one pixel, at worst   */
    /* shader_qpu.c */
    u64 *code;
    u32  words;
    u64 *plain;                     /* the same without rounding to bytes, for the screen; NULL: code */
    u32  plain_words;
    /* shader_tidy.c */
    sl_ins_t *raw; u32 nraw;        /* as compiled                            */
    sl_ins_t *pre; u32 npre;        /* once a frame, on the CPU; operand i: what pre[i] made */
    u16  own[48]; u32 nown;         /* the inputs that come from pre[]        */
    u8   input[SL_MAX_INPUTS]; u32 inputs;          /* the uniform stream     */
    u8   lookup[SL_MAX_LOOKUPS]; u32 lookups;       /* the texture of each SL_TEX, in order */
    u64  hash;                      /* of the source                          */
    size_t len;
    u32 nguards;
    sl_guard_t guards[SL_GUARDS];
    struct sl_prog *variant[SL_VARIANTS];
} sl_prog_t;

const sl_prog_t *sl_specialize(const sl_prog_t *p, const u32 *u);

/* Live program bytes, including variants owned by the root. */
static inline size_t sl_program_bytes(const sl_prog_t *p)
{
    size_t bytes = 0;
    for (u32 i = 0; i <= SL_VARIANTS; i++) {
        const sl_prog_t *q = i ? p->variant[i-1] : p;
        if (q) bytes += sizeof(*q) + (q->n + q->nraw + q->npre) * sizeof(sl_ins_t) +
                       q->nk * sizeof(u32) + (q->words + q->plain_words) * sizeof(u64);
    }
    return bytes;
}

/* NULL and err (its line and column are the shader's).  Both need a stack of
 * SL_STACK: functions are compiled inside of each other. */
#define SL_STACK (192u << 10)
sl_prog_t *sl_compile(const char *src, size_t len, tgl_error_t *err);
void sl_free(sl_prog_t *p);
sl_prog_t *sl_compile_qpu(const char *src, size_t len, tgl_error_t *err, bool background);
#if defined(CZ_FOX_BENCH) || defined(SL_CACHE_TEST)
void sl_cache_reset(void);
void sl_cache_stats(u32 *hit, u32 *miss, u32 *bytes);
/* Diagnostic reads borrow these arrays only until the next yield. */
u64 sl_cache_revision(void);
const sl_prog_t *sl_cache_get(unsigned i, const char **src, size_t *len, u32 *kind);
#endif
/* false and err: too long, or more values at a time than there are registers. */
enum { SL_ROUND_K = 5 };
extern const float sl_round_k[SL_ROUND_K];     /* constants sl_qpu() needs in k[] when there are lookups */
bool sl_qpu_build(sl_prog_t *p, tgl_error_t *err, bool background);
/* Stage adapter: paired scalar IR in hardware input order. When conditional,
 * the extra SL_ALPHA before alpha and RGB is the discard predicate. */
u32 sl_qpu_fragment(sl_ins_t *ins, u32 n, u32 nv, const u32 *k, bool conditional,
                    u64 *code, u32 cap);
static inline bool sl_qpu(sl_prog_t *p, tgl_error_t *err) { return sl_qpu_build(p, err, false); }
/* The program for a target (it rounds to bytes when it reads textures: what
 * it stores is read again) or for the screen. */
static inline const u64 *sl_code(const sl_prog_t *p, bool target, u32 *words)
{
    const bool plain = !target && p->plain;
    if (words) *words = plain ? p->plain_words : p->words;
    return plain ? p->plain : p->code;
}
/* The textures (cz/v3d_tex.h, 0: none) and how they are read. */
typedef struct { int tex[SL_UNITS]; bool linear[SL_UNITS]; } sl_bind_t;
/* The picture; every `step`th pixel each way.  *u are the sketch's uniforms;
 * bind may be NULL when the shader reads no texture. */
bool sl_draw(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, u16 *px, int w, int h, int step);
/* The same into a target (cz_v3d_target_create()), all 8 bits of 4 channels. */
bool sl_draw_target(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int target);
/* Optional scratch belongs to this program and must be freed by its owner. */
bool sl_filter_preview(const sl_prog_t *p, const u32 *u, float t, u32 frame,
                       const sl_bind_t *bind, int target, u16 *px, int w, int h, void **workspace);
/* Makes ins, pre and input from raw: at most `frame` values once a frame; and
 * loops without what does not change in them. */
bool sl_tidy(sl_prog_t *p, i32 frame, bool loops);
void sl_lists(sl_prog_t *p);                        /* input[] and lookup[] from ins */
/* The uniform stream of a frame, p->inputs words. */
void sl_inputs(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int w, int h, u32 *in);
int  sl_reads(const sl_ins_t *s, i32 r[3]);         /* its operands           */
u32  sl_cost(const sl_ins_t *s, i32 n);             /* instructions for a pixel at worst */
bool sl_sweep(sl_ins_t *ins, i32 *n, i32 nv);       /* takes out what nobody needs, pairs the ends of regions */
/* One input that is not made by pre[] as bits. */
static inline u32 sl_input(u32 id, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int w, int h)
{
    if (id >= SL_U_TEX && id < SL_U_TEX + 2 * SL_UNITS) {
        u32 size[2] = { 1, 1 };
        if (bind) cz_v3d_tex_size(bind->tex[(id - SL_U_TEX) / 2], 0, &size[0], &size[1]);
        const tgl_cell_t s = { .f = (float)size[id & 1] };
        return s.u;
    }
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
