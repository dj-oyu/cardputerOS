/* TinyGL sketches: register code to AArch64 machine code.
 *
 * Every check of the interpreter (vm.c) stays: pointers, array indices,
 * division, call depth, stack, and the poll in loops and calls.  What goes is
 * the dispatch and most of the memory traffic: a slot of the frame lives in a
 * machine register for as long as its value is needed.
 *
 * Per function: liveness of the slots, joined into webs (all definitions and
 * uses that must share a place), then registers for the webs, most used per
 * instruction first.  A local whose address the sketch takes stays in memory.
 * Results are the interpreter's bit for bit; no multiply-add is fused.  Two
 * things that C leaves undefined differ: a pointer that has left its variable
 * does not find the neighbours, which may be in registers, and a word that
 * straddles the end of the memory reads spare bytes instead of stopping.
 *
 * Registers of the generated code:
 *   x19 the sketch's memory   x20 tgl_vm_t   x21 the frame   w22 fuel
 *   x23 save area: return addresses and saved registers, out of the sketch's reach
 *   w24-w28 s8-s15 values that live across calls   w9-w15 s16-s31 other values
 *   w0-w8 w16 w17 s0-s7 arguments and scratch
 *
 * The code generator is portable, so the host suite runs it under ASan; the
 * code itself runs on AArch64 only. */
#include "tgl_priv.h"
#include <cz/mem.h>
#include <math.h>
#include <string.h>

enum { ANY, INT, FLT };
enum { XMEM = 19, XVM = 20, XFP = 21, WFUEL = 22, XSAVE = 23 };
#define ZR        31
#define FUEL      512
#define SAVE      64u                   /* save area per call                */
#define CODE_MAX  (1u << 18)            /* words: the reach of a conditional branch */
#define MAX_DENSE 1024u
#define NOWHERE   0xffu
#define INTS      12                    /* w9-w15, w24-w28; then s16-s31, s8-s15 */
#define REGS      (INTS + 24)
/* the entry's stack frame */
#define SP_ARGS   160
#define SP_RET    288
#define SP_POLL   304
#define SP_SIZE   512

enum { TRAP_DIV, TRAP_ADDR, TRAP_INDEX, TRAP_DEPTH, TRAP_STACK, TRAP_NATIVE };
enum { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE };

typedef struct {
    u32 len, target;                    /* words; jump goal or ~0            */
    i32 def;
    u8  dcls;
    bool falls, clobber, leaf;          /* leaf: does not need x30           */
    u32 nuse;
    u16 use[34];
    u8  ucls[34];
} op_t;

typedef struct { u32 lo, hi, web, next; } seg_t;    /* 2p: before instruction p, 2p+1: after */
typedef struct { u32 weight, len, hint, first; u32 votes[3]; u8 cls, reg; bool cross; } web_t;
typedef struct { i32 slot; bool index; i32 off; u32 n; } known_t;   /* checked: index < n, or n bytes at slot + off */
typedef struct { u32 at, to; u8 kind; } fix_t;      /* kind: F_* */
enum { F_PC, F_FUNC, F_LIT, F_PTR };
typedef struct { u32 at, pc, value, back; u8 kind, reg; bool poll; } stub_t;

typedef struct {
    const tgl_prog_t *p;
    tgl_vm_t *vm;
    bool fail;
    u32 *out, n, cap;
    fix_t *fix; u32 nfix, cfix;
    stub_t *stub; u32 nstub, cstub;
    u32 *lit; u32 nlit, clit;
    void **ptr; u32 nptr, cptr;
    u32 *map;                           /* register code index -> code word  */
    u32 *entry;                         /* per function                      */
    u8 (*pcls)[8], *rcls, *deep;        /* deep: calls check depth and stack */
    u32 exit, trap, poll;               /* common code                       */
    /* the function */
    const tgl_func_t *f;
    u32 nslot, ndense, nins, nblk, words, nseg, nweb;
    i32 *dense;                         /* slot -> dense number, -1 memory   */
    u16 *slot_of;
    u32 *pcs, *at;                      /* instruction -> pc, pc - entry -> instruction */
    u32 *blk;                           /* first instruction of each block   */
    u32 *blk_of;
    u64 *in;                            /* live at the start of each block   */
    seg_t *seg; u32 *seg_at;            /* by dense slot, ascending          */
    web_t *web;
    bool leaf;
    u32 used;                           /* registers this function writes    */
    u32 i;                              /* the instruction being translated  */
    u8  *aimed;                         /* instructions that jumps lead to    */
    known_t known[8]; u32 nknown;       /* on every way to this instruction   */
    i32 product; u32 stride;            /* w7 = slot * stride, or slot -1     */
} jit_t;

/* ---- memory for the work --------------------------------------------------------- */
static void *need(jit_t *j, size_t n, size_t size)
{
    void *q = j->fail ? NULL : cz_calloc(n ? n : 1, size);
    if (!q) j->fail = true;
    return q;
}
static bool grow(jit_t *j, void **a, u32 *cap, u32 want, size_t size)
{
    if (j->fail) return false;
    if (want <= *cap) return true;
    const u32 c = want * 2 + 32;
    void *q = cz_realloc(*a, c * size);
    if (!q) { j->fail = true; return false; }
    *a = q;
    *cap = c;
    return true;
}

static u32 emit(jit_t *j, u32 w)
{
    if (j->n >= CODE_MAX) j->fail = true;
    if (!grow(j, (void **)&j->out, &j->cap, j->n + 1, 4)) return 0;
    j->out[j->n] = w;
    return j->n++;
}
static void fixup(jit_t *j, u32 at, u32 to, u8 kind)
{
    if (grow(j, (void **)&j->fix, &j->cfix, j->nfix + 1, sizeof(fix_t))) j->fix[j->nfix++] = (fix_t){ at, to, kind };
}
/* Aim the branch or literal load at word `at` at word `to`. */
static void aim(jit_t *j, u32 at, u32 to)
{
    if (j->fail) return;
    u32 *w = &j->out[at];
    const u32 d = to - at;
    if ((*w & 0x7c000000u) == 0x14000000u) *w |= d & 0x3ffffffu;                    /* b, bl */
    else if ((*w & 0x9f000000u) == 0x10000000u) *w |= (d & 0x7ffffu) << 5;          /* adr   */
    else *w |= (d & 0x7ffffu) << 5;                             /* b.cond, cbz, ldr literal  */
}
static void to_stub(jit_t *j, u32 at, u8 kind, u32 reg, u32 value)
{
    if (grow(j, (void **)&j->stub, &j->cstub, j->nstub + 1, sizeof(stub_t)))
        j->stub[j->nstub++] = (stub_t){ .at = at, .pc = j->pcs[j->i], .value = value, .kind = kind, .reg = (u8)reg };
}

/* ---- instructions ------------------------------------------------------------------- */
#define RRR(base, d, a, b)  emit(j, (base) | (u32)(b) << 16 | (u32)(a) << 5 | (u32)(d))
#define RR(base, d, a)      emit(j, (base) | (u32)(a) << 5 | (u32)(d))
enum {
    A_ADD = 0x0b000000, A_SUB = 0x4b000000, A_ADDX = 0x8b000000, A_SUBX = 0xcb000000, A_SUBS = 0x6b000000,
    A_AND = 0x0a000000, A_ORR = 0x2a000000, A_EOR = 0x4a000000, A_ORN = 0x2a200000,
    A_LSLV = 0x1ac02000, A_LSRV = 0x1ac02400, A_ASRV = 0x1ac02800, A_SDIV = 0x1ac00c00, A_UDIV = 0x1ac00800,
    A_MUL = 0x1b007c00,
    A_FADD = 0x1e202800, A_FSUB = 0x1e203800, A_FMUL = 0x1e200800, A_FDIV = 0x1e201800,
    A_FMOV = 0x1e204000, A_FABS = 0x1e20c000, A_FNEG = 0x1e214000, A_FSQRT = 0x1e21c000,
    A_FLOOR = 0x1e254000, A_CEIL = 0x1e24c000,
    A_W2S = 0x1e270000, A_S2W = 0x1e260000, A_SCVTF = 0x1e220000, A_UCVTF = 0x1e230000,
    A_FCVTZS = 0x1e380000, A_FCVTZU = 0x1e390000, A_FCMP = 0x1e202000, A_FCMP0 = 0x1e202008,
};
static void mov_w(jit_t *j, u32 d, u32 s) { if (d != s) RRR(A_ORR, d, ZR, s); }
static void mov_x(jit_t *j, u32 d, u32 s) { RRR(0xaa000000u, d, ZR, s); }
static void mov_s(jit_t *j, u32 d, u32 s) { if (d != s) RR(A_FMOV, d, s); }
static void mov_imm(jit_t *j, u32 d, u32 v)
{
    if (!(v >> 16)) emit(j, 0x52800000u | v << 5 | d);
    else if (!(~v >> 16)) emit(j, 0x12800000u | (~v & 0xffffu) << 5 | d);
    else {
        emit(j, 0x52a00000u | (v >> 16) << 5 | d);
        if (v & 0xffffu) emit(j, 0x72800000u | (v & 0xffffu) << 5 | d);
    }
}
/* d = a + v; a and d are not w31.  Uses w17 for large values. */
static void add_imm(jit_t *j, bool wide, u32 d, u32 a, i32 v)
{
    const u32 sf = wide ? 1u << 31 : 0, sub = v < 0 ? 1u << 30 : 0;
    const u32 m = v < 0 ? 0u - (u32)v : (u32)v;
    if (!m) { if (d != a) { if (wide) mov_x(j, d, a); else mov_w(j, d, a); } return; }
    if (m >> 24) {
        mov_imm(j, 17, m);
        RRR(sf | sub | A_ADD, d, a, 17);
        return;
    }
    if (m >> 12) { emit(j, 0x11400000u | sf | sub | (m >> 12) << 10 | a << 5 | d); a = d; }
    if (m & 0xfffu) emit(j, 0x11000000u | sf | sub | (m & 0xfffu) << 10 | a << 5 | d);
}
static void cmp_imm(jit_t *j, u32 a, u32 v)
{
    if (v < 4096) emit(j, 0x7100001fu | v << 10 | a << 5);
    else if (0u - v < 4096) emit(j, 0x3100001fu | (0u - v) << 10 | a << 5);
    else if (!(v & 0xfffu) && v < 1u << 24) emit(j, 0x7140001fu | (v >> 12) << 10 | a << 5);
    else { mov_imm(j, 17, v); RRR(A_SUBS, ZR, a, 17); }
}
static void bitfield(jit_t *j, bool sign, u32 d, u32 a, u32 immr, u32 imms) { emit(j, (sign ? 0x13000000u : 0x53000000u) | immr << 16 | imms << 10 | a << 5 | d); }
static u32 branch(jit_t *j, u32 cond) { return emit(j, 0x54000000u | cond); }

