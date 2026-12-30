/* A shader's operations as QPU instructions.  Each value gets a register for
 * as long as it is needed (accumulators r0-r2 for the short-lived ones, else
 * regfile A or B, whichever its partners in instructions are not in); r3
 * stays free for constants and operands that need a move, and an SFU result
 * stays in r4 when it can.  There is nowhere to spill to.  The instructions
 * come out one operation at a time; the driver's scheduler pairs them. */
#include "shader.h"
#include "../../drivers/vc/v3d_fx_shader.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/smp.h>
#include <cz/v3d.h>
#include <stdio.h>
#include "shader_divide.inc"
#include <string.h>

enum { MAX_WORDS = V3D_QS_MAX_WORDS, NO_REG = -1, FLAGS_ONLY = -2 };

typedef struct { i32 from, to; i16 reg; u8 not_r2, straight, sfu_free; u16 first; } life_t;
typedef struct { u8 sf, ask; u16 next; } flag_t;      /* sets the flags for a later one; asks for them itself */

typedef struct {
    sl_ins_t *s;                            /* a copy, with constants in registers */
    i32 n, nv;
    const u32 *k;
    life_t *v;
    flag_t *f;
    i32 hoisted;
    bool reuse;
    u32 block;
} qc_t;

#define operands sl_reads
static bool edge(const sl_ins_t *s) { return s->op >= SL_LOOP && s->op <= SL_ENDSKIP; }
static bool asks(const sl_ins_t *s) { return s->op == SL_SEL || s->op == SL_ENDLOOP || s->op == SL_SKIP; }
static bool sfu(const sl_ins_t *s) { return s->op >= SL_RCP && s->op <= SL_LOG2; }

/* Constants a small immediate cannot hold, used often: the `most` best ones
 * get a register for the whole program. */
static void hoist(qc_t *q, u32 nk, i32 most)
{
    /* Short programs can afford the live range even for
     * a constant used twice. Keep the stronger filter under pressure. */
    u32 threshold = q->n <= 192 ? 1 : 2;
#ifdef CZ_JIT_SEARCH
    extern unsigned jit_constants;
    if (jit_constants == 1) threshold = 3 - threshold;
    if (jit_constants == 2) threshold = 4;
    if (jit_constants == 3) most = CZ_MIN(most, 8);
#endif
    u32 use[1024] = { 0 }, w = 1, d = 0, stack[64];
    for (i32 i = 0; i < q->n; i++) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &q->s[i];
        i32 r[3];
        if (s->op == SL_LOOP) { stack[d++] = w; w = CZ_MIN(w * (u32)s->c, 1u << 16); }
        for (int j = asks(s) ? 1 : 0, m = operands(s, r); j < m; j++) if (r[j] < 0 && s->op != SL_MOV) use[~r[j]] += w;
        if (s->op == SL_ENDLOOP) w = stack[--d];
    }
    i32 reg[1024];
    memset(reg, 0xff, nk * sizeof(reg[0]));
    i32 at = 0;
    while (at < q->n && (q->s[at].op == SL_VARY || q->s[at].op == SL_UNIF)) at++;
    i32 got = 0;
    for (; got < most; got++) {
        i32 best = -1;
        for (u32 i = 0; i < nk; i++) if (reg[i] < 0 && use[i] > threshold && qs_simm_of(q->k[i]) < 0 && (best < 0 || use[i] > use[best])) best = (i32)i;
        if (best < 0) break;
        reg[best] = q->nv++;
    }
    q->hoisted = got;
    if (!got) return;
    memmove(q->s + at + got, q->s + at, (size_t)(q->n - at) * sizeof(*q->s));
    q->n += got;
    for (i32 i = at + got; i < q->n; i++) {
        sl_ins_t *s = &q->s[i];
        if (edge(s)) { s->b += got; continue; }
        i32 r[3];
        const int m = operands(s, r);
        if (s->op == SL_MOV) continue;
        if (m > 0 && s->a < 0 && reg[~s->a] >= 0) s->a = reg[~s->a];
        if (m > 1 && s->b < 0 && reg[~s->b] >= 0) s->b = reg[~s->b];
        if (m > 2 && s->c < 0 && reg[~s->c] >= 0) s->c = reg[~s->c];
    }
    for (u32 i = 0; i < nk; i++) if (reg[i] >= 0) q->s[at++] = (sl_ins_t){ .op = SL_MOV, .d = reg[i], .a = ~(i32)i };
}

/* The pack of a colour gives floor(256 v + .5 - floor(4 v) / 4), measured on
 * the device: up to 1/4 of a step too much.  Nobody sees that once, but a
 * picture that is made from the one before it grows.  So a shader that reads
 * textures rounds by itself: n = trunc(255 v + .5), and (n + 3/8) / 256 gives n,
 * 1/8 from either edge. */