/* Loads and stores: size 0 byte, 1 half, 2 word, 3 double; `kind` bits of the
 * unsigned-offset form.  fp: the SIMD register file. */
enum { STORE = 0, LOAD = 1, LOADS = 3 };            /* LOADS: sign extended into w */
static void mem_imm(jit_t *j, u32 size, bool fp, u32 op, u32 t, u32 base, u32 off)
{
    if (!(off & ((1u << size) - 1)) && off >> size < 4096)
        emit(j, 0x39000000u | size << 30 | (fp ? 1u << 26 : 0) | op << 22 | off >> size << 10 | base << 5 | t);
    else {
        mov_imm(j, 17, off);
        emit(j, 0x38206800u | size << 30 | (fp ? 1u << 26 : 0) | op << 22 | 17u << 16 | base << 5 | t);
    }
}
/* t = [base + (u32)w << (scaled ? size : 0)] */
static void mem_reg(jit_t *j, u32 size, bool fp, u32 op, u32 t, u32 base, u32 w, bool scaled)
{
    emit(j, 0x38204800u | size << 30 | (fp ? 1u << 26 : 0) | op << 22 | w << 16 | (scaled ? 1u << 12 : 0) | base << 5 | t);
}
static void quad(jit_t *j, bool load, u32 t, u32 base, u32 off) { emit(j, (load ? 0x3dc00000u : 0x3d800000u) | off / 16u << 10 | base << 5 | t); }
static void pair(jit_t *j, u32 base_op, bool load, u32 a, u32 b, u32 base, i32 scaled) { emit(j, base_op | (load ? 1u << 22 : 0) | ((u32)scaled & 127u) << 15 | b << 10 | base << 5 | a); }
#define PAIR_W 0x29000000u
#define PAIR_X 0xa9000000u
#define PAIR_S 0x2d000000u
#define PAIR_D 0x6d000000u

static void literal(jit_t *j, bool fp, u32 t, u32 v)
{
    u32 i = j->nlit > 64 ? j->nlit - 64 : 0;
    while (i < j->nlit && j->lit[i] != v) i++;
    if (i == j->nlit) {
        if (!grow(j, (void **)&j->lit, &j->clit, i + 1, 4)) return;
        j->lit[j->nlit++] = v;
    }
    fixup(j, emit(j, (fp ? 0x1c000000u : 0x18000000u) | t), i, F_LIT);
}
static void call_c(jit_t *j, void *fn)
{
    u32 i = 0;
    while (i < j->nptr && j->ptr[i] != fn) i++;
    if (i == j->nptr) {
        if (!grow(j, (void **)&j->ptr, &j->cptr, i + 1, sizeof(void *))) return;
        j->ptr[j->nptr++] = fn;
    }
    fixup(j, emit(j, 0x58000000u | 16u), i, F_PTR);
    emit(j, 0xd63f0000u | 16u << 5);                /* blr x16 */
}
static void float_const(jit_t *j, u32 t, u32 v)
{
    const u32 e = v >> 25 & 63u;
    if (!v) RR(A_W2S, t, ZR);
    else if (!(v & 0x7ffffu) && (e == 31 || e == 32))       /* fmov s, #imm8 */
        emit(j, 0x1e201000u | ((v >> 24 & 128u) | (v >> 19 & 127u)) << 13 | t);
    else literal(j, true, t, v);
}

/* ---- what an instruction reads and writes --------------------------------------------- */
#define CLS_u INT
#define CLS_i INT
#define CLS_f FLT
static void reads(op_t *o, u32 slot, u8 cls)
{
    o->use[o->nuse] = (u16)slot;
    o->ucls[o->nuse++] = cls;
}
static u32 operand(const u64 *w, u32 i) { return (u32)(w[i >> 2] >> (16 * (i & 3u))) & 0xffffu; }

static void decode(const jit_t *j, u32 pc, op_t *o)
{
    const u64 *q = &j->p->ins[pc], w = *q;
    const u32 op = w & 255u, a = (u32)(w >> 16) & 0xffffu, b = (u32)(w >> 32) & 0xffffu, c = (u32)(w >> 48);
    const u32 goal = c | ((u32)w & 0xff00u) << 8;
    o->len = 1;
    o->target = ~0u;
    o->def = -1;
    o->dcls = ANY;
    o->falls = o->leaf = true;
    o->clobber = false;
    o->nuse = 0;
#define DEF(k) do { o->def = (i32)a; o->dcls = (k); } while (0)
    switch (op) {
#define X(n, t, e) case R_##n: reads(o, c, CLS_##t); __attribute__((fallthrough)); case R_##n##K: reads(o, b, CLS_##t); DEF(CLS_##t); break;
    TGL_BIN(X) TGL_DIV(X)
#undef X
#define X(n, t, e) case R_C##n: reads(o, c, CLS_##t); __attribute__((fallthrough)); case R_C##n##K: reads(o, b, CLS_##t); DEF(INT); break; \
                   case R_J##n: case R_J##n##P: reads(o, b, CLS_##t); __attribute__((fallthrough)); \
                   case R_J##n##K: case R_J##n##KP: reads(o, a, CLS_##t); o->target = goal; break;
    TGL_CMP(X)
#undef X
    case R_JZ: case R_JZ_: case R_JZP: case R_JZP_: case R_JNZ: case R_JNZ_: case R_JNZP: case R_JNZP_:
        reads(o, a, INT); o->target = goal; break;
    case R_NEG: case R_NOT: case R_LNOT: case R_BOOL: case R_SX8: case R_ZX8: case R_SX16: case R_ZX16: case R_ADDI:
        reads(o, b, INT); DEF(INT); break;
    case R_NEGF: case R_RSUBFK: case R_RDIVFK: reads(o, b, FLT); DEF(FLT); break;
    case R_I2F: case R_U2F: reads(o, b, INT); DEF(FLT); break;
    case R_F2I: case R_F2U: case R_BOOLF: reads(o, b, FLT); DEF(INT); break;
    case R_MOV: reads(o, b, ANY); DEF(ANY); break;
    case R_MOVI: DEF(ANY); break;
    case R_LEA: DEF(INT); break;
    case R_LD32: case R_LN32: reads(o, b, INT); DEF(ANY); break;
    case R_LDU8: case R_LDI8: case R_LDU16: case R_LDI16: case R_LNU8: case R_LNI8: case R_LNU16: case R_LNI16:
        reads(o, b, INT); DEF(INT); break;
    case R_LG32: DEF(ANY); break;
    case R_LGU8: case R_LGI8: case R_LGU16: case R_LGI16: DEF(INT); break;
    case R_ST32: case R_SN32: reads(o, b, INT); reads(o, a, ANY); break;
    case R_ST16: case R_ST8: case R_SN16: case R_SN8: reads(o, b, INT); reads(o, a, INT); break;
    case R_SG32: reads(o, a, ANY); break;
    case R_SG16: case R_SG8: reads(o, a, INT); break;
    case R_CHK: reads(o, a, INT); break;
    case R_IDX: reads(o, b, INT); reads(o, c, INT); DEF(INT); break;
    case R_ELEM: reads(o, b, INT); reads(o, c, INT); DEF(INT); o->len = 3; break;
    case R_ELEMK: case R_ELEMF: reads(o, c, INT); DEF(INT); o->len = 2; break;
    case R_LDEK: case R_LDEF: reads(o, c, INT); DEF(ANY); o->len = 2; break;
    case R_COPY: reads(o, a, INT); reads(o, b, INT); o->len = 2; o->clobber = (u32)q[1] >= 64; o->leaf = !o->clobber; break;
    case R_ZERO: reads(o, a, INT); o->clobber = (u32)(w >> 32) >= 64; o->leaf = !o->clobber; break;
    case R_INC: reads(o, b, INT); DEF(INT); o->len = 2; break;
    case R_INCF: reads(o, b, INT); DEF(FLT); o->len = 2; break;
    case R_JMP: case R_LOOP: o->target = goal; o->falls = false; break;
    case R_RET: reads(o, b, ANY); o->falls = false; break;
    case R_RETK: case R_RET0: o->falls = false; break;
    case R_CALL:
        for (u32 i = 0; i < c; i++) {
            const u32 x = operand(q + 1, i);
            if (!(x & 0x8000u) && !(i < 8 && !j->pcls[b][i])) reads(o, x, i < 8 ? j->pcls[b][i] : ANY);
        }
        if (j->p->funcs[b].value) DEF(j->rcls[b]);
        o->len = 1 + (c + 3u) / 4u;
        o->clobber = true;
        o->leaf = false;
        break;
    case R_NATIVE: case R_NATIVEF: {
        const tgl_native_t *t = &tgl_natives[b];
        const u32 skip = op == R_NATIVEF;
        for (u32 i = 0; i < c; i++) {
            const u32 x = operand(q + 1 + skip, i);
            if (!(x & 0x8000u)) reads(o, x, t->direct ? FLT : ANY);
        }
        if (t->sig[0] != 'v') DEF(t->sig[0] == 'f' ? FLT : INT);
        o->len = 1 + skip + (c + 3u) / 4u;
        o->clobber = !t->inlined;
        o->leaf = !o->clobber;
        break;
    }
    default: o->len = 0; break;
    }
#undef DEF
}