enum { ROUND = 4 * 7 };
const float sl_round_k[SL_ROUND_K] = { 1.f, 255.f, .5f, .375f, 1.f / 256 };
static void round_bytes(qc_t *q, u32 nk)
{
    i32 k[SL_ROUND_K], at = q->n;
    for (u32 j = 0; j < SL_ROUND_K; j++) {
        u32 u, i = 0;
        memcpy(&u, &sl_round_k[j], 4);
        while (i < nk && q->k[i] != u) i++;
        k[j] = ~(i32)i;                         /* shader.c has put them there */
    }
    for (i32 i = 0; i < q->n; i++) if (q->s[i].op == SL_ALPHA || q->s[i].op == SL_COLOR) at = CZ_MIN(at, i);
    if (at == q->n) return;
    const bool alpha = q->s[at].op == SL_ALPHA;
    i32 *const c[4] = { &q->s[at + alpha].a, &q->s[at + alpha].b, &q->s[at + alpha].c, &q->s[at].a };
    sl_ins_t add[ROUND];
    i32 n = 0;
    for (int j = 0; j < 3 + alpha; j++) {
        static const u8 op[] = { SL_FMIN, SL_FMUL, SL_FADD, SL_FTOI, SL_ITOF, SL_FADD, SL_FMUL };
        static const i8 with[] = { 0, 1, 2, -1, -1, 3, 4 };
        i32 v = *c[j];
        for (u32 i = 0; i < sizeof(op); i++, v = q->nv++) add[n++] = (sl_ins_t){ .op = op[i], .d = q->nv, .a = v, .b = with[i] < 0 ? 0 : k[with[i]] };
        *c[j] = v;
    }
    memmove(q->s + at + n, q->s + at, (size_t)(q->n - at) * sizeof(*q->s));
    memcpy(q->s + at, add, (size_t)n * sizeof(*add));
    q->n += n;
}

/* Which operation leaves the flags that a later one asks for. */
static void flags(qc_t *q)
{
    memset(q->f, 0, (size_t)q->n * sizeof(*q->f));
    i32 now = -1, last = -1;                /* the value they are of; the last use */
    for (i32 i = 0; i < q->n; i++) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &q->s[i];
        if (s->op == SL_LOOP || s->op == SL_ENDSKIP || s->op == SL_DERIV || s->op == SL_UDIV) { now = -1; last = i; }
        if (asks(s)) {
            if (s->a < 0 || s->a != now) {
                i32 j = i - 1;
                while (s->a >= 0 && j > last && q->s[j].d != s->a) j--;
                if (s->a >= 0 && j > last && q->s[j].op >= SL_FADD && q->s[j].op <= SL_XOR) q->f[j].sf = 1;
                else q->f[i].ask = 1;
                now = s->a;
            }
            last = i;
        }
        if (s->op == SL_ENDLOOP || s->op == SL_SKIP) { now = -1; last = i; }
        else if (s->d >= 0 && s->d == now) now = -1;    /* written again        */
    }
}

static void lives(qc_t *q)
{
    for (i32 i = 0; i < q->nv; i++) q->v[i] = (life_t){ .from = -1, .to = -1, .reg = FLAGS_ONLY };
    for (i32 i = 0; i < q->n; i++) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &q->s[i];
        i32 r[3];
        const int m = operands(s, r);
        for (int j = 0; j < m; j++) {
            if (r[j] < 0 || (!j && asks(s) && !q->f[i].ask)) continue;
            life_t *v = &q->v[r[j]];
            v->to = i;
            v->reg = NO_REG;
            if (s->op == SL_COLOR) v->not_r2 = 1;
        }
        if (s->d >= 0) {
            life_t *v = &q->v[s->d];
            if (v->from < 0) v->from = i;
            else v->to = i;                 /* a phi's second value            */
        }
    }
    /* what a loop finds from before it stays until its last round */
    for (i32 i = q->n - 1; i >= 0; i--) if (q->s[i].op == SL_ENDLOOP) {
        const i32 start = q->s[i].b;
        for (i32 j = 0; j < q->nv; j++) if (q->v[j].from >= 0 && q->v[j].from < start && q->v[j].to > start && q->v[j].to < i) q->v[j].to = i;
    }
}

/* Only the later-defined operand of a pair can see an assigned partner.
 * Index those uses once instead of scanning each live range. Links are
 * one-based (the frontend caps IR at 12000 plus a small prologue). */
static void partners(qc_t *q)
{
    i32 boundary = q->n, special = q->n;
    for (i32 i = q->n - 1; i >= 0; --i) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &q->s[i];
        if (s->d >= 0 && q->v[s->d].from == i) {
            life_t *v = &q->v[s->d];
            v->straight = boundary > v->to;
            v->sfu_free = special >= v->to;
        }
        /* The quad helper overwrites r0-r2 and flags. Keep live values
         * in the register files across this IR instruction. */
        if (edge(s) || s->op == SL_DERIV || s->op == SL_UDIV) boundary = i;
        if (sfu(s) || (s->op == SL_TEX || s->op == SL_CUBE)) special = i;
        i32 r[3];
        if (operands(s, r) != 2 || s->a == s->b) continue;
        i32 a = s->a, b = s->b;
        if (a < 0 || (b >= 0 && q->v[b].from > q->v[a].from)) a = b;
        if (a < 0) continue;
        life_t *v = &q->v[a];
        if (v->from < 0 || v->from >= i || i > v->to) continue;
        q->f[i].next = v->first;
        v->first = (u16)(i + 1);
    }
}

/* false: too few registers.  *peak: how many values there were. */
static bool allocate(qc_t *q, i32 *peak, unsigned bank_mask)
{
    if (q->n > 65535) return false;
    lives(q);
    partners(q);
    unsigned tie = 0;
#ifdef CZ_JIT_SEARCH
    extern u32 jit_pattern;
    if (jit_pattern) bank_mask = jit_pattern - 1;
#endif
    i32 held[32 * 2 + 3], now = 0;          /* A, B, r0-r2: who is in it       */
    memset(held, 0xff, sizeof(held));
    *peak = 0;
    for (i32 i = 0; i < q->n; i++) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &q->s[i];
        if (s->d >= 0 && q->v[s->d].from == i && q->v[s->d].reg == NO_REG) {
            life_t *v = &q->v[s->d];
            i32 pa = 0, pb = 0;             /* partners in A, in B (or a small immediate) */
            bool straight = v->straight, sfu_free = v->sfu_free;
            for (i32 j = v->first - 1; j >= 0; j = q->f[j].next - 1) {
                const sl_ins_t *t = &q->s[j];
                const i32 o = t->a == s->d ? t->b : t->a;
                if (o < 0) { if (qs_simm_of(q->k[~o]) >= 0) pb++; }
                else if (qa_is_ra(q->v[o].reg)) pa++;
                else if (qa_is_rb(q->v[o].reg)) pb++;
            }
            i32 reg = NO_REG;
            for (int r = 0; r < 67; r++) if (held[r] >= 0 && q->v[held[r]].to <= i) { held[r] = -1; now--; }
            if ((s->op == SL_TEX || s->op == SL_CUBE) && !(straight && sfu_free)) return false;       /* SL_BYTE reads r4: it never happens */
            if ((sfu(s) || (s->op == SL_TEX || s->op == SL_CUBE)) && straight && sfu_free) reg = QR_R4;
            /* a copy of a value that ends here: the same register */
            if (reg < 0 && s->op == SL_MOV && s->a >= 0 && q->v[s->a].to == i) {
                const i32 o = q->v[s->a].reg;
                const i32 at = qa_is_ra(o) ? o - QR_RA_BASE : qa_is_rb(o) ? 32 + o - QR_RB_BASE : -1;
                if (at >= 0 && held[at] < 0) { held[at] = s->d; now++; reg = o; }
            }
            if (s->op == SL_VARY) straight = false;         /* reading them uses r0 and r1 */
            if (reg < 0 && straight && v->to - i <= 12)
                for (int r = 0; r < 3 && reg < 0; r++) if (held[64 + r] < 0 && !(r == 2 && v->not_r2)) { held[64 + r] = s->d; now++; reg = QR_R0 + r; }
            /* A tie is common for values whose partners have not been
             * allocated yet. Spread those values across the two read ports
             * to avoid scratch moves when they finally meet in an ALU. */
            bool prefer_b = pa > pb;
            if (reg < 0 && pa == pb) {
                prefer_b = (bank_mask >> (tie % 8)) & 1;
                tie++;
            }
            for (int pass = 0; pass < 2 && reg < 0; pass++) {
                const bool b = prefer_b ^ pass;
                for (int r = 0; r < 32 && reg < 0; r++) if (r != 15 && held[(b ? 32 : 0) + r] < 0) {
                    held[(b ? 32 : 0) + r] = s->d;
                    now++;
                    reg = b ? QRB(r) : QRA(r);
                }
            }
            if (reg < 0 && straight)        /* the last places                 */
                for (int r = 0; r < 3 && reg < 0; r++) if (held[64 + r] < 0 && !(r == 2 && v->not_r2)) { held[64 + r] = s->d; now++; reg = QR_R0 + r; }
            if (reg < 0) return false;
            v->reg = (i16)reg;
        }
        *peak = CZ_MAX(*peak, now);
    }
    return true;
}

static int source(qc_t *q, qpu_asm_t *a, i32 r)     /* r3 holds at most one constant */
{
    if (r >= 0) return q->v[r].reg;
    const int k = qs_simm_of(q->k[~r]);
    if (k >= 0) return QX_SIMM(k);
    /* r3 is scratch, so a repeated literal only survives to its next
     * use when neither pipe has overwritten it. Never look back through
     * a control-flow boundary or past the assembler's output capacity. */
    if (q->reuse && a->n <= a->cap) {
        const u64 load = v3d_qpu_ldi(QPU_W_ACC3, false, QPU_COND_ALWAYS, q->k[~r]);
        for (u32 j = a->n; j > q->block && a->n - j < 16; ) {
            u64 w = a->buf[--j];
            if (w == load) return QR_R3;
            if (((w >> 38) & 63u) == QPU_W_ACC3 || ((w >> 32) & 63u) == QPU_W_ACC3) break;
        }
    }
    QX_LDU(QR_R3, q->k[~r]);
    return QR_R3;
}
static void copy(qc_t *q, qpu_asm_t *a, u32 cond, int d, i32 r)
{
    if (r < 0) {
        int k = q->reuse ? qs_simm_of(q->k[~r]) : -1;
        if (k >= 0) qx_mov(a, cond, d, QX_SIMM(k));
        else qa_ldi_u32(a, cond, d, q->k[~r]);
    }
    else if (q->v[r].reg != d) qx_mov(a, cond, d, q->v[r].reg);
}