/* ---- webs and registers ------------------------------------------------------------------ */
#define BIT(set, i)  ((set)[(i) >> 6] >> ((i) & 63u) & 1u)
#define SET(set, i)  ((set)[(i) >> 6] |= 1ull << ((i) & 63u))
#define CLR(set, i)  ((set)[(i) >> 6] &= ~(1ull << ((i) & 63u)))

static u32 find_seg(const jit_t *j, u32 d, u32 pos)
{
    u32 lo = j->seg_at[d], hi = j->seg_at[d + 1];
    while (hi - lo > 1) {
        const u32 mid = (lo + hi) / 2;
        if (j->seg[mid].lo <= pos) lo = mid; else hi = mid;
    }
    return lo;
}
static u32 root(jit_t *j, u32 s)
{
    while (j->seg[s].web != s) s = j->seg[s].web = j->seg[j->seg[s].web].web;
    return s;
}
static u32 web_at(jit_t *j, u32 slot, u32 pos) { return root(j, find_seg(j, (u32)j->dense[slot], pos)); }

static void release(jit_t *j)
{
    cz_free(j->dense); cz_free(j->slot_of); cz_free(j->pcs); cz_free(j->at); cz_free(j->blk);
    cz_free(j->aimed); j->aimed = NULL;
    cz_free(j->blk_of); cz_free(j->in); cz_free(j->seg); cz_free(j->seg_at); cz_free(j->web);
    j->dense = NULL; j->slot_of = NULL; j->pcs = j->at = j->blk = j->blk_of = j->seg_at = NULL;
    j->in = NULL; j->seg = NULL; j->web = NULL;
}

/* Locals whose address appears in the code: the whole object stays in memory. */
static void pin(jit_t *j, u32 off)
{
    for (u32 s = j->f->span; s < j->f->span_end; s++) {
        const tgl_span_t *o = &j->p->spans[s];
        if (off < o->off || off > o->off + o->size) continue;       /* one past the end counts */
        for (u32 k = o->off / 4; k < (o->off + o->size + 3) / 4 && k < j->nslot; k++) j->dense[k] = -1;
    }
}

static void add_seg(jit_t *j, u32 *cap, u32 **slots, u32 *cap2, u32 d, u32 lo, u32 hi)
{
    if (!grow(j, (void **)&j->seg, cap, j->nseg + 1, sizeof(seg_t)) || !grow(j, (void **)slots, cap2, j->nseg + 1, 4)) return;
    (*slots)[j->nseg] = d;
    j->seg[j->nseg++] = (seg_t){ .lo = lo, .hi = hi };
}

static void color(jit_t *j, const u8 *depth, const u32 *calls);

static void analyse(jit_t *j, const tgl_func_t *f)
{
    op_t o;
    j->f = f;
    j->nslot = f->total / 4u;
    j->dense = need(j, j->nslot, sizeof(i32));
    j->slot_of = need(j, MAX_DENSE, 2);
    j->pcs = need(j, f->end - f->entry + 1, 4);
    j->at = need(j, f->end - f->entry + 1, 4);
    if (j->fail) return;

    /* instructions, the slots they name, block starts */
    j->nins = 0;
    j->leaf = true;
    for (u32 pc = f->entry; pc < f->end; pc += o.len) {
        decode(j, pc, &o);
        if (!o.len) { j->fail = true; return; }
        j->at[pc - f->entry] = j->nins;
        j->pcs[j->nins++] = pc;
        j->leaf &= o.leaf;
        for (u32 i = 0; i < o.nuse; i++) j->dense[o.use[i]] = 1;
        if (o.def >= 0) j->dense[o.def] = 1;
    }
    for (u32 i = 0; i < j->nins; i++) {
        const u64 *q = &j->p->ins[j->pcs[i]];
        const u32 op = *q & 255u;
        if (op == R_LEA) pin(j, (u32)(*q >> 32));
        if (op == R_ELEMF || op == R_LDEF) pin(j, (u32)q[1]);
    }
    j->ndense = 0;
    for (u32 s = 0; s < j->nslot; s++) {
        if (j->dense[s] == 1 && j->ndense < MAX_DENSE) { j->slot_of[j->ndense] = (u16)s; j->dense[s] = (i32)j->ndense++; }
        else j->dense[s] = -1;                      /* memory, or never named */
    }
    const u32 n = j->nins, words = j->words = (j->ndense + 63u) / 64u;
    u8 *lead = need(j, n + 1, 1);
    u8 *depth = need(j, n + 1, 1);
    u32 *calls = need(j, n + 1, 4);             /* clobbering instructions before i */
    u32 *far = need(j, n + 1, 4);               /* loop head -> its last jump back  */
    j->blk_of = need(j, n + 1, 4);
    j->aimed = need(j, n + 1, 1);
    if (j->fail) goto out;
    lead[0] = 1;
    for (u32 i = 0; i < n; i++) {
        decode(j, j->pcs[i], &o);
        calls[i + 1] = calls[i] + o.clobber;
        if (o.target != ~0u) {
            const u32 t = j->at[o.target - f->entry];
            lead[t] = j->aimed[t] = 1;
            if (t <= i) far[t] = i + 1;
        }
        if (o.target != ~0u || !o.falls) lead[i + 1] = 1;
    }
    for (u32 i = 0; i < n; i++)
        for (u32 k = i; k < far[i]; k++) if (depth[k] < 6) depth[k]++;
    j->nblk = 0;
    for (u32 i = 0; i < n; i++) { j->nblk += lead[i]; j->blk_of[i] = j->nblk - 1; }
    j->blk = need(j, j->nblk + 1, 4);
    if (!j->fail && (u64)j->nblk * words > 1u << 19) j->fail = true;       /* 4 MB of sets */
    j->in = need(j, (size_t)j->nblk * words, 8);
    u64 *live = need(j, words, 8);
    if (j->fail) { cz_free(live); goto out; }
    for (u32 i = 0, b = 0; i < n; i++) if (lead[i]) j->blk[b++] = i;
    j->blk[j->nblk] = n;

    /* liveness, backwards until nothing changes; then once more for the segments */
    u32 cseg = 0, cslot = 0, *sslot = NULL, *open = need(j, j->ndense, 4);
    for (bool again = true, last = false; !j->fail; last = !again) {
        bool changed = false;
        for (u32 b = j->nblk; b-- && !j->fail;) {
            const u32 end = j->blk[b + 1] - 1;
            decode(j, j->pcs[end], &o);
            memset(live, 0, words * 8u);
            if (o.falls && b + 1 < j->nblk) memcpy(live, &j->in[(size_t)(b + 1) * words], words * 8u);
            if (o.target != ~0u) {
                const u64 *t = &j->in[(size_t)j->blk_of[j->at[o.target - f->entry]] * words];
                for (u32 k = 0; k < words; k++) live[k] |= t[k];
            }
            if (last) for (u32 d = 0; d < j->ndense; d++) if (BIT(live, d)) open[d] = 2 * end + 1;
            for (u32 i = end + 1; i-- > j->blk[b];) {
                decode(j, j->pcs[i], &o);
                if (o.def >= 0 && j->dense[o.def] >= 0) {
                    const u32 d = (u32)j->dense[o.def];
                    if (last) add_seg(j, &cseg, &sslot, &cslot, d, 2 * i + 1, BIT(live, d) ? open[d] : 2 * i + 1);
                    CLR(live, d);
                }
                for (u32 k = 0; k < o.nuse; k++) {
                    const i32 d = j->dense[o.use[k]];
                    if (d < 0 || BIT(live, (u32)d)) continue;
                    SET(live, (u32)d);
                    open[d] = 2 * i;
                }
            }
            if (last) for (u32 d = 0; d < j->ndense; d++) if (BIT(live, d)) add_seg(j, &cseg, &sslot, &cslot, d, 2 * j->blk[b], open[d]);
            u64 *in = &j->in[(size_t)b * words];
            if (words && memcmp(in, live, words * 8u)) { memcpy(in, live, words * 8u); changed = true; }
        }
        if (last) break;
        again = changed;
    }
    /* sort by slot; they were made in descending order */
    j->seg_at = need(j, j->ndense + 2, 4);
    seg_t *sorted = need(j, j->nseg, sizeof(seg_t));
    if (!j->fail) {
        for (u32 s = 0; s < j->nseg; s++) j->seg_at[sslot[s] + 1]++;
        for (u32 d = 0; d < j->ndense; d++) j->seg_at[d + 1] += j->seg_at[d];
        for (u32 d = 0; d < j->ndense; d++) open[d] = j->seg_at[d + 1];
        for (u32 s = 0; s < j->nseg; s++) sorted[--open[sslot[s]]] = j->seg[s];
        for (u32 s = 0; s < j->nseg; s++) sorted[s].web = s;
        cz_free(j->seg);
        j->seg = sorted;
        sorted = NULL;
        /* a value that flows along an edge keeps its place */
        for (u32 b = 0; b < j->nblk; b++) {
            const u32 end = j->blk[b + 1] - 1;
            decode(j, j->pcs[end], &o);
            for (int way = 0; way < 2; way++) {
                if (way ? o.target == ~0u : !o.falls || b + 1 >= j->nblk) continue;
                const u32 to = way ? j->blk_of[j->at[o.target - f->entry]] : b + 1;
                const u64 *in = &j->in[(size_t)to * words];
                for (u32 d = 0; d < j->ndense; d++) {
                    if (!BIT(in, d)) continue;
                    const u32 x = root(j, find_seg(j, d, 2 * end + 1)), y = root(j, find_seg(j, d, 2 * j->blk[to]));
                    j->seg[CZ_MAX(x, y)].web = CZ_MIN(x, y);
                }
            }
        }
        color(j, depth, calls);
    }
    cz_free(sorted);
    cz_free(sslot);
    cz_free(open);
    cz_free(live);
out:
    cz_free(lead);
    cz_free(depth);
    cz_free(calls);
    cz_free(far);
}