/* A texture coordinate: the TMU also takes the next word of the uniforms. */
static void coordinate(qc_t *q, qpu_asm_t *a, u32 waddr, i32 r)
{
    int x = source(q, a, r);
    if (QX_IS_SIMM(x)) { qx_mov(a, QPU_COND_ALWAYS, QR_R3, x); x = QR_R3; }
    v3d_fx_out(a, waddr, x, QPU_COND_ALWAYS);
}
static void byte_of_r4(qpu_asm_t *a, u32 k, int to)
{
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    int wr_a, wr_b;
    bool starts;
    i.pm = true;                            /* unpack r4, not a regfile A read */
    i.unpack = QPU_UNPACK_R4_8A + k;
    i.cond_add = QPU_COND_ALWAYS;
    i.op_add = QPU_OP_ADD_FMAX;
    i.mux_add_a = i.mux_add_b = QPU_MUX_R4;
    qa_dest_add(to, &i.waddr_add, &i.ws, &wr_a, &wr_b, &starts);
    qa_raw(a, v3d_qpu_msf(&i), wr_a, wr_b, false);
}

/* A 2x2 quad has X in element bit 0 and raster Y in bit 1. Rotate
 * the original value in r0 in opposite directions for the two sides
 * of each pair. Predicating the copies keeps partners inside the quad,
 * even between lanes 3 and 4. The element mask instruction also covers
 * the required cycle between writing r0 and rotating it. */
static void quad_delta(qpu_asm_t *a, unsigned axis)
{
    const u32 step = 1u << axis;
    v3d_qpu_msf_t mask = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
    mask.raddr_a = 38; /* element number */
    mask.raddr_b = step;
    mask.mux_add_a = QPU_MUX_A;
    mask.mux_add_b = QPU_MUX_B;
    mask.op_add = QPU_OP_ADD_AND;
    mask.cond_add = QPU_COND_ALWAYS;
    mask.sf = true;
    qa_raw(a, v3d_qpu_msf(&mask), -1, -1, false);
    for (int side = 0; side < 2; ++side) {
        v3d_qpu_msf_t rot = v3d_qpu_idle_pair(QPU_SIG_SMALL_IMM);
        rot.raddr_b = 48 + (side ? step : 16 - step);
        rot.mux_mul_a = rot.mux_mul_b = QPU_MUX_R0;
        rot.op_mul = QPU_OP_MUL_V8MIN;
        rot.waddr_mul = QPU_W_ACC1;
        rot.cond_mul = side ? QPU_COND_ZC : QPU_COND_ZS;
        qa_raw(a, v3d_qpu_msf(&rot), -1, -1, false);
    }
    /* Positive GL Y points up, opposite to the raster. */
    qx_alu(a, false, QPU_OP_ADD_FSUB, axis ? QPU_COND_ZS : QPU_COND_ZC,
           false, QR_R3, QR_R0, QR_R1);
    qx_alu(a, false, QPU_OP_ADD_FSUB, axis ? QPU_COND_ZC : QPU_COND_ZS,
           false, QR_R3, QR_R1, QR_R0);
}