static void color(jit_t *j, const u8 *depth, const u32 *calls)
{
    op_t o;
    j->web = need(j, j->nseg, sizeof(web_t));
    u32 *order = need(j, j->nseg, 4);
    const u32 words = (2 * j->nins + 63u) / 64u;
    u64 *busy = need(j, (size_t)REGS * words, 8);
    if (j->fail) goto out;
    for (u32 s = 0; s < j->nseg; s++) j->web[s] = (web_t){ .hint = ~0u, .first = ~0u, .reg = NOWHERE };
    u32 count = 0;
    for (u32 s = 0; s < j->nseg; s++) {
        seg_t *g = &j->seg[s];
        const u32 r = root(j, s);
        web_t *w = &j->web[r];
        if (w->first == ~0u) order[count++] = r;
        g->next = w->first;
        w->first = s;
        w->len += g->hi - g->lo + 1;
        const u32 from = (g->lo + 1) / 2, to = (g->hi + 1) / 2;     /* 2p >= lo, 2p + 1 <= hi */
        if (to > from && calls[to] > calls[from]) w->cross = true;
    }
    for (u32 i = 0; i < j->nins; i++) {
        decode(j, j->pcs[i], &o);
        const u32 heavy = 1u << (3 * depth[i]);
        u32 moved = ~0u;
        for (u32 k = 0; k < o.nuse; k++) {
            if (j->dense[o.use[k]] < 0) continue;
            const u32 r = moved = web_at(j, o.use[k], 2 * i);
            j->web[r].weight += heavy;
            j->web[r].votes[o.ucls[k]] += heavy;
        }
        if (o.def >= 0 && j->dense[o.def] >= 0) {
            const u32 r = web_at(j, (u32)o.def, 2 * i + 1);
            j->web[r].weight += heavy;
            j->web[r].votes[o.dcls] += heavy;
            if ((j->p->ins[j->pcs[i]] & 255u) == R_MOV && moved != ~0u && moved != r) {
                j->web[r].hint = moved;
                j->web[moved].hint = r;
            }
        }
    }
    for (u32 k = 0; k < count; k++) {
        web_t *w = &j->web[order[k]];
        w->cls = w->votes[FLT] > w->votes[INT] ? FLT : w->votes[INT] ? INT : ANY;
    }
    for (int round = 0; round < 3; round++)         /* only copied: as the other side */
        for (u32 k = 0; k < count; k++) {
            web_t *w = &j->web[order[k]];
            if (!w->cls && w->hint != ~0u) w->cls = j->web[w->hint].cls;
        }
    /* most used per instruction first (a heap sort would do; shell sort is enough) */
#define BEFORE(a, b) ((u64)j->web[a].weight * j->web[b].len > (u64)j->web[b].weight * j->web[a].len)
    for (u32 gap = count / 2; gap; gap /= 2)
        for (u32 i = gap; i < count; i++) {
            const u32 x = order[i];
            u32 k = i;
            for (; k >= gap && BEFORE(x, order[k - gap]); k -= gap) order[k] = order[k - gap];
            order[k] = x;
        }
#undef BEFORE
    for (u32 k = 0; k < count; k++) {
        web_t *w = &j->web[order[k]];
        const u32 lo = w->cls == FLT ? (w->cross ? INTS + 16 : INTS) : w->cross ? 7 : 0, hi = w->cls == FLT ? REGS : INTS;
        const u32 want = w->hint != ~0u ? j->web[w->hint].reg : NOWHERE;
        for (u32 t = 0; t <= hi - lo && w->reg == NOWHERE; t++) {
            const u32 r = t ? lo + t - 1 : want;
            if (r == NOWHERE || r < lo || r >= hi) continue;
            const u64 *set = &busy[(size_t)r * words];
            bool clear = true;
            for (u32 s = w->first; s != ~0u && clear; s = j->seg[s].next) {
                const u32 a = j->seg[s].lo, b = j->seg[s].hi;
                for (u32 q = a >> 6; q <= b >> 6 && clear; q++) {
                    u64 m = ~0ull;
                    if (q == a >> 6) m &= ~0ull << (a & 63u);
                    if (q == b >> 6) m &= ~0ull >> (63u - (b & 63u));
                    clear = !(set[q] & m);
                }
            }
            if (clear) w->reg = (u8)r;
        }
        if (w->reg == NOWHERE) continue;
        u64 *set = &busy[(size_t)w->reg * words];
        for (u32 s = w->first; s != ~0u; s = j->seg[s].next)
            for (u32 b = j->seg[s].lo; b <= j->seg[s].hi; b++) SET(set, b);
    }
out:
    cz_free(order);
    cz_free(busy);
}

/* ---- places of values ------------------------------------------------------------------------ */
/* A machine register of the allocator's numbering: FLT ones have bit 5 set. */
#define FP 32u
static u32 machine(u32 r) { return r < 7 ? 9 + r : r < INTS ? 24 + r - 7 : FP | (r < INTS + 16 ? 16 + r - INTS : 8 + r - INTS - 16); }
#define MEM 0xffu

static u32 place_at(jit_t *j, u32 slot, u32 pos)
{
    if (j->dense[slot] < 0) return MEM;
    const u8 r = j->web[web_at(j, slot, pos)].reg;
    return r == NOWHERE ? MEM : machine(r);
}
#define SRC(slot) place_at(j, (slot), 2 * j->i)
#define DST(slot) place_at(j, (slot), 2 * j->i + 1)

/* a machine register, FP bit included, <- a place */
static void load(jit_t *j, u32 to, u32 from, u32 slot)
{
    if (from == MEM) mem_imm(j, 2, to & FP, LOAD, to & 31u, XFP, slot * 4u);
    else if (to & FP) { if (from & FP) mov_s(j, to & 31u, from & 31u); else RR(A_W2S, to & 31u, from); }
    else if (from & FP) RR(A_S2W, to, from & 31u);
    else mov_w(j, to, from);
}
static void store(jit_t *j, u32 to, u32 slot, u32 from)
{
    if (to == MEM) mem_imm(j, 2, from & FP, STORE, from & 31u, XFP, slot * 4u);
    else load(j, to, from, 0);
}
/* The value of a slot in a w (or s) register: its own, or the scratch one. */
static u32 geti(jit_t *j, u32 slot, u32 scratch)
{
    const u32 at = SRC(slot);
    if (at != MEM && !(at & FP)) return at;
    load(j, scratch, at, slot);
    return scratch;
}
static u32 getf(jit_t *j, u32 slot, u32 scratch)
{
    const u32 at = SRC(slot);
    if (at != MEM && (at & FP)) return at & 31u;
    load(j, scratch | FP, at, slot);
    return scratch;
}
static u32 k_int(jit_t *j, u32 v, u32 scratch) { if (!v) return ZR; mov_imm(j, scratch, v); return scratch; }
static u32 k_flt(jit_t *j, u32 v, u32 scratch) { float_const(j, scratch, v); return scratch; }
static u32 outi(jit_t *j, u32 slot, u32 scratch) { const u32 at = DST(slot); return at != MEM && !(at & FP) ? at : scratch; }
static u32 outf(jit_t *j, u32 slot, u32 scratch) { const u32 at = DST(slot); return at != MEM && (at & FP) ? at & 31u : scratch; }
static void doni(jit_t *j, u32 slot, u32 reg) { store(j, DST(slot), slot, reg); }
static void donf(jit_t *j, u32 slot, u32 reg) { store(j, DST(slot), slot, reg | FP); }

/* An operand word of a call: a slot, or a constant. */
static void operand_to(jit_t *j, u32 to, u32 x)
{
    if (!(x & 0x8000u)) { load(j, to, SRC(x), x); return; }
    const u32 v = j->p->k[x & 0x7fffu].u;
    if (to & FP) float_const(j, to & 31u, v); else mov_imm(j, to, v);
}