static void emit(qc_t *q, qpu_asm_t *a, bool conditional)
{
    bool alpha = false;
    q->block = 0;
    static const u8 op_of[] = { [SL_FADD] = QPU_OP_ADD_FADD, [SL_FSUB] = QPU_OP_ADD_FSUB, [SL_FMIN] = QPU_OP_ADD_FMIN, [SL_FMAX] = QPU_OP_ADD_FMAX,
                                [SL_MAXABS] = QPU_OP_ADD_FMAXABS, [SL_FTOI] = QPU_OP_ADD_FTOI, [SL_ITOF] = QPU_OP_ADD_ITOF, [SL_IADD] = QPU_OP_ADD_ADD,
                                [SL_AND] = QPU_OP_ADD_AND, [SL_OR] = QPU_OP_ADD_OR, [SL_XOR] = QPU_OP_ADD_XOR,
                                [SL_USUB] = QPU_OP_ADD_SUB, [SL_USHL] = QPU_OP_ADD_SHL, [SL_USHR] = QPU_OP_ADD_SHR };
    static const int sfu_of[] = { QR_SFU_RCP, QR_SFU_RSQ, QX_SFU_EXP, QX_SFU_LOG };
    u32 mark[64], d = 0;                    /* a loop's start, or a branch to patch */
    for (i32 i = 0; i < q->n && a->n < a->cap; i++) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &q->s[i];
        if (q->f[i].ask) { const int x = source(q, a, s->a); qx_alu(a, false, QPU_OP_ADD_OR, QPU_COND_ALWAYS, true, QR_NOP, x, x); }
        int to = s->d >= 0 ? q->v[s->d].reg : QR_NOP;
        if (to == FLAGS_ONLY) to = QR_NOP;
        switch (s->op) {
        case SL_NOP: break;
        case SL_DERIV:
            if (to == QR_NOP) break;
            copy(q, a, QPU_COND_ALWAYS, QR_R0, s->a);
            if (s->cc == 2) {
                quad_delta(a, 0);
                QX_A(FMAXABS, QR_R2, QR_R3, QR_R3);
                quad_delta(a, 1);
                QX_A(FMAXABS, QR_R3, QR_R3, QR_R3);
                QX_A(FADD, to, QR_R2, QR_R3);
            } else {
                quad_delta(a, s->cc);
                qx_mov(a, QPU_COND_ALWAYS, to, QR_R3);
            }
            break;
        case SL_VARY:                       /* vary * W + C, W in r3           */
            if (s->cc == 0xfe) {
                if (s->a == 2) {
                    /* The hardware provides unsigned 24-bit window Z. */
                    QX_A(ITOF, QR_R3, QRB(15), QRB(15));
                    for (int j = 0; j < 3; ++j)
                        QX_MUL(QR_R3, QR_R3, QX_SIMM(40)); /* 2^-8 */
                    if (to != QR_NOP) qx_mov(a, QPU_COND_ALWAYS, to, QR_R3);
                    break;
                }
                if (s->a == 3) {
                    qx_mov(a, QPU_COND_ALWAYS, QR_SFU_RCP, QRA(15));
                    if (to != QR_NOP) qx_mov(a, QPU_COND_ALWAYS, to, QR_R4);
                    break;
                }
                /* XY_PIXEL_COORD (41) reads X on A, top-down Y on B. */
                u32 mux = s->a ? QPU_MUX_B : QPU_MUX_A;
                qa_raw(a, v3d_qpu_op1(false, QPU_OP_ADD_ITOF, QPU_W_ACC3, false,
                       mux, mux, s->a ? QPU_R_NOP : 41, s->a ? 41 : QPU_R_NOP,
                       false, 0), -1, -1, false);
                QX_A(FADD, QR_R3, QR_R3, QX_SIMM(QPU_SIMM_0_5));
                if (s->a)
                    qa_raw(a, v3d_qpu_op1(false, QPU_OP_ADD_FSUB, QPU_W_ACC3, false,
                           QPU_MUX_A, QPU_MUX_R3, QPU_R_UNIF, QPU_R_NOP, false, 0),
                           -1, -1, false);
                if (to != QR_NOP) qx_mov(a, QPU_COND_ALWAYS, to, QR_R3);
                break;
            }
            if (!s->a) qx_mov(a, QPU_COND_ALWAYS, QR_R3, QRA(15));
            qa_raw(a, v3d_qpu_vary_mul_w(), -1, -1, false);
            qa_raw(a, v3d_qpu_vary_add_c(), -1, -1, false);
            if (to != QR_NOP && to != QR_R1) qx_mov(a, QPU_COND_ALWAYS, to, QR_R1);
            break;
        case SL_UNIF: qx_unif(a, QPU_COND_ALWAYS, to); break;
        case SL_MOV: if (to != QR_NOP) copy(q, a, QPU_COND_ALWAYS, to, s->a); break;
        case SL_RCP: case SL_RSQ: case SL_EXP2: case SL_LOG2:
            qx_mov(a, QPU_COND_ALWAYS, sfu_of[s->op - SL_RCP], source(q, a, s->a));
            if (to != QR_R4 && to != QR_NOP) qx_mov(a, QPU_COND_ALWAYS, to, QR_R4);
            break;
        case SL_CUBE:
            coordinate(q, a, 58 /* TMU0_R */, s->c);
            /* fall through */
        case SL_TEX:                        /* one at a time: the result is in r4 */
            if (s->cc == 0xff) {
                /* Direct linear address. The S write consumes exactly one
                 * uniform (channel base) in this same instruction. */
                copy(q, a, QPU_COND_ALWAYS, QR_R3, s->a);
                v3d_qpu_msf_t t = v3d_qpu_idle_pair(QPU_SIG_NONE);
                t.raddr_a = QPU_R_UNIF;
                t.mux_add_a = QPU_MUX_R3;
                t.mux_add_b = QPU_MUX_A;
                t.op_add = QPU_OP_ADD_ADD;
                t.cond_add = QPU_COND_ALWAYS;
                t.waddr_add = QPU_W_TMU0_S;
                qa_raw(a, v3d_qpu_msf(&t), -1, -1, false);
                qa_nop(a, QPU_SIG_LOAD_TMU0);
                qa_nop(a, QPU_SIG_NONE);
                break;
            }
            coordinate(q, a, QPU_W_TMU0_T, s->b);
            coordinate(q, a, QPU_W_TMU0_S, s->a);
            qa_nop(a, QPU_SIG_LOAD_TMU0);
            qa_nop(a, QPU_SIG_NONE);
            break;
        case SL_BYTE: byte_of_r4(a, s->cc, to); break;
        case SL_ALPHA:
            if (conditional && i == q->n - 3) {
                /* The following colour pack leaves the condition flags intact. */
                const int x = source(q, a, s->a);
                qx_alu(a, false, QPU_OP_ADD_OR, QPU_COND_ALWAYS, true, QR_NOP, x, x);
                break;
            }
            qx_mov(a, QPU_COND_ALWAYS, QR_R3, source(q, a, s->a));
            qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R3, 3), -1, -1, false);
            alpha = true;
            break;
        case SL_UDIV:
            copy(q, a, QPU_COND_ALWAYS, QR_R0, s->a);
            copy(q, a, QPU_COND_ALWAYS, QR_R2, s->b);
            qpu_divide(a, to);
            break;
        case SL_UMUL: { /* shader_uint.inc supplies 16-bit limbs */
            const int x = source(q, a, s->a), y = source(q, a, s->b);
            qx_alu(a, true, QPU_OP_MUL_MUL24, QPU_COND_ALWAYS, false, to, x, y);
            break;
        }
        case SL_FMUL: { const int x = source(q, a, s->a), y = source(q, a, s->b); qx_alu(a, true, QPU_OP_MUL_FMUL, QPU_COND_ALWAYS, false, to, x, y); break; }
        case SL_SEL:
            if (to == QR_NOP) break;
            if (s->b >= 0 && q->v[s->b].reg == to) copy(q, a, s->cc ^ 1u, to, s->c);
            else { copy(q, a, QPU_COND_ALWAYS, to, s->c); copy(q, a, s->cc, to, s->b); }
            break;
        case SL_LOOP: mark[d++] = qx_here(a); break;
        case SL_ENDLOOP: (void)qx_branch(a, QPU_BR_ANY_ZC, mark[--d]); break;
        case SL_SKIP: {
            static const u8 none[] = { [SL_ZS] = QPU_BR_ALL_ZC, [SL_ZC] = QPU_BR_ALL_ZS, [SL_NS] = QPU_BR_ALL_NC, [SL_NC] = QPU_BR_ALL_NS };
            mark[d++] = qx_branch_fwd(a, none[s->cc]);
            break;
        }
        case SL_ENDSKIP: qx_patch(a, mark[--d], qx_here(a)); break;
        case SL_COLOR:
            for (u32 k = 0; k < 3; k++) {   /* the pack also clamps to 0..1    */
                const int x = source(q, a, k == 0 ? s->a : k == 1 ? s->b : s->c);
                qx_mov(a, QPU_COND_ALWAYS, QR_R3, x);
                qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_R3, k), -1, -1, false);
            }
            if (!alpha) qa_raw(a, v3d_qpu_pack_lane(QPU_MUX_B, 3), -1, -1, false);
            break;
        default: {
            const int x = source(q, a, s->a);
            const bool one = s->op == SL_FTOI || s->op == SL_ITOF;
            const int y = one ? x : source(q, a, s->b);
            qx_alu(a, false, op_of[s->op], QPU_COND_ALWAYS, q->f[i].sf, to, x, y);
        }
        }
        if (edge(s)) q->block = a->n;
    }
    qa_nop(a, QPU_SIG_SB_WAIT);
    if (conditional) {
        v3d_fx_out(a, QPU_W_TLB_Z, QRB(15), QPU_COND_ZS);
        v3d_fx_out(a, QPU_W_TLB_COLOR_ALL, QR_R2, QPU_COND_ZS);
    } else {
        qa_raw(a, v3d_qpu_write_tlb_z(QPU_SIG_NONE), -1, -1, false);
        qa_raw(a, v3d_qpu_write_tlb_color(QPU_SIG_NONE), -1, -1, false);
    }
    qa_nop(a, QPU_SIG_PROG_END);
    qa_nop(a, QPU_SIG_NONE);
    qa_raw(a, v3d_qpu_sb_unlock(), -1, -1, false);
}