/* ---- pieces -------------------------------------------------------------------------------------- */
/* d = base + index * scale; base in a register, or a constant (reg ZR) */
static void scaled(jit_t *j, u32 d, u32 base, u32 index, u32 scale)
{
    if (scale && !(scale & (scale - 1))) emit(j, A_ADD | index << 16 | (u32)__builtin_ctz(scale) << 10 | base << 5 | d);
    else {
        mov_imm(j, 17, scale);
        emit(j, 0x1b000000u | 17u << 16 | base << 10 | index << 5 | d);         /* madd */
    }
}
/* Has this been checked since the slot was written?  If not, it is from now on. */
static bool known(jit_t *j, u32 slot, bool index, i32 off, u32 n)
{
    for (u32 i = 0; i < CZ_MIN(j->nknown, CZ_ARRAY_SIZE(j->known)); i++) {
        const known_t *k = &j->known[i];
        if (k->slot == (i32)slot && k->index == index && k->off == off && (index ? k->n <= n : k->n >= n)) return true;
    }
    if (j->dense[slot] >= 0) j->known[j->nknown++ % CZ_ARRAY_SIZE(j->known)] = (known_t){ (i32)slot, index, off, n };
    return false;
}
static void forget(jit_t *j, i32 slot)
{
    for (u32 i = 0; i < CZ_ARRAY_SIZE(j->known); i++) if (j->known[i].slot == slot) j->known[i].slot = -1;
    if (j->product == slot) j->product = -1;
}
/* w7 = slot * stride; the slot's value is in register x */
static void multiple(jit_t *j, u32 slot, u32 x, u32 stride)
{
    if (j->product == (i32)slot && j->stride == stride) return;
    scaled(j, 7, ZR, x, stride);
    j->product = j->dense[slot] >= 0 ? (i32)slot : -1;
    j->stride = stride;
}
static void check(jit_t *j, u32 addr, u32 bytes)
{
    const u32 room = j->vm->size - TGL_NULL;
    emit(j, 0x51000000u | TGL_NULL << 10 | addr << 5 | 16u);        /* w16 = addr - TGL_NULL */
    if (bytes <= 4) cmp_imm(j, 16, room);           /* the memory has spare bytes at its end */
    else cmp_imm(j, 16, room - bytes + 1);
    to_stub(j, branch(j, HS), TRAP_ADDR, addr, bytes);
}
static void range(jit_t *j, u32 index, u32 count)
{
    cmp_imm(j, index, count);
    to_stub(j, branch(j, HS), TRAP_INDEX, index, count);
}
static void fuel(jit_t *j)
{
    emit(j, 0x71000400u | WFUEL << 5 | WFUEL);                      /* subs w22, w22, #1 */
    const u32 at = branch(j, LE);
    j->product = -1;                                /* poll() does not keep w7 */
    to_stub(j, at, 0, 0, 0);
    if (j->fail) return;
    j->stub[j->nstub - 1].poll = true;
    j->stub[j->nstub - 1].back = j->n;
}
static void goto_pc(jit_t *j, u32 at, u32 pc) { fixup(j, at, pc, F_PC); }

/* zero the bytes [off, off + n) of the frame or of the address in x16 */
static void clear_words(jit_t *j, u32 base, u32 off, u32 bytes)
{
    if (bytes > 128) {
        add_imm(j, true, 16, base, (i32)off);
        mov_imm(j, 17, bytes / 16);
        const u32 top = emit(j, 0xa8810000u | ZR << 10 | 16u << 5 | ZR);        /* stp xzr, xzr, [x16], #16 */
        emit(j, 0x71000400u | 17u << 5 | 17u);
        aim(j, branch(j, NE), top);
        bytes &= 15u;
        base = 16;
        off = 0;
    } else if (off > 120) {
        add_imm(j, true, 16, base, (i32)off);
        base = 16;
        off = 0;
    }
    /* the frame starts at a multiple of 4: only words are aligned, which is fine for normal memory */
    for (; bytes >= 8; bytes -= 8, off += 8) pair(j, PAIR_W, false, ZR, ZR, base, (i32)(off / 4));
    if (bytes >= 4) { mem_imm(j, 2, false, STORE, ZR, base, off); bytes -= 4; off += 4; }
    if (bytes >= 2) { mem_imm(j, 1, false, STORE, ZR, base, off); bytes -= 2; off += 2; }
    if (bytes) mem_imm(j, 0, false, STORE, ZR, base, off);
}
static void copy_part(jit_t *j, bool load, u32 base, u32 bytes)
{
    u32 off = 0, t = 0;
    for (; bytes >= 16; bytes -= 16, off += 16) quad(j, load, t++, base, off);
    for (int size = 3; size >= 0; size--)
        if (bytes >> size & 1u) { mem_imm(j, (u32)size, true, load ? LOAD : STORE, t++, base, off); off += 1u << size; }
}

static void saves(jit_t *j, bool load)
{
    for (u32 r = 0; r < 5; r++) {                   /* w24.. at 8.. */
        if (!(j->used >> (7 + r) & 1u)) continue;
        if (r < 4 && j->used >> (8 + r) & 1u) { pair(j, PAIR_W, load, 24 + r, 25 + r, XSAVE, (i32)(2 + r)); r++; }
        else mem_imm(j, 2, false, load ? LOAD : STORE, 24 + r, XSAVE, 8 + 4 * r);
    }
    for (u32 r = 0; r < 8; r++) {                   /* s8.. at 32.. */
        const u32 bit = r;
        if (!(j->used >> (16 + bit) & 1u)) continue;
        if (r < 7 && j->used >> (17 + bit) & 1u) { pair(j, PAIR_S, load, 8 + r, 9 + r, XSAVE, (i32)(8 + r)); r++; }
        else mem_imm(j, 2, true, load ? LOAD : STORE, 8 + r, XSAVE, 32 + 4 * r);
    }
}
static void leave(jit_t *j)
{
    if (!j->leaf) {
        add_imm(j, true, XSAVE, XSAVE, -(i32)SAVE);
        mem_imm(j, 3, false, LOAD, 30, XSAVE, 0);
    }
    saves(j, true);
    emit(j, 0xd65f03c0u);
}

static void enter(jit_t *j, u32 fi)
{
    const tgl_func_t *f = j->f;
    j->used = 0;                                    /* bits 7-11: w24-w28, 16-23: s8-s15 */
    for (u32 s = 0; s < j->nseg; s++) {
        const u8 r = j->web[root(j, s)].reg;
        if (r >= 7 && r < INTS) j->used |= 1u << r;
        if (r >= INTS + 16 && r != NOWHERE) j->used |= 1u << (r - INTS);
    }
    saves(j, false);
    if (!j->leaf) {
        mem_imm(j, 3, false, STORE, 30, XSAVE, 0);
        add_imm(j, true, XSAVE, XSAVE, SAVE);
    }
    j->i = 0;
    for (u32 s = 0; s < f->params; s++) {
        const bool mem = j->dense[s] < 0;
        if (s < 8 ? !j->pcls[fi][s] : mem) continue;
        if (!mem && !BIT(j->in, (u32)j->dense[s])) continue;
        const u32 to = SRC(s);
        if (s < 8) store(j, to, s, j->pcls[fi][s] == FLT ? s | FP : s);
        else if (to != MEM) load(j, to, MEM, s);
    }
    /* the other locals start at zero */
    const u32 end = f->frame / 4;
    for (u32 s = f->params; s < end; s++) {
        if (j->dense[s] >= 0) {
            if (!BIT(j->in, (u32)j->dense[s])) continue;
            store(j, SRC(s), s, ZR);
            continue;
        }
        u32 e = s;
        while (e < end && j->dense[e] < 0) e++;
        clear_words(j, XFP, s * 4, (e - s) * 4);
        s = e - 1;
    }
}

/* ---- one instruction -------------------------------------------------------------------------------- */
static void bin(jit_t *j, u32 op, u32 a, u32 b, u32 c)
{
    const bool k = op & 1u;                         /* c is a constant */
    const u32 kv = k ? j->p->k[c].u : 0;
    op &= ~1u;
    if (op == R_ADDF || op == R_SUBF || op == R_MULF || op == R_DIVF) {
        const u32 x = getf(j, b, 0), e = kv >> 23 & 255u;
        u32 v = kv, base = op == R_ADDF ? A_FADD : op == R_SUBF ? A_FSUB : op == R_MULF ? A_FMUL : A_FDIV;
        if (k && op == R_DIVF && !(v & 0x7fffffu) && e > 1 && e < 253) {        /* a power of two */
            v = (v & 0x80000000u) | (254 - e) << 23;
            base = A_FMUL;
        }
        const u32 y = k ? k_flt(j, v, 1) : getf(j, c, 1), d = outf(j, a, 0);
        RRR(base, d, x, y);
        donf(j, a, d);
        return;
    }
    const u32 x = geti(j, b, 0), d = outi(j, a, 0);
    if (k) switch (op) {
    case R_ADD: add_imm(j, false, d, x, (i32)kv); goto done;
    case R_SUB: add_imm(j, false, d, x, (i32)(0u - kv)); goto done;
    case R_SHL: { const u32 s = kv & 31u; bitfield(j, false, d, x, (32 - s) & 31u, 31 - s); goto done; }
    case R_SHR: bitfield(j, false, d, x, kv & 31u, 31); goto done;
    case R_SAR: bitfield(j, true, d, x, kv & 31u, 31); goto done;
    case R_AND: if (kv && !(kv & (kv + 1)) && kv != ~0u) { bitfield(j, false, d, x, 0, 31 - (u32)__builtin_clz(kv)); goto done; } break;
    case R_MUL: if (kv && !(kv & (kv - 1))) { const u32 s = (u32)__builtin_ctz(kv); bitfield(j, false, d, x, (32 - s) & 31u, 31 - s); goto done; } break;
    default: break;
    }
    const u32 y = k ? k_int(j, kv, 1) : geti(j, c, 1);
    switch (op) {
    case R_ADD: RRR(A_ADD, d, x, y); break;
    case R_SUB: RRR(A_SUB, d, x, y); break;
    case R_MUL: RRR(A_MUL, d, x, y); break;
    case R_AND: RRR(A_AND, d, x, y); break;
    case R_OR:  RRR(A_ORR, d, x, y); break;
    case R_XOR: RRR(A_EOR, d, x, y); break;
    case R_SHL: RRR(A_LSLV, d, x, y); break;
    case R_SHR: RRR(A_LSRV, d, x, y); break;
    case R_SAR: RRR(A_ASRV, d, x, y); break;
    default:                                        /* AArch64 divides INT_MIN / -1 as the VM does */
        if (!kv) to_stub(j, emit(j, 0x34000000u | y), TRAP_DIV, 0, 0);          /* cbz */
        if (op == R_DIVI || op == R_DIVU) RRR(op == R_DIVI ? A_SDIV : A_UDIV, d, x, y);
        else {
            RRR(op == R_MODI ? A_SDIV : A_UDIV, 2, x, y);
            emit(j, 0x1b008000u | y << 16 | x << 10 | 2u << 5 | d);             /* msub */
        }
        break;
    }
done:
    doni(j, a, d);
}

/* Compares; the condition that means "true". */
static u32 compare(jit_t *j, u32 which, u32 x_slot, bool k, u32 y)
{
#define X(n, t, e) W_##n,
    enum { TGL_CMP(X) };
#undef X
    static const u8 cond[] = { [W_EQ] = EQ, [W_NE] = NE, [W_LT] = LT, [W_GE] = GE, [W_LE] = LE, [W_GT] = GT, [W_LTU] = LO, [W_GEU] = HS,
        [W_LEU] = LS, [W_GTU] = HI, [W_EQF] = EQ, [W_NEF] = NE, [W_LTF] = MI, [W_NLTF] = PL, [W_LEF] = LS, [W_NLEF] = HI,
        [W_GTF] = GT, [W_NGTF] = LE, [W_GEF] = GE, [W_NGEF] = LT };
    const u32 v = k ? j->p->k[y].u : 0;
    if (which >= W_EQF) {
        const u32 x = getf(j, x_slot, 0);
        if (k && !(v << 1)) RR(A_FCMP0, 0, x);
        else { const u32 b = k ? k_flt(j, v, 1) : getf(j, y, 1); RRR(A_FCMP, 0, x, b); }
    } else {
        const u32 x = geti(j, x_slot, 0);
        if (k) cmp_imm(j, x, v); else RRR(A_SUBS, ZR, x, geti(j, y, 1));
    }
    return cond[which];
}

static void native(jit_t *j, u64 w, const u64 *more, u32 floats)
{
    const u32 a = (u32)(w >> 16) & 0xffffu, n = (u32)(w >> 48);
    const tgl_native_t *t = &tgl_natives[(u32)(w >> 32) & 0xffffu];
    const bool gives = t->sig[0] != 'v';
    if (t->inlined) {
        static const u32 op[] = { 0, A_FSQRT, A_FABS, A_FLOOR, A_CEIL };
        const u32 x = operand(more, 0), d = outf(j, a, 0);
        const u32 s = x & 0x8000u ? k_flt(j, j->p->k[x & 0x7fffu].u, 0) : getf(j, x, 0);
        RR(op[t->inlined], d, s);
        donf(j, a, d);
        return;
    }
    if (t->direct) for (u32 i = 0; i < n; i++) operand_to(j, FP | i, operand(more, i));
    else {
        for (u32 i = 0; i < n; i++) {
            const u32 x = operand(more, i);
            u32 from = 0;
            if (x & 0x8000u) from = k_int(j, j->p->k[x & 0x7fffu].u, 0);
            else if ((from = SRC(x)) == MEM) load(j, from = 0, MEM, x);
            mem_imm(j, 2, from & FP, STORE, from & 31u, ZR, SP_ARGS + 4 * i);
        }
        add_imm(j, true, 1, ZR, SP_ARGS);
        add_imm(j, true, 2, ZR, SP_RET);
        mov_imm(j, 3, n);
        mov_imm(j, 4, floats);
        if (gives) mem_imm(j, 2, false, STORE, ZR, ZR, SP_RET);
    }
    if (!(t->direct && gives)) mov_x(j, 0, XVM);
    call_c(j, t->direct ? t->direct : (void *)t->fn);
    if (t->direct && gives) { donf(j, a, 0); return; }
    mem_imm(j, 0, false, LOAD, 8, XVM, offsetof(tgl_vm_t, trapped));
    to_stub(j, emit(j, 0x35000000u | 8u), TRAP_NATIVE, 0, 0);       /* cbnz */
    if (!gives) return;
    const u32 to = DST(a), reg = to == MEM ? 0 : to;
    mem_imm(j, 2, reg & FP, LOAD, reg & 31u, ZR, SP_RET);
    if (to == MEM) store(j, MEM, a, reg);
}

static void call(jit_t *j, u32 fi, u32 a, u32 n, const u64 *more)
{
    const tgl_func_t *g = &j->p->funcs[fi];
    const u32 total = j->f->total;
    fuel(j);
    if (j->deep[fi]) {
        mem_imm(j, 3, false, LOAD, 17, XVM, offsetof(tgl_vm_t, save_end));
        emit(j, 0xeb00001fu | 17u << 16 | XSAVE << 5);                          /* cmp x23, x17 */
        to_stub(j, branch(j, HS), TRAP_DEPTH, 0, 0);
        RRR(A_SUBX, 16, XFP, XMEM);
        add_imm(j, true, 16, 16, (i32)(total + g->total));
        cmp_imm(j, 16, j->vm->size);
        to_stub(j, branch(j, HI), TRAP_STACK, 0, 0);
    }
    for (u32 i = 0; i < n; i++) {
        const u32 x = operand(more, i);
        if (i >= 8) {
            operand_to(j, 8, x);
            mem_imm(j, 2, false, STORE, 8, XFP, total + 4 * i);
        } else if (j->pcls[fi][i]) operand_to(j, j->pcls[fi][i] == FLT ? FP | i : i, x);
    }
    add_imm(j, true, XFP, XFP, (i32)total);
    fixup(j, emit(j, 0x94000000u), fi, F_FUNC);
    add_imm(j, true, XFP, XFP, -(i32)total);
    if (g->value) store(j, DST(a), a, j->rcls[fi] == FLT ? FP : 0);
}