/* Use the same dual-issue scheduler as fullscreen programs for straight-line
 * arithmetic. It pairs independent operations without changing FP order.
 * Keep TMU FIFO traffic, discard and control flow on their existing path.
 * Work in scratch space so a longer scheduled program can be discarded. */
static u32 pack_arithmetic(const sl_ins_t *ins, u32 n, u64 *code, u32 words)
{
    bool mul = false;
    for (u32 i = 0; i < n; ++i) {
        if (edge(&ins[i]) || ins[i].op == SL_UDIV || ins[i].op == SL_DERIV || ins[i].op == SL_TEX || ins[i].op == SL_CUBE) return words;
        if (ins[i].op == SL_FMUL) mul = true;
    }
    if (!mul || words > V3D_QS_MAX_WORDS) return words;
    u64 *scratch = cz_malloc(V3D_QS_MAX_WORDS * sizeof(*scratch));
    if (!scratch) return words;
    memcpy(scratch, code, words * sizeof(*code));
    u32 packed = cz_v3d_pack(scratch, words);
    if (packed && packed < words) {
        memcpy(code, scratch, packed * sizeof(*code));
        words = packed;
    }
    cz_free(scratch);
    return words;
}

/* Acquire the scoreboard at the depth write and signal thread end with
 * the colour write from r2. Both end delay slots stay intact. Only match
 * standalone writes after scheduling, never a dual-issued operation. */