static void one(jit_t *j, u32 fi)
{
    const u64 *q = &j->p->ins[j->pcs[j->i]], w = *q;
    const u32 op = w & 255u, a = (u32)(w >> 16) & 0xffffu, b = (u32)(w >> 32) & 0xffffu, c = (u32)(w >> 48);
    const u32 imm = (u32)(w >> 32), goal = c | ((u32)w & 0xff00u) << 8;
    const i32 off = (i16)c;
    if (op < R_CEQ) { bin(j, op, a, b, c); return; }
    if (op < R_JEQ) {
        const u32 cond = compare(j, (op - R_CEQ) / 2, b, op & 1u, c), d = outi(j, a, 0);
        emit(j, 0x1a9f07e0u | (cond ^ 1u) << 12 | d);                           /* cset */
        doni(j, a, d);
        return;
    }
    if (op < R_JZ) {
        const u32 which = (op - R_JEQ) / 4, form = (op - R_JEQ) & 3u;
        if (form >= 2) fuel(j);                     /* also when the loop ends: only a poll */
        goto_pc(j, branch(j, compare(j, which, a, form & 1u, b)), goal);
        return;
    }
    switch (op) {
    case R_JZP: case R_JZP_: case R_JNZP: case R_JNZP_: fuel(j); __attribute__((fallthrough));
    case R_JZ: case R_JZ_: case R_JNZ: case R_JNZ_:
        goto_pc(j, emit(j, (op >= R_JNZ ? 0x35000000u : 0x34000000u) | geti(j, a, 0)), goal);
        return;
    case R_LOOP: fuel(j); __attribute__((fallthrough));
    case R_JMP: goto_pc(j, emit(j, 0x14000000u), goal); return;
    case R_NEG: case R_NOT: case R_LNOT: case R_BOOL: case R_SX8: case R_ZX8: case R_SX16: case R_ZX16: case R_ADDI: {
        const u32 x = geti(j, b, 0), d = outi(j, a, 0);
        switch (op) {
        case R_NEG:  RRR(A_SUB, d, ZR, x); break;
        case R_NOT:  RRR(A_ORN, d, ZR, x); break;
        case R_LNOT: case R_BOOL: cmp_imm(j, x, 0); emit(j, 0x1a9f07e0u | (op == R_LNOT ? NE : EQ) << 12 | d); break;
        case R_SX8:  bitfield(j, true, d, x, 0, 7); break;
        case R_ZX8:  bitfield(j, false, d, x, 0, 7); break;
        case R_SX16: bitfield(j, true, d, x, 0, 15); break;
        case R_ZX16: bitfield(j, false, d, x, 0, 15); break;
        default:     add_imm(j, false, d, x, off); break;
        }
        doni(j, a, d);
        return;
    }
    case R_NEGF: { const u32 x = getf(j, b, 0), d = outf(j, a, 0); RR(A_FNEG, d, x); donf(j, a, d); return; }
    case R_RSUBFK: case R_RDIVFK: {
        const u32 x = getf(j, b, 0), y = k_flt(j, j->p->k[c].u, 1), d = outf(j, a, 0);
        RRR(op == R_RSUBFK ? A_FSUB : A_FDIV, d, y, x);
        donf(j, a, d);
        return;
    }
    case R_I2F: case R_U2F: { const u32 x = geti(j, b, 0), d = outf(j, a, 0); RR(op == R_I2F ? A_SCVTF : A_UCVTF, d, x); donf(j, a, d); return; }
    case R_F2I: case R_F2U: { const u32 x = getf(j, b, 0), d = outi(j, a, 0); RR(op == R_F2I ? A_FCVTZS : A_FCVTZU, d, x); doni(j, a, d); return; }
    case R_BOOLF: { const u32 x = getf(j, b, 0), d = outi(j, a, 0); RR(A_FCMP0, 0, x); emit(j, 0x1a9f07e0u | EQ << 12 | d); doni(j, a, d); return; }
    case R_MOV: {
        const u32 from = SRC(b), to = DST(a);
        if (to != MEM) load(j, to, from, b);
        else if (from != MEM) store(j, MEM, a, from);
        else if (a != b) { load(j, 0, MEM, b); store(j, MEM, a, 0); }
        return;
    }
    case R_MOVI: {
        const u32 to = DST(a);
        if (to != MEM && (to & FP)) float_const(j, to & 31u, imm);
        else if (to != MEM) mov_imm(j, to, imm);
        else store(j, MEM, a, k_int(j, imm, 0));
        return;
    }
    case R_LEA: { const u32 d = outi(j, a, 0); RRR(A_SUBX, 16, XFP, XMEM); add_imm(j, false, d, 16, (i32)imm); doni(j, a, d); return; }
    case R_CHK: if (!known(j, a, true, 0, imm)) range(j, geti(j, a, 0), imm); return;
    case R_IDX: {
        const u32 x = geti(j, b, 0), i = geti(j, c, 1), d = outi(j, a, 0);
        scaled(j, d, x, i, (u32)w >> 8 & 255u);
        doni(j, a, d);
        return;
    }
    case R_ELEM: case R_ELEMK: case R_ELEMF: {
        const u32 i = geti(j, c, 1), add = (u32)q[1], d = outi(j, a, 0);
        if (!known(j, c, true, 0, (u32)(q[1] >> 32))) range(j, i, (u32)(q[1] >> 32));
        if (op == R_ELEM) { scaled(j, 16, geti(j, b, 2), i, (u32)q[2]); add_imm(j, false, d, 16, (i32)add); }
        else if (op == R_ELEMK) { scaled(j, 16, ZR, i, b); add_imm(j, false, d, 16, (i32)add); }
        else { RRR(A_SUBX, 16, XFP, XMEM); scaled(j, 16, 16, i, b); add_imm(j, false, d, 16, (i32)add); }
        doni(j, a, d);
        return;
    }
    case R_LDEK: case R_LDEF: {
        const u32 i = geti(j, c, 1), to = DST(a), reg = to == MEM ? 0 : to;
        if (!known(j, c, true, 0, (u32)(q[1] >> 32))) range(j, i, (u32)(q[1] >> 32));
        u32 index = i;
        if (b != 4) { multiple(j, c, i, b); index = 7; }
        add_imm(j, true, 16, op == R_LDEK ? XMEM : XFP, (i32)(u32)q[1]);
        mem_reg(j, 2, reg & FP, LOAD, reg & 31u, 16, index, b == 4);
        if (to == MEM) store(j, MEM, a, reg);
        return;
    }
    case R_COPY: {
        const u32 n = (u32)q[1], s = geti(j, b, 1), d = geti(j, a, 2);
        check(j, s, n);
        check(j, d, n);
        /* x1 = source, x0 = destination */
        emit(j, 0x8b204000u | s << 16 | XMEM << 5 | 1u);                        /* add x1, x19, ws, uxtw */
        emit(j, 0x8b204000u | d << 16 | XMEM << 5 | 0u);
        if (n < 64) { copy_part(j, true, 1, n); copy_part(j, false, 0, n); }
        else { mov_imm(j, 2, n); call_c(j, (void *)memmove); }
        return;
    }
    case R_ZERO: {
        const u32 d = geti(j, a, 0);
        check(j, d, imm);
        emit(j, 0x8b204000u | d << 16 | XMEM << 5 | 0u);
        if (imm < 64) clear_words(j, 0, 0, imm);
        else { mov_imm(j, 1, 0); mov_imm(j, 2, imm); call_c(j, (void *)memset); }
        return;
    }
    case R_INC: {
        const u32 kind = (u32)w >> 8 & 15u, size = kind <= 3 ? 0 : kind <= 5 ? 1 : 2, p = geti(j, b, 0);
        check(j, p, 1u << size);
        mem_reg(j, size, false, kind == 2 || kind == 4 ? LOADS : LOAD, 1, XMEM, p, false);
        add_imm(j, false, 2, 1, (i32)(u32)q[1]);
        if (kind >= 2 && kind <= 5) bitfield(j, !(kind & 1u), 2, 2, 0, size ? 15 : 7);
        mem_reg(j, size, false, STORE, 2, XMEM, p, false);
        doni(j, a, w & 16u << 8 ? 1 : 2);
        return;
    }
    case R_INCF: {
        const u32 p = geti(j, b, 0);
        tgl_cell_t by = { .f = (float)(i32)(u32)q[1] };
        check(j, p, 4);
        mem_reg(j, 2, true, LOAD, 0, XMEM, p, false);
        float_const(j, 1, by.u);
        RRR(A_FADD, 1, 0, 1);
        mem_reg(j, 2, true, STORE, 1, XMEM, p, false);
        donf(j, a, w & 16u << 8 ? 0 : 1);
        return;
    }
    case R_RET: load(j, j->rcls[fi] == FLT ? FP : 0, SRC(b), b); leave(j); return;
    case R_RETK:
        if (j->rcls[fi] == FLT) float_const(j, 0, j->p->k[b].u); else mov_imm(j, 0, j->p->k[b].u);
        leave(j);
        return;
    case R_RET0:
        if (j->f->value) { if (j->rcls[fi] == FLT) float_const(j, 0, 0); else mov_imm(j, 0, 0); }
        leave(j);
        return;
    case R_CALL: call(j, b, a, c, q + 1); return;
    case R_NATIVE: native(j, w, q + 1, 0); return;
    case R_NATIVEF: native(j, w, q + 2, (u32)q[1]); return;
    default: break;
    }
    /* loads and stores: checked, known to be valid, at a constant address */
    static const struct { u8 size, op; } how[] = { { 2, LOAD }, { 0, LOAD }, { 0, LOADS }, { 1, LOAD }, { 1, LOADS } };
    const bool ld = op <= R_LGI16;
    const u32 base = ld ? R_LD32 : R_ST32, per = ld ? 5 : 3, form = (op - base) / per, t = (op - base) % per;
    const u32 size = ld ? how[t].size : 2 - t, dir = ld ? how[t].op : STORE;
    u32 addr = 0, reg;
    if (form < 2) {
        const u32 p = geti(j, b, 2);
        addr = p;
        if (off) add_imm(j, false, addr = 8, p, off);
        if (!form && !known(j, b, false, off, 1u << size)) check(j, addr, 1u << size);
    }
    const u32 at = ld ? DST(a) : SRC(a);
    reg = at == MEM ? 0 : at;
    if ((reg & FP) && size != 2) reg = 0;           /* bytes and halves pass through w0 */
    if (!ld && reg != at) load(j, reg, at, a);
    if (form < 2) mem_reg(j, size, reg & FP, dir, reg & 31u, XMEM, addr, false);
    else if (!(imm & ((1u << size) - 1)) && imm >> size < 4096) mem_imm(j, size, reg & FP, dir, reg & 31u, XMEM, imm);
    else { mov_imm(j, 8, imm); mem_reg(j, size, reg & FP, dir, reg & 31u, XMEM, 8, false); }
    if (ld && reg != at) store(j, at, a, reg);
}

/* ---- common code ------------------------------------------------------------------------------------- */
static void on_trap(tgl_vm_t *vm, u32 pc, u32 kind, u32 a, u32 b)
{
    vm->pc = pc;
    switch (kind) {
    case TRAP_DIV:   tgl_trap(vm, "division by zero"); break;
    case TRAP_ADDR:  tgl_mem(vm, a, b); break;
    case TRAP_INDEX: tgl_trap(vm, "index %d is outside the array (0..%d)", (int)a, (int)b - 1); break;
    case TRAP_NATIVE: if (!vm->placed) vm->err.line = vm->p->lines[pc]; break;       /* only now the place is known */
    case TRAP_DEPTH: tgl_trap(vm, "calls are nested too deep (endless recursion?)"); break;
    default:         tgl_trap(vm, "the stack is full (endless recursion?)"); break;
    }
}
static int on_poll(tgl_vm_t *vm, u32 pc)
{
    vm->pc = pc;
    if (!vm->poll || !vm->poll(vm)) return 0;
    tgl_trap(vm, "stopped");
    return 1;
}