static u32 compact_tlb_tail(u64 *code, u32 n, bool fullscreen)
{
    if (n < 7 || code[n-1] != v3d_qpu_sb_unlock() ||
        code[n-2] != v3d_qpu_nop(QPU_SIG_NONE) ||
        code[n-3] != v3d_qpu_nop(QPU_SIG_PROG_END) ||
        code[n-4] != v3d_qpu_write_tlb_color(QPU_SIG_NONE)) return n;
    u32 z = n - 5;
    if (n >= 8 && code[z-1] == v3d_qpu_nop(QPU_SIG_SB_WAIT) &&
        code[z] == v3d_qpu_write_tlb_z(QPU_SIG_NONE)) {
        --z;
    } else if (code[z] != v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT)) return n;
    /* v3d_user_check requires at least eight words. No branch relocation
     * is necessary if all delay slots precede the tail and every target
     * is at or before its first word (the same scoreboard acquisition). */
    if (fullscreen && z + 4 < 8) return n;
    for (u32 i = 0; i < z; i++) {
        if ((code[i] >> 60) != 15u) continue;
        if (!fullscreen || i + 4 > z) return n;
        const i32 rel = (i32)(u32)code[i];
        const i32 target = (i32)i + 4 + rel / 8;
        if (rel % 8 || target < 0 || target > (i32)z) return n;
    }
    code[z] = v3d_qpu_write_tlb_z(QPU_SIG_SB_WAIT);
    code[z+1] = v3d_qpu_write_tlb_color(QPU_SIG_PROG_END);
    code[z+2] = v3d_qpu_nop(QPU_SIG_NONE);
    code[z+3] = v3d_qpu_sb_unlock();
    return z + 4;
}

/* Linked stage programs already have their per-draw inputs in FIFO order.
 * Keep the allocator, flag analysis and instruction emitter shared with
 * fullscreen shaders. No screen-space hoisting or synthetic inputs. */
u32 sl_qpu_fragment(sl_ins_t *ins, u32 n, u32 nv, const u32 *k, bool conditional,
                    u64 *code, u32 cap)
{
    qc_t q = { .s = ins, .n = (i32)n, .nv = (i32)nv, .k = k };
    q.f = cz_malloc(n * sizeof(*q.f));
    q.v = cz_malloc((nv + 1) * sizeof(*q.v));
    qpu_asm_t a = { code, 0, cap, -1, -1, 0 };
    if (q.f && q.v) {
        i32 peak;
        flags(&q);
        if (allocate(&q, &peak, 0)) emit(&q, &a, conditional);
    }
    cz_free(q.v);
    cz_free(q.f);
    if (!a.n || a.n > cap) return 0;
    if (conditional) return a.n;
    u32 words = pack_arithmetic(ins, n, code, a.n);
    return compact_tlb_tail(code, words, false);
}

/* p->ins as instructions with room for `cap` words: the words, or 0 without registers enough. */
static u32 build(qc_t *q, const sl_prog_t *p, bool round, i32 most, u64 *code, u32 cap, i32 *peak)
{
    memcpy(q->s, p->ins, p->n * sizeof(*q->s));
    q->n = (i32)p->n;
    q->nv = (i32)p->nv;
    if (round) round_bytes(q, p->nk);
    hoist(q, p->nk, most);
    flags(q);
    /* Use IR length as a cheap estimate before scheduling, without a second
     * pack. Target the region just over 16 KiB, allowing up to one third
     * of the operations to share a word. Retain the old allocation on
     * code overflow only. Both orders try all 62 bank registers, so
     * changing the preference cannot fix register exhaustion. */
    enum { FETCH_WORDS = 16 * 1024 / sizeof(u64) };
    /* Keep adjacent values in groups of four on medium programs. Near
     * the fetch budget, alternate pairs of ties to limit extra moves. */
    unsigned bank_mask = q->n > FETCH_WORDS && q->n <= FETCH_WORDS * 3 / 2 ? 0xccu :
                        q->n >= 256 && q->n <= FETCH_WORDS ? 0x0fu : 0;
    /* Offline cycle search on textured programs. For each size class
     * reject any mask increasing predicted cycles, words or peak lines
     * on a calibration case. Only preference ties are affected. */
    if (p->lookups && q->n >= 128 && q->n <= FETCH_WORDS * 3 / 2)
        bank_mask = q->n < 512 ? 0x07u : q->n <= FETCH_WORDS ? 0xe9u : 0xa9u;
    qpu_asm_t a = { code, 0, cap, -1, -1, 0 };
    q->reuse = q->n >= 512;
    if (!allocate(q, peak, bank_mask)) return 0;
    emit(q, &a, false);
    if (bank_mask && a.n > cap) {
        a = (qpu_asm_t){ code, 0, cap, -1, -1, 0 };
        if (!allocate(q, peak, 0)) return 0;
        emit(q, &a, false);
    }
    return a.n;
}

/* Scheduling the QPU words is quadratic and cannot yield mid-block.
 * The inline packer has private scratch in this translation unit: the
 * driver can still build a different pipeline on core 0. The compiler
 * thread owns the code buffer until the background unit has returned. */
#if !__STDC_HOSTED__
typedef struct { u64 *code; u32 n; } pack_job_t;
static void pack_unit(void *arg, int index, int core)
{
    if (index) return;
    pack_job_t *job = arg;
    job->n = v3d_qpu_pack_program(job->code, job->n);
}
#endif

static u32 pack_code(u64 *code, u32 n, bool background)
{
#if !__STDC_HOSTED__
    if (background && n >= 256) {
        pack_job_t job = { code, n };
        cz_parallel_for(2, pack_unit, &job);
        return compact_tlb_tail(code, job.n, true);
    }
#else
    (void)background;
#endif
    return compact_tlb_tail(code, cz_v3d_pack(code, n), true);
}

/* Lower the budget to the first multiple of four that actually changes
 * the emitted IR. Retrying 24,20,16,12 for ten hoisted values is identical. */
static i32 fewer_constants(const qc_t *q)
{
    return q->hoisted ? (q->hoisted - 1) & ~3 : -1;
}

bool sl_qpu_build(sl_prog_t *p, tgl_error_t *err, bool background)
{
    enum { MOST = 24 };
    /* what is done outside of the pixel needs registers: less and less of it */
    static const struct { u8 frame, loops, most; } steps[] = { { 48, 1, 8 }, { 32, 1, 8 }, { 20, 1, 4 }, { 20, 0, 4 }, { 10, 0, 0 }, { 0, 0, 0 } };
    const u32 room = p->nraw + SL_MAX_INPUTS + MOST + ROUND;
    qc_t q = { .k = p->k };
    q.s = cz_malloc(room * sizeof(*q.s));
    q.f = cz_malloc(room * sizeof(*q.f));
    q.v = cz_malloc((p->nv + MOST + ROUND) * sizeof(*q.v));
    p->code = cz_malloc(MAX_WORDS * sizeof(u64));
    bool ok = false;
    i32 peak = 0;
    u32 n = 0, at = 0;
    err->line = err->col = 0;
    if (!q.s || !q.f || !q.v || !p->code) strlcpy(err->msg, "out of memory", sizeof(err->msg));
    else {
        bool memory = true;
        for (u32 k = 0; !ok && memory && k < CZ_ARRAY_SIZE(steps); k++) {
          if (!(memory = sl_tidy(p, steps[k].frame, steps[k].loops))) break;
          at = k;
          for (i32 most = MOST; !ok && most >= steps[k].most; most = fewer_constants(&q)) ok = (n = build(&q, p, p->lookups != 0, most, p->code, MAX_WORDS, &peak)) != 0;
        }
        if (!memory) strlcpy(err->msg, "out of memory", sizeof(err->msg));
        else if (ok && p->cost > SL_MAX_COST) {
            snprintf(err->msg, sizeof(err->msg), "too slow: up to %u instructions for a pixel, %u are allowed; fewer loop rounds", (unsigned)p->cost, SL_MAX_COST);
            ok = false;
        } else if (!ok) snprintf(err->msg, sizeof(err->msg), "too many values at the same time (%d registers): fewer variables, or compute them again", 62);
        else {
            ok = n <= MAX_WORDS;
            p->words = ok ? pack_code(p->code, n, background) : 0;
            if (!ok) snprintf(err->msg, sizeof(err->msg), "too long: more than %u instructions; fewer calls, or a loop", (unsigned)MAX_WORDS);
        }
        /* The same for the screen, which keeps 5 or 6 bits of a colour: no
         * rounding to bytes.  Same inputs and lookups; without it the other
         * program draws the screen too. */
        u64 *plain = ok && p->lookups ? cz_malloc(MAX_WORDS * sizeof(u64)) : NULL;
        if (plain) {
            n = 0;
            for (i32 most = MOST; !n && most >= steps[at].most; most = fewer_constants(&q)) n = build(&q, p, false, most, plain, MAX_WORDS, &peak);
            if (n && n <= MAX_WORDS && (p->plain = cz_malloc((n = pack_code(plain, n, background)) * sizeof(u64)))) {
                memcpy(p->plain, plain, n * sizeof(u64));
                p->plain_words = n;
            }
            cz_free(plain);
        }
    }
    cz_free(q.s);
    cz_free(q.f);
    cz_free(q.v);
    return ok;
}