/* int run(vm, mem, frame, save, function, argument) at word 0 */
static void common(jit_t *j)
{
    emit(j, 0xa9800000u | ((u32)(-SP_SIZE / 8) & 127u) << 15 | 30u << 10 | ZR << 5 | 29u);     /* stp x29, x30, [sp, #-SP_SIZE]! */
    emit(j, 0x910003fdu);                                                       /* mov x29, sp */
    for (u32 r = 0; r < 10; r += 2) pair(j, PAIR_X, false, 19 + r, 20 + r, ZR, (i32)(2 + r));
    for (u32 r = 0; r < 8; r += 2) pair(j, PAIR_D, false, 8 + r, 9 + r, ZR, (i32)(12 + r));
    mov_x(j, XVM, 0);
    mov_x(j, XMEM, 1);
    mov_x(j, XFP, 2);
    mov_x(j, XSAVE, 3);
    mov_x(j, 16, 4);
    mov_imm(j, WFUEL, FUEL);
    mem_imm(j, 2, false, LOAD, 0, 5, 0);            /* the one argument, for either class */
    mem_imm(j, 2, true, LOAD, 0, 5, 0);
    emit(j, 0xd63f0000u | 16u << 5);
    mov_imm(j, 0, 0);
    const u32 over = emit(j, 0x14000000u);
    j->exit = j->n;
    mov_imm(j, 0, ~0u);
    aim(j, over, j->n);
    for (u32 r = 0; r < 10; r += 2) pair(j, PAIR_X, true, 19 + r, 20 + r, ZR, (i32)(2 + r));
    for (u32 r = 0; r < 8; r += 2) pair(j, PAIR_D, true, 8 + r, 9 + r, ZR, (i32)(12 + r));
    pair(j, PAIR_X, true, 29, 30, ZR, 0);
    add_imm(j, true, ZR, ZR, SP_SIZE);              /* sp */
    emit(j, 0xd65f03c0u);
    /* w1 pc, w2 kind, w3 and w4 values */
    j->trap = j->n;
    mov_x(j, 0, XVM);
    call_c(j, (void *)on_trap);
    aim(j, emit(j, 0x14000000u), j->exit);
    /* w1 pc, x17 where to go on; every register that may hold a value is kept */
    j->poll = j->n;
    for (int load = 0; load < 2; load++) {
        for (u32 r = 0; r < 6; r += 2) pair(j, PAIR_X, load, 9 + r, 10 + r, ZR, (i32)(SP_POLL / 8 + r));
        pair(j, PAIR_X, load, 15, 17, ZR, SP_POLL / 8 + 6);
        mem_imm(j, 3, false, load ? LOAD : STORE, 30, ZR, SP_POLL + 64);
        for (u32 r = 0; r < 16; r += 2) pair(j, PAIR_D, load, 16 + r, 17 + r, ZR, (i32)(SP_POLL / 8 + 10 + r));
        if (load) break;
        mov_x(j, 0, XVM);
        call_c(j, (void *)on_poll);
        aim(j, emit(j, 0x35000000u), j->exit);
    }
    mov_imm(j, WFUEL, FUEL);
    emit(j, 0xd61f0000u | 17u << 5);                /* br x17 */
}

static void function(jit_t *j, u32 fi)
{
    j->nseg = 0;
    analyse(j, &j->p->funcs[fi]);
    if (j->fail) return;
    j->entry[fi] = j->n;
    j->nstub = 0;
    enter(j, fi);
    for (j->i = 0; j->i < j->nins && !j->fail; j->i++) {
        op_t o;
        decode(j, j->pcs[j->i], &o);
        if (!j->i || j->aimed[j->i]) { memset(j->known, 0xff, sizeof(j->known)); j->product = -1; }
        j->map[j->pcs[j->i]] = j->n;
        one(j, fi);
        if (o.def >= 0) forget(j, o.def);
        if (o.clobber) j->product = -1;
    }
    for (u32 s = 0; s < j->nstub && !j->fail; s++) {
        const stub_t t = j->stub[s];
        aim(j, t.at, j->n);
        if (t.poll) {
            mov_imm(j, 1, t.pc);
            aim(j, emit(j, 0x10000000u | 17u), t.back);
            aim(j, emit(j, 0x14000000u), j->poll);
            continue;
        }
        if (t.kind == TRAP_ADDR || t.kind == TRAP_INDEX) mov_w(j, 3, t.reg);
        mov_imm(j, 4, t.value);
        mov_imm(j, 1, t.pc);
        mov_imm(j, 2, t.kind);
        aim(j, emit(j, 0x14000000u), j->trap);
    }
}

/* How a function takes its parameters and gives its result; dead ones are not passed. */
static void classes(jit_t *j, u32 fi)
{
    j->nseg = 0;
    analyse(j, &j->p->funcs[fi]);
    if (j->fail) return;
    const tgl_func_t *f = j->f;
    j->i = 0;
    for (u32 s = 0; s < 8 && s < f->params; s++) {
        if (j->dense[s] < 0) continue;              /* stays INT: goes to memory */
        if (!BIT(j->in, (u32)j->dense[s])) j->pcls[fi][s] = ANY;
        else j->pcls[fi][s] = j->web[web_at(j, s, 0)].cls == FLT ? FLT : INT;
    }
    u32 votes[3] = { 0 };
    for (u32 i = 0; i < j->nins; i++) {
        const u64 w = j->p->ins[j->pcs[i]];
        const u32 b = (u32)(w >> 32) & 0xffffu;
        if ((w & 255u) == R_RET && j->dense[b] >= 0) votes[j->web[web_at(j, b, 2 * i)].cls]++;
    }
    j->rcls[fi] = votes[FLT] > votes[INT] ? FLT : INT;
}

/* Calls that recursion cannot reach have a known depth and stack: no checks. */
static void depths(jit_t *j)
{
    const tgl_prog_t *p = j->p;
    u32 *depth = need(j, p->nfuncs, 4), *stack = need(j, p->nfuncs, 4);
    u32 (*edge)[2] = NULL, n = 0, cap = 0;
    for (u32 f = 0; f < p->nfuncs; f++) {
        op_t o;
        for (u32 pc = p->funcs[f].entry; pc < p->funcs[f].end && !j->fail; pc += o.len) {
            decode(j, pc, &o);
            if (!o.len) j->fail = true;
            if ((p->ins[pc] & 255u) != R_CALL || !grow(j, (void **)&edge, &cap, n + 1, sizeof(*edge))) continue;
            edge[n][0] = f;
            edge[n++][1] = (u32)(p->ins[pc] >> 32) & 0xffffu;
        }
    }
    if (!j->fail) {
        const u32 room = TGL_STACK;
        for (u32 f = 0; f < p->nfuncs; f++) stack[f] = p->funcs[f].total;
        bool again = true;
        for (u32 round = 0; again && round < TGL_DEPTH; round++) {
            again = false;
            for (u32 e = 0; e < n; e++) {
                const u32 f = edge[e][0], g = edge[e][1];
                const u32 d = CZ_MIN(depth[f] + 1, TGL_DEPTH), s = CZ_MIN(stack[f] + p->funcs[g].total, room + 1);
                if (d > depth[g]) { depth[g] = d; again = true; }
                if (s > stack[g]) { stack[g] = s; again = true; }
            }
        }
        for (u32 f = 0; f < p->nfuncs; f++) j->deep[f] = again || depth[f] >= TGL_DEPTH || stack[f] > room;
    }
    cz_free(edge);
    cz_free(depth);
    cz_free(stack);
}

void tgl_jit(tgl_vm_t *vm)
{
    const tgl_prog_t *p = vm->p;
    jit_t *j = cz_calloc(1, sizeof(*j));
    if (!j) return;
    j->p = p;
    j->vm = vm;
    j->map = need(j, p->nins + 1, 4);
    j->entry = need(j, p->nfuncs, 4);
    j->pcls = need(j, p->nfuncs, sizeof(*j->pcls));
    j->rcls = need(j, p->nfuncs, 1);
    j->deep = need(j, p->nfuncs, 1);
    if (!j->fail) memset(j->pcls, INT, p->nfuncs * sizeof(*j->pcls));
    if (!j->fail) memset(j->rcls, INT, p->nfuncs);
    if (!j->fail) depths(j);
    for (u32 f = 0; f < p->nfuncs && !j->fail; f++) { classes(j, f); release(j); }
    if (!j->fail) common(j);
    for (u32 f = 0; f < p->nfuncs && !j->fail; f++) { function(j, f); release(j); }
    /* the constants, then every branch */
    if (!j->fail && (j->n & 1u)) emit(j, 0xd503201fu);
    const u32 ptrs = j->n;
    for (u32 i = 0; i < j->nptr && !j->fail; i++) {
        const u64 v = (u64)(uintptr_t)j->ptr[i];
        emit(j, (u32)v);
        emit(j, (u32)(v >> 32));
    }
    const u32 lits = j->n;
    for (u32 i = 0; i < j->nlit && !j->fail; i++) emit(j, j->lit[i]);
    for (u32 i = 0; i < j->nfix && !j->fail; i++) {
        const fix_t *x = &j->fix[i];
        aim(j, x->at, x->kind == F_PC ? j->map[x->to] : x->kind == F_FUNC ? j->entry[x->to] : x->kind == F_LIT ? lits + x->to : ptrs + 2 * x->to);
    }
    if (!j->fail) {
        vm->save = cz_memalign(16, SAVE * TGL_DEPTH);
        vm->jit = cz_memalign(64, j->n * 4u);
        vm->jit_at = j->entry;
        if (vm->save && vm->jit) {
            memcpy(vm->jit, j->out, j->n * 4u);
            vm->jit_bytes = j->n * 4u;
            vm->save_end = vm->save + SAVE * TGL_DEPTH;
            j->entry = NULL;
#ifdef __aarch64__
            cz_icache_sync(vm->jit, vm->jit_bytes);
            cz_exec_add(vm->jit, vm->jit_bytes);
#endif
        } else {
            cz_free(vm->save);
            cz_free(vm->jit);
            vm->save = NULL;
            vm->jit = vm->jit_at = NULL;
        }
    }
    release(j);
    cz_free(j->out); cz_free(j->fix); cz_free(j->stub); cz_free(j->lit); cz_free(j->ptr);
    cz_free(j->map); cz_free(j->entry); cz_free(j->pcls); cz_free(j->rcls); cz_free(j->deep);
    cz_free(j);
}

int tgl_jit_call(tgl_vm_t *vm, int func, const tgl_cell_t *args, u32 nargs)
{
#ifdef __aarch64__
    static const tgl_cell_t none;
    typedef int (*run_t)(tgl_vm_t *, u8 *, u8 *, u8 *, const u32 *, const tgl_cell_t *);
    const run_t run = (run_t)(uintptr_t)vm->jit;
    u8 *frame = vm->mem + TGL_NULL + ((vm->p->ndata + 15u) & ~15u);
    return run(vm, vm->mem, frame, vm->save, vm->jit + vm->jit_at[func], nargs ? args : &none);
#else
    (void)vm; (void)func; (void)args; (void)nargs;
    return -1;
#endif
}
