/* drivers/vc/v3d_qpu_sched.h - a generic post-pass that packs QPU code.
 *
 * A QPU instruction can start an add and a multiply.  The assemblers emit one
 * operation per 64-bit instruction, padded with NOPs for the latencies.
 * v3d_qpu_schedule() takes such a program apart into operations and packs
 * them again.  Within each straight run of code (between branch targets,
 * branches and the program end) it builds the dependences:
 *   - a value is read 1 instruction after an accumulator write, 2 after a
 *     regfile write, 3 after an SFU start (r4), a uniforms seek or a VPM read
 *     setup; the flags 1 after, by a branch 2 after,
 *   - a write may share the instruction with the last read of the old value
 *     (the flags: one later),
 *   - uniforms, varyings, VPM rows and TLB accesses keep their order; VPM rows
 *     are written after the reads before them (inputs and outputs overlap),
 *   - TMU0 T/S writes consume uniforms in order. Start the lookup early
 *     and prefetch one independent successor across a TMU result,
 *   - a varying read leaves C in r5 for the next instruction on,
 *   - the colour packs 8a..8d write one byte of r2 each, in any order,
 *   - TLB accesses overtake nothing, so the scoreboard is held briefly, and
 *     stay out of the first two instructions.
 * Then it fills instruction after instruction with the operation that has the
 * longest chain behind it, as far as the pipes, the read ports, the signal,
 * the write swap, the pack field and the one peripheral access per
 * instruction allow.  Use the shortest of the candidate schedules.
 *
 * Also done on the way:
 *   - a copy (add OR x,x) may use the mul pipe as V8MIN x,x and back,
 *   - a uniform or varying read may use either read port,
 *   - a load immediate a small immediate can express becomes such a copy,
 *   - a "wait for scoreboard" moves onto the first TLB access,
 *   - NOPs in a branch's delay slots are filled with what came before it.
 * The program end with its two delay slots stays as it is, and a TLB access
 * is never put into it.  Instructions it does not understand stay in place and
 * nothing moves across them; branch offsets are relocated.
 *
 * Nothing in it knows the program.  Returns the new length, or 0 when the
 * program cannot be handled (then code is unchanged).  The rules are from the
 * VideoCore IV reference guide, "Summary of Instruction Restrictions". */
#pragma once
#include <cz/types.h>
#include <string.h>
#include "v3d_shaders.h"

#define V3D_QS_MAX_WORDS 4096u               /* that of CZ_V3D_USER_MAX_WORDS */

/* r2 is four resources, one per byte lane: QS_R2A (= QS_ACC + 2), QS_R2B.. */
enum { QS_RA = 0, QS_RB = 32, QS_ACC = 64, QS_R4 = 68, QS_R5 = 69, QS_FLAGS = 70,
       QS_UNIF = 71, QS_VARY = 72, QS_VPMR = 73, QS_VPMW = 74, QS_VWSET = 75, QS_TLB = 76,
       QS_R2B = 77, QS_NRES = 80 };
enum { QS_ADD = 0, QS_MUL = 1, QS_LDI = 2 };
enum { QS_PERIPH_SEEK = 1, QS_PERIPH_VRSET = 2 };
enum { QS_TMU0_S = 56, QS_TMU0_T = 57, QS_LOAD_TMU0 = 10 };

typedef struct { u64 lo, hi; } qs_set_t;             /* a set of resources    */

typedef struct {
    u8   kind, slow;                 /* slow: QS_PERIPH_*, latency 3          */
    bool sf, ws, ws_matters, simm, mov, periph, tlb, sbwait, pm;
    u8   op, cond, waddr, mux_a, mux_b, pack;
    i8   raddr_a, raddr_b;           /* -1: not read                          */
    qs_set_t rd, wr;
    u64  word;                       /* LDI: the instruction itself           */
} qs_op_t;

typedef struct {
    bool whole, used[2], simm, periph, sbwait;
    int  raddr_a, raddr_b, ws;       /* -1: free                              */
    qs_op_t op[2];
    u64  word;                       /* whole: an LDI or a word left in place */
    bool fixed;
} qs_slot_t;

static inline void qs_add(qs_set_t *s, int r)
{
    if (r < 64) s->lo |= 1ull << r;
    else s->hi |= 1ull << (r - 64);
}
static inline bool qs_has(const qs_set_t *s, int r)
{
    return ((r < 64 ? s->lo >> r : s->hi >> (r - 64)) & 1u) != 0u;
}
static inline void qs_add_acc(qs_set_t *s, u32 n)
{
    qs_add(s, QS_ACC + (int)n);
    if (n == 2u)
        for (int k = 0; k < 3; k++) qs_add(s, QS_R2B + k);
}

#define QS_BIT(r) (1ull << ((r) - 64))

/* instructions between a write by `w` and a use of what is in lo/hi */
static inline i32 qs_latency(const qs_op_t *w, u64 lo, u64 hi)
{
    if (hi & QS_BIT(QS_R4)) return 3;
    if ((hi & (QS_BIT(QS_UNIF) | QS_BIT(QS_VPMR))) && w->slow) return 3;
    return lo ? 2 : 1;
}

/* how far `b` must come after `a`, which is before it; -1: independent */
static inline i32 qs_edge(const qs_op_t *a, const qs_op_t *b)
{
    i32 d = b->tlb ? 0 : -1;
    const u64 rl = a->wr.lo & b->rd.lo, rh = a->wr.hi & b->rd.hi;
    if (rl | rh) d = qs_latency(a, rl, rh);
    const u64 ol = a->wr.lo & b->wr.lo, oh = a->wr.hi & b->wr.hi;
    if (ol | oh) {
        const i32 w = qs_latency(a, 0, oh);
        if (w > d) d = w;
    }
    const u64 wl = a->rd.lo & b->wr.lo, wh = a->rd.hi & b->wr.hi;
    if (wl | wh) {
        const i32 w = (wh & (QS_BIT(QS_FLAGS) | QS_BIT(QS_VPMW))) ? 1 : 0;
        if (w > d) d = w;
    }
    return d;
}

/* ---- taking instructions apart ---------------------------------------------- */
/* the source behind a mux; false when it is something to leave in place */
static inline bool qs_src(qs_op_t *o, u32 mux, u32 sig, u32 raddr_a, u32 raddr_b)
{
    if (mux < 4u) { qs_add_acc(&o->rd, mux); return true; }
    if (mux < 6u) { qs_add(&o->rd, mux == 4u ? QS_R4 : QS_R5); return true; }
    const bool b = mux == 7u;
    const u32 r = b ? raddr_b : raddr_a;
    if (b) o->raddr_b = (i8)r;
    else o->raddr_a = (i8)r;
    if (b && sig == QPU_SIG_SMALL_IMM) { o->simm = true; return r < 48u; }
    if (r < 32u) { qs_add(&o->rd, (b ? QS_RB : QS_RA) + (int)r); return true; }
    if (r == QPU_R_UNIF) {               /* reads and advances the stream      */
        qs_add(&o->rd, QS_UNIF);
        qs_add(&o->wr, QS_UNIF);
        return true;
    }
    if (r == QPU_R_VARY) {               /* and C arrives in r5                */
        qs_add(&o->rd, QS_VARY);
        qs_add(&o->wr, QS_VARY);
        qs_add(&o->wr, QS_R5);
        return true;
    }
    if (r == 48u) {                      /* the next VPM row                   */
        qs_add(&o->rd, QS_VPMR);
        qs_add(&o->wr, QS_VPMR);
        qs_add(&o->rd, QS_VPMW);
        o->periph = true;
        return true;
    }
    return false;
}

/* the destination of one pipe; false when it is something to leave in place */
static inline bool qs_dst(qs_op_t *o, bool mul, u32 waddr, bool ws, u32 cond)
{
    o->waddr = (u8)waddr;
    o->ws = ws;
    if (cond != QPU_COND_ALWAYS && cond != QPU_COND_NEVER)
        qs_add(&o->rd, QS_FLAGS);
    if (waddr == QPU_W_NOP || cond == QPU_COND_NEVER)
        return true;
    const bool to_a = mul ? ws : !ws;
    if (waddr < 32u) {
        if (waddr == QPU_R_PAYLOAD_W)
            return false;
        o->ws_matters = true;
        qs_add(&o->wr, (to_a ? QS_RA : QS_RB) + (int)waddr);
        return true;
    }
    if (waddr <= 35u) { qs_add_acc(&o->wr, waddr - 32u); return true; }
    if (waddr == 40u && to_a) {          /* uniforms address                   */
        o->ws_matters = true;
        o->slow = QS_PERIPH_SEEK;
        qs_add(&o->wr, QS_UNIF);
        return true;
    }
    if (waddr == 48u) {                  /* the next VPM row                   */
        o->periph = true;
        qs_add(&o->rd, QS_VWSET);
        qs_add(&o->wr, QS_VPMW);
        return true;
    }
    if (waddr == 49u) {                  /* VPM setup: A reading, B writing    */
        o->periph = o->ws_matters = true;
        if (to_a) {
            o->slow = QS_PERIPH_VRSET;
            qs_add(&o->wr, QS_VPMR);
        } else {
            qs_add(&o->wr, QS_VWSET);
        }
        return true;
    }
    if (waddr >= 44u && waddr <= 46u) {  /* TLB Z / colour                     */
        o->periph = o->tlb = true;
        qs_add(&o->rd, QS_TLB);
        qs_add(&o->wr, QS_TLB);
        return true;
    }
    if (waddr >= 52u && waddr <= 55u) {  /* SFU                                */
        o->periph = true;
        qs_add(&o->wr, QS_R4);
        return true;
    }
    if ((waddr == QS_TMU0_T || waddr == QS_TMU0_S) && !mul &&
        cond == QPU_COND_ALWAYS && !qs_has(&o->rd, QS_UNIF)) {
        /* Each coordinate consumes one texture descriptor word. Model it
         * as a FIFO read even though neither read port names the FIFO. */
        o->periph = true;
        qs_add(&o->rd, QS_UNIF);
        qs_add(&o->wr, QS_UNIF);
        return true;
    }
    return false;
}

/* Every resource an instruction left in place touches (for the latencies
 * around it).  Nothing moves across it, so this may be generous. */
static inline void qs_fixed_res(qs_op_t *o, u64 w)
{
    const u32 sig = (u32)(w >> 60);
    if (sig == 15u) {                    /* branch: its condition              */
        if (((w >> 52) & 15u) != 15u)
            qs_add(&o->rd, QS_FLAGS);
        return;
    }
    /* A fixed TMU load must wait out any preceding SFU write to r4.
     * Its own result is available next cycle, without the SFU latency. */
    if (sig == QS_LOAD_TMU0)
        qs_add(&o->rd, QS_R4);
    const bool ws = (w >> 44) & 1u;
    if (sig != QPU_SIG_LOAD_IMM) {
        const u32 ra = (u32)(w >> 18) & 63u, rb = (u32)(w >> 12) & 63u;
        for (int k = 0; k < 4; k++)
            if ((k < 2 ? (w >> 24) & 31u : (w >> 29) & 7u) != 0u)
                (void)qs_src(o, (u32)(w >> (9 - 3 * k)) & 7u, sig, ra, rb);
    }
    (void)qs_dst(o, false, (u32)(w >> 38) & 63u, ws, (u32)(w >> 49) & 7u);
    (void)qs_dst(o, true, (u32)(w >> 32) & 63u, ws, (u32)(w >> 46) & 7u);
    if ((w >> 45) & 1u)
        qs_add(&o->wr, QS_FLAGS);
}

/* the small immediate with these bits, or -1 */
static inline int qs_simm_of(u32 v)
{
    if (v < 16u) return (int)v;
    if (v >= 0xfffffff0u) return (int)(v & 31u);
    const u32 e = v >> 23;
    if ((v & 0x007fffffu) == 0u && e >= 119u && e <= 134u)      /* 2^-8 .. 2^7 */
        return e >= 127u ? (int)(e - 127u + 32u) : (int)(e - 119u + 40u);
    return -1;
}

/* Split one instruction into its operations; returns how many (0: a NOP
 * that only waited), or -1 for one to leave in place. */
static inline int qs_decode(u64 w, qs_op_t out[2])
{
    const u32 sig = (u32)(w >> 60);
    memset(out, 0, 2 * sizeof(qs_op_t));
    out[0].raddr_a = out[0].raddr_b = out[1].raddr_a = out[1].raddr_b = -1;
    const u32 ca = (u32)(w >> 49) & 7u, cm = (u32)(w >> 46) & 7u;
    const u32 wa = (u32)(w >> 38) & 63u, wm = (u32)(w >> 32) & 63u;
    const bool ws = (w >> 44) & 1u, sf = (w >> 45) & 1u;
    const u32 unpack = (u32)(w >> 57) & 7u, pack = (u32)(w >> 52) & 15u;
    const bool pm = (w >> 56) & 1u;
    if (sig == QPU_SIG_LOAD_IMM) {
        qs_op_t *o = &out[0];
        if (sf || unpack || pack || pm)
            return -1;
        const int k = qs_simm_of((u32)w);
        if (k >= 0 && (cm == QPU_COND_NEVER || wm == QPU_W_NOP)) {
            o->kind = QS_ADD;            /* a copy of a small immediate        */
            o->op = QPU_OP_ADD_OR;
            o->mux_a = o->mux_b = QPU_MUX_B;
            o->raddr_b = (i8)k;
            o->simm = o->mov = true;
            o->cond = (u8)ca;
            return qs_dst(o, false, wa, ws, ca) ? 1 : -1;
        }
        o->kind = QS_LDI;
        o->word = w;
        if (!qs_dst(o, false, wa, ws, ca) || !qs_dst(o, true, wm, ws, cm))
            return -1;
        return 1;
    }
    if ((sig != QPU_SIG_NONE && sig != QPU_SIG_SMALL_IMM) || unpack || (pack && !pm))
        return -1;
    const u32 op_add = (u32)(w >> 24) & 31u, op_mul = (u32)(w >> 29) & 7u;
    const u32 ra = (u32)(w >> 18) & 63u, rb = (u32)(w >> 12) & 63u;
    if ((op_add == 0u && ca != QPU_COND_NEVER && wa != QPU_W_NOP) ||
        (op_mul == 0u && cm != QPU_COND_NEVER && wm != QPU_W_NOP) || (sf && op_add == 0u))
        return -1;                       /* a NOP that writes                  */
    if (pack && !(op_mul && (pack == QPU_PACK_MUL_8888 ||
                             (pack >= QPU_PACK_MUL_8A && pack <= QPU_PACK_MUL_8D && wm == QPU_W_ACC2))))
        return -1;
    int n = 0;
    if (op_add != 0u) {
        qs_op_t *o = &out[n++];
        o->kind = QS_ADD;
        o->op = (u8)op_add;
        o->cond = (u8)ca;
        o->sf = sf;
        o->mux_a = (u8)((u32)(w >> 9) & 7u);
        o->mux_b = (u8)((u32)(w >> 6) & 7u);
        if (!qs_src(o, o->mux_a, sig, ra, rb) || !qs_src(o, o->mux_b, sig, ra, rb) ||
            !qs_dst(o, false, wa, ws, ca))
            return -1;
        if (sf)
            qs_add(&o->wr, QS_FLAGS);
        o->mov = op_add == QPU_OP_ADD_OR && o->mux_a == o->mux_b && !sf && !o->tlb &&
                 wa != QS_TMU0_T && wa != QS_TMU0_S;
    }
    if (op_mul != 0u) {
        qs_op_t *o = &out[n++];
        o->kind = QS_MUL;
        o->op = (u8)op_mul;
        o->cond = (u8)cm;
        o->pack = (u8)pack;
        o->pm = pack != 0u;
        o->mux_a = (u8)((u32)(w >> 3) & 7u);
        o->mux_b = (u8)((u32)w & 7u);
        if (!qs_src(o, o->mux_a, sig, ra, rb) || !qs_src(o, o->mux_b, sig, ra, rb) ||
            !qs_dst(o, true, wm, ws, cm))
            return -1;
        if (pack >= QPU_PACK_MUL_8A) {   /* one byte of r2                     */
            o->wr.hi &= ~(QS_BIT(QS_ACC + 2) | (7ull * QS_BIT(QS_R2B)));
            qs_add(&o->wr, pack == QPU_PACK_MUL_8A ? QS_ACC + 2 : QS_R2B + (int)(pack - QPU_PACK_MUL_8B));
        }
        o->mov = op_mul == QPU_OP_MUL_V8MIN && o->mux_a == o->mux_b && !o->pm && !o->tlb;
    }
    if (n == 0 && (ra == QPU_R_UNIF || ra == QPU_R_VARY || ra == 48u ||
                   (sig != QPU_SIG_SMALL_IMM && rb >= 32u && rb != QPU_R_NOP)))
        return -1;                       /* a NOP with a read side effect      */
    if (n == 2) {
        /* the pair read its inputs together: neither may see the other's result */
        const i32 ab = qs_edge(&out[0], &out[1]), ba = qs_edge(&out[1], &out[0]);
        if (ab > 0 && ba > 0)
            return -1;
        if (ab > 0) {
            const qs_op_t t = out[0];
            out[0] = out[1];
            out[1] = t;
        }
    }
    return n;
}

/* ---- filling instructions ------------------------------------------------------ */
static inline bool qs_fits(const qs_slot_t *s, const qs_op_t *o)
{
    if (s->whole)
        return false;
    if (o->kind == QS_LDI)
        return !s->used[QS_ADD] && !s->used[QS_MUL];
    if (s->used[o->kind] || (o->periph && s->periph))
        return false;
    if (o->raddr_a >= 0 && s->raddr_a >= 0 && s->raddr_a != o->raddr_a)
        return false;
    if (o->raddr_b >= 0 && s->raddr_b >= 0 && (s->raddr_b != o->raddr_b || s->simm != o->simm))
        return false;
    if ((o->simm && s->sbwait) || (o->sbwait && s->simm))
        return false;                    /* one signal                         */
    return !(o->ws_matters && s->ws >= 0 && s->ws != (int)o->ws);
}

/* Does the operation fit, as it is or in one of its other forms?  *v is the
 * form to put. */
static inline bool qs_fits_any(const qs_slot_t *s, const qs_op_t *o, qs_op_t *v)
{
    *v = *o;
    if (o->kind == QS_LDI)
        return qs_fits(s, v);
    const bool io_a = o->raddr_a == QPU_R_UNIF || o->raddr_a == QPU_R_VARY;
    const bool io_b = !o->simm && (o->raddr_b == QPU_R_UNIF || o->raddr_b == QPU_R_VARY);
    const bool flip = (io_a && o->raddr_b < 0) || (io_b && o->raddr_a < 0);
    for (int k = 0; k < 4; k++) {
        if (((k & 1) && !o->mov) || ((k & 2) && !flip))
            continue;
        *v = *o;
        if (k & 1) {                     /* the copy in the other pipe: ws     */
            v->kind = o->kind == QS_ADD ? QS_MUL : QS_ADD;   /* picks the files  */
            v->op = v->kind == QS_ADD ? QPU_OP_ADD_OR : QPU_OP_MUL_V8MIN;
            v->ws = !o->ws;              /* the other way round there          */
        }
        if (k & 2) {                     /* the stream through the other port  */
            const u8 from = io_a ? QPU_MUX_A : QPU_MUX_B, to = io_a ? QPU_MUX_B : QPU_MUX_A;
            v->raddr_a = o->raddr_b;
            v->raddr_b = o->raddr_a;
            if (v->mux_a == from) v->mux_a = to;
            if (v->mux_b == from) v->mux_b = to;
        }
        if (qs_fits(s, v))
            return true;
    }
    return false;
}

static inline void qs_put(qs_slot_t *s, const qs_op_t *o)
{
    if (o->kind == QS_LDI) {
        s->whole = true;
        s->word = o->word;
        s->op[0] = *o;
        return;
    }
    s->used[o->kind] = true;
    s->op[o->kind] = *o;
    s->periph |= o->periph;
    s->sbwait |= o->sbwait;
    s->simm |= o->simm;
    if (o->raddr_a >= 0) s->raddr_a = o->raddr_a;
    if (o->raddr_b >= 0) s->raddr_b = o->raddr_b;
    if (o->ws_matters) s->ws = o->ws;
}

static inline u64 qs_encode(const qs_slot_t *s)
{
    if (s->whole)
        return s->word;
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(s->simm ? QPU_SIG_SMALL_IMM :
                                        s->sbwait ? QPU_SIG_SB_WAIT : QPU_SIG_NONE);
    i.ws = s->ws > 0;
    if (s->used[QS_ADD]) {
        const qs_op_t *o = &s->op[QS_ADD];
        i.cond_add = o->cond;
        i.waddr_add = o->waddr;
        i.op_add = o->op;
        i.mux_add_a = o->mux_a;
        i.mux_add_b = o->mux_b;
        i.sf = o->sf;
    }
    if (s->used[QS_MUL]) {
        const qs_op_t *o = &s->op[QS_MUL];
        i.cond_mul = o->cond;
        i.waddr_mul = o->waddr;
        i.op_mul = o->op;
        i.mux_mul_a = o->mux_a;
        i.mux_mul_b = o->mux_b;
        i.pm = o->pm;
        i.pack = o->pack;
    }
    if (s->raddr_a >= 0) i.raddr_a = (u32)s->raddr_a;
    if (s->raddr_b >= 0) i.raddr_b = (u32)s->raddr_b;
    return v3d_qpu_msf(&i);
}

/* ---- one program ------------------------------------------------------------------ */
typedef struct {
    qs_slot_t slot[V3D_QS_MAX_WORDS + 8];
    u32  new_at[V3D_QS_MAX_WORDS + 1];   /* old index -> new, for branches and targets */
    bool leader[V3D_QS_MAX_WORDS + 1];
    bool compact;                        /* input exceeds the 16 KiB fetch budget */
    u32  len, floor;                     /* the run being filled starts at floor */
    /* from the runs before: when a resource may be read / was last read, written */
    i32  ready[QS_NRES], lastr[QS_NRES], lastw[QS_NRES];
    /* the current run */
    qs_op_t op[V3D_QS_MAX_WORDS];
    i32  height[V3D_QS_MAX_WORDS], start[V3D_QS_MAX_WORDS], when[V3D_QS_MAX_WORDS];
    i32  at[V3D_QS_MAX_WORDS];
    u16  offset[V3D_QS_MAX_WORDS + 1];
    u16  preds[V3D_QS_MAX_WORDS], left[V3D_QS_MAX_WORDS];
    u32  n;
    /* Only encode after every run is scheduled. Reuse that storage for
     * successor lists while trying multiple orderings of the same run. */
    union {
        u64 out[V3D_QS_MAX_WORDS + 8];
        u16 successors[4 * V3D_QS_MAX_WORDS];
    };
} qs_state_t;

static inline void qs_slot_clear(qs_slot_t *s)
{
    memset(s, 0, sizeof(*s));
    s->raddr_a = s->raddr_b = s->ws = -1;
}

/* the earliest instruction, as far as the runs before are concerned */
static inline i32 qs_earliest(const qs_state_t *S, const qs_op_t *o, i32 t)
{
    if (o->tlb && t < 2)
        t = 2;                           /* no scoreboard wait in the first two */
    for (int r = 0; r < QS_NRES; r++) {
        if (qs_has(&o->rd, r) && S->ready[r] > t)
            t = S->ready[r];
        if (qs_has(&o->wr, r)) {
            const i32 war = S->lastr[r] + (r == QS_FLAGS || r == QS_VPMW ? 1 : 0);
            if (war > t) t = war;
            if (S->lastw[r] + 1 > t) t = S->lastw[r] + 1;
            if ((r == QS_R4 || r == QS_UNIF) && S->ready[r] > t) t = S->ready[r];
        }
    }
    return t;
}

static inline void qs_commit(qs_state_t *S, const qs_op_t *o, i32 t)
{
    for (int r = 0; r < QS_NRES; r++) {
        if (qs_has(&o->rd, r) && t > S->lastr[r])
            S->lastr[r] = t;
        if (qs_has(&o->wr, r) && t >= S->lastw[r]) {
            S->lastw[r] = t;
            S->ready[r] = t + (r < 64 ? qs_latency(o, 1, 0) : qs_latency(o, 0, QS_BIT(r)));
        }
    }
}

/* Place the run's operations from S->floor on; returns its end.  rule 0: the
 * longest chain first, 1: program order first, 2: give ready multiplies
 * a one-cycle bonus and break ties in reverse order.
 * This can leave the next ADD free to pair with a multiply.
 * Rule 3 issues long-latency writes early, preferring operations with
 * constrained read ports over flexible copies at the same priority.
 * Rule 5 reverses critical-chain ties without rule 2's MUL bias.
 * Host probes 4 and 6 favor ADD or constrained reads respectively. */
static inline i32 qs_place(qs_state_t *S, int rule)
{
    const u32 n = S->n;
    memcpy(S->left, S->preds, n * sizeof(S->left[0]));
    memcpy(S->when, S->start, n * sizeof(S->when[0]));
    for (u32 i = 0; i < n; i++)
        S->at[i] = -1;
    u32 todo = n, first = 0;
    i32 t = (i32)S->floor, end = t;
    for (; todo > 0u; t++) {
        if (t >= (i32)V3D_QS_MAX_WORDS)
            return -1;
        qs_slot_t *s = &S->slot[t];
        qs_slot_clear(s);
        for (;;) {
            i32 pick = -1, priority = -1;
            qs_op_t v, pv;
            bool reverse = false;
            for (u32 i = first; i < n; i++) {
                if (S->at[i] >= 0 || S->left[i] || S->when[i] > t)
                    continue;
                i32 score = S->height[i];
                if (rule == 2 && S->op[i].kind == QS_MUL && !S->op[i].mov)
                    score += 1;
                if (rule == 3) {
                    const qs_op_t *o = &S->op[i];
                    score += qs_latency(o, o->wr.lo, o->wr.hi) - 1;
                    score = score * 4 + (o->raddr_a >= 0) + (o->raddr_b >= 0) + !o->mov;
                }
#ifdef CZ_JIT_SEARCH
                if (rule == 4 && S->op[i].kind == QS_ADD && !S->op[i].mov) score++;
                if (rule == 6) {
                    const qs_op_t *o = &S->op[i];
                    score = score * 4 + (o->raddr_a >= 0) + (o->raddr_b >= 0) + !o->mov;
                }
#endif
                if (score < priority || (score == priority && rule != 2 && rule != 5))
                    continue;
                bool swap = false;
                if (!qs_fits_any(s, &S->op[i], &v)) {
                    /* The first op committed to a pipe and a read port
                     * before its partner was known. Try its alternate
                     * encodings too, without changing dependency order. */
                    if (s->whole || s->used[0] == s->used[1] || S->op[i].kind == QS_LDI)
                        continue;
                    const qs_op_t *first_op = &s->op[s->used[1]];
                    if (!first_op->mov && !qs_has(&first_op->rd, QS_UNIF) &&
                        !qs_has(&first_op->rd, QS_VARY)) continue;
                    qs_slot_t tmp;
                    qs_slot_clear(&tmp);
                    qs_put(&tmp, &S->op[i]);
                    if (!qs_fits_any(&tmp, first_op, &v)) continue;
                    swap = true;
                }
                reverse = swap;
                pick = (i32)i;
                pv = v;
                priority = score;
                if (rule == 1)
                    break;
            }
            if (pick < 0)
                break;
            if (reverse) {
                qs_slot_clear(s);
                qs_put(s, &S->op[pick]);
            }
            qs_put(s, &pv);
            S->at[pick] = t;
            end = t + 1;
            todo--;
            while (first < n && S->at[first] >= 0)
                first++;
            if (S->offset[pick] <= CZ_ARRAY_SIZE(S->successors)) {
                for (u32 k = S->offset[pick+1]; k < S->offset[pick]; k++) {
                    const u32 edge = S->successors[k], j = edge >> 2;
                    const i32 d = (i32)(edge & 3);
                    S->left[j]--;
                    if (t + d > S->when[j]) S->when[j] = t + d;
                }
            } else for (u32 j = (u32)pick + 1u; j < n; j++) {
                const i32 d = qs_edge(&S->op[pick], &S->op[j]);
                if (d < 0)
                    continue;
                S->left[j]--;
                if (t + d > S->when[j])
                    S->when[j] = t + d;
            }
            if (s->whole || (s->used[0] && s->used[1]))
                break;
        }
    }
    return end;
}

/* Compare the size including the conditional branch and its three delay
 * slots. A shorter ALU schedule can strand the flag setter at the exit. */
static inline bool qs_delay_ok(const qs_slot_t *s, u32 d);
static inline i32 qs_branch_at(const qs_state_t *S, i32 end, i32 lo)
{
    if (end - 3 > lo) lo = end - 3;
    for (; lo < end; lo++) {
        i32 k = lo;
        while (k < end && qs_delay_ok(&S->slot[k], (u32)(k - lo))) k++;
        if (k == end) break;
    }
    return lo;
}

static inline i32 qs_cost(const qs_state_t *S, i32 end, bool branch)
{
    if (end < 0) return 0x7fffffff;
    if (!branch) return end;
    i32 lo = (i32)S->floor;
    if (S->lastw[QS_FLAGS] + 2 > lo) lo = S->lastw[QS_FLAGS] + 2;
    for (u32 i = 0; i < S->n; i++)
        if (qs_has(&S->op[i].wr, QS_FLAGS) && S->at[i] + 2 > lo)
            lo = S->at[i] + 2;
    return qs_branch_at(S, end, lo) + 4;
}

/* Break ties in packed length by exposed TMU latency. With prefetch the
 * first S feeds the next load, the second has longer to finish. Measure
 * their lead while the trial's placement is still available. Use the
 * host model's 84 cycles / 4 cycles per word. Even two full leads
 * cannot outweigh one extra word. */
static inline i32 qs_tmu_price(i32 cost, i32 lead, i32 prefetch)
{
    return 64 * cost - 2 * CZ_MIN(21, lead) - CZ_MIN(21, prefetch);
}

static inline i32 qs_price(const qs_state_t *S, i32 end, i32 cost, u32 first, u32 last)
{
#ifndef CZ_JIT_OLD_ORDER
    if (end >= 0 && first < S->n)
        return qs_tmu_price(cost, end - S->at[first], end - S->at[last]);
#endif
    return cost;
}

/* Pack the collected run and make it part of the program. */
static inline bool qs_flush(qs_state_t *S, bool conditional)
{
    const u32 n = S->n;
    if (n == 0u)
        return true;
    for (u32 i = 0; i < n; i++) {
        S->preds[i] = 0;
        S->start[i] = qs_earliest(S, &S->op[i], (i32)S->floor);
    }
    /* Height calculation visits sources backwards. Store each outgoing
     * list in [offset[i+1], offset[i]). Once full, retain the complete
     * suffix and recompute edges for the remaining dense prefix. */
    u32 count = 0;
    u32 first = n, last = n;
    S->offset[n] = 0;
    for (u32 i = n; i-- > 0u;) {
        /* Count the flag settling cycle, branch and three delay slots
         * on the critical path to a conditional exit. Encourage independent
         * work to land after the flag producer instead of before it. */
        S->height[i] = conditional && qs_has(&S->op[i].wr, QS_FLAGS) ? 6 : 1;
        /* Prioritize the S write and its entire address chain. This is
         * a scheduling preference only, never insert padding to wait. */
        if (S->op[i].waddr == QS_TMU0_S) {
            S->height[i] = 16;
            if (last == n) last = i;
            first = i;
        }
        for (u32 j = i + 1u; j < n; j++) {
            const i32 d = qs_edge(&S->op[i], &S->op[j]);
            if (d < 0)
                continue;
            S->preds[j]++;
            if (count < CZ_ARRAY_SIZE(S->successors))
                S->successors[count++] = (u16)((j << 2) | (u32)d);
            else
                count = CZ_ARRAY_SIZE(S->successors) + 1;
            if (S->height[j] + d > S->height[i])
                S->height[i] = S->height[j] + d;
        }
        S->offset[i] = (u16)count;
    }
    /* Bound compile time. Skip the extra candidate when either of the
     * first two schedules already issues two ops in every full slot. */
    const bool compact = S->compact && n >= 5 && n <= 192;
    const bool branch = compact && conditional;
    const i32 e1 = qs_place(S, 1);
    const i32 c1 = qs_cost(S, e1, branch);
    const i32 p1 = qs_price(S, e1, c1, first, last);
    const i32 e2 = n >= 6 && n <= 160 ? qs_place(S, 2) : -1;
    const i32 c2 = qs_cost(S, e2, branch);
    const i32 p2 = qs_price(S, e2, c2, first, last);
    const i32 lower = (i32)S->floor + (i32)((n + 1) / 2);
    const i32 e3 = compact && c1 > lower && c2 > lower ? qs_place(S, 3) : -1;
    const i32 c3 = qs_cost(S, e3, branch);
    const i32 p3 = qs_price(S, e3, c3, first, last);
    /* Explore critical-path ties on medium runs. Try before rule 0 so
     * we only replay a winner if it actually beats rule 0. */
    int extra = n >= 6 && n <= 384 && c1 > lower && c2 > lower && c3 > lower ? 5 : 0;
#ifdef CZ_JIT_SEARCH
    extern unsigned jit_schedule;
    if (jit_schedule) extra = jit_schedule <= 3 && n >= 3 ? 3 + (int)jit_schedule : 0;
#endif
    const i32 trial = extra ? qs_place(S, extra) : -1;
    const i32 cost = qs_price(S, trial, qs_cost(S, trial, branch), first, last);
    i32 e = qs_place(S, 0);
    const i32 c0 = qs_cost(S, e, branch);
    const i32 prices[] = { qs_price(S, e, c0, first, last), p1, p2, p3 };
    int winner = 0;
    for (int rule = 1; rule <= 3; rule++)
        if (prices[rule] < prices[winner]) winner = rule;
    if (cost < prices[winner]) winner = extra;
    if (winner) e = qs_place(S, winner);
    if (e < 0)
        return false;
    for (u32 i = 0; i < n; i++)
        qs_commit(S, &S->op[i], S->at[i]);
    S->len = (u32)e;
    S->n = 0;
    return true;
}

/* May this instruction stand in delay slot `d` of a branch?  What it writes
 * must be ready at the target, 3 - d instructions later, whatever is there. */
static inline bool qs_delay_ok(const qs_slot_t *s, u32 d)
{
    if (s->fixed || s->sbwait)
        return false;
    for (int k = 0; k < 2; k++) {
        const qs_op_t *o = &s->op[k];
        if (s->whole ? k == 1 : !s->used[k])
            continue;
        /* User shaders must finish both input FIFOs before the first
         * branch, including its three executed delay slots. */
        if (qs_has(&o->rd, QS_UNIF) || qs_has(&o->rd, QS_VARY)) return false;
        if (o->tlb || o->waddr == QS_TMU0_S || o->waddr == QS_TMU0_T ||
            qs_has(&o->wr, QS_FLAGS) || qs_latency(o, o->wr.lo, o->wr.hi) > (i32)(3u - d))
            return false;
    }
    return true;
}

static inline bool qs_is_nop(u64 w)
{
    return w == v3d_qpu_nop(QPU_SIG_NONE);
}

/* A compiler lookup is T, S, load. Move the next T/S pair in front of
 * this load if both coordinates are already available. The two writes
 * consume only the uniform FIFO. Account for unpacked r4 bytes and all
 * intervening destinations, including the second pipe. Keep result loads
 * fixed, and never cross a branch, target, or another FIFO access. */
static inline u32 qs_prefetch_pair(qs_state_t *s, const u64 *code, u32 words, u32 load)
{
    if (s->leader[load] || s->n + 2 > V3D_QS_MAX_WORDS) return 0;
    qs_op_t blocked = {0};
    qs_add(&blocked.wr, QS_R4);
    for (u32 j = load + 1; j + 2 < words && j <= load + 32; j++) {
        const u64 w = code[j];
        const u32 sig = (u32)(w >> 60);
        if (s->leader[j] || (sig != QPU_SIG_NONE && sig != QPU_SIG_SMALL_IMM &&
                             sig != QPU_SIG_LOAD_IMM)) return 0;
        if (((w >> 38) & 63u) == QS_TMU0_T) {
            if (s->leader[j+1] || s->leader[j+2] ||
                code[j+2] != v3d_qpu_nop(QS_LOAD_TMU0)) return 0;
            for (u32 k = 0; k < 2; k++) {
                qs_op_t op[2];
                if (qs_decode(code[j+k], op) != 1 || op->kind != QS_ADD ||
                    op->waddr != (k ? QS_TMU0_S : QS_TMU0_T) ||
                    op->cond != QPU_COND_ALWAYS || op->sf ||
                    (op->wr.hi != QS_BIT(QS_UNIF)) || op->wr.lo ||
                    qs_edge(&blocked, op) >= 0) return 0;
                s->op[s->n+k] = *op;
            }
            s->n += 2;
            return j;
        }
        qs_fixed_res(&blocked, w);
        if (blocked.periph || qs_has(&blocked.wr, QS_UNIF) ||
            qs_has(&blocked.wr, QS_VARY)) return 0;
    }
    return 0;
}

static inline u32 v3d_qpu_schedule(u64 *code, u32 words)
{
    static qs_state_t S;
    if (words == 0u || words > V3D_QS_MAX_WORDS)
        return 0u;
    memset(S.leader, 0, sizeof(S.leader));
    for (int r = 0; r < QS_NRES; r++) {
        S.ready[r] = 0;
        S.lastw[r] = -8;
        S.lastr[r] = -8;
    }
    S.len = S.floor = S.n = 0;
    S.compact = words > 16384u / sizeof(*code);

    /* branch targets start a run */
    for (u32 i = 0; i < words; i++) {
        if ((code[i] >> 60) != 15u)
            continue;
        const i32 rel = (i32)(u32)code[i];
        const i32 tgt = (i32)i + 4 + rel / 8;
        if (rel % 8 || tgt < 0 || tgt > (i32)words || !((code[i] >> 51) & 1u))
            return 0u;
        S.leader[tgt] = true;
    }

    u32 fixed_left = 0;                  /* delay slots / program end tail     */
    u32 moved = 0;
    i32 pending = 0;
    bool sbwait = false;                 /* waits for the next TLB access      */
    for (u32 i = 0; i < words; i++) {
        const u64 w = code[i];
        const u32 sig = (u32)(w >> 60);
        /* Count the original stream, not the two writes moved below.
         * Each pair is consumed once. Its own load can prefetch another
         * pair because the preceding result has been retired by then. */
        if (sig != 15u && ((w >> 38) & 63u) == QS_TMU0_S) pending++;
        if (moved && (i == moved || i == moved + 1)) continue;
        if (sig == QS_LOAD_TMU0) {
            if (pending == 1 && !fixed_left && !sbwait && w == v3d_qpu_nop(QS_LOAD_TMU0))
                moved = qs_prefetch_pair(&S, code, words, i);
            pending--;
        }
        if (S.leader[i]) {
            if (fixed_left || sbwait || !qs_flush(&S, false))
                return 0u;
            S.new_at[i] = S.floor = S.len;
        }
        if (!fixed_left && w == v3d_qpu_nop(QPU_SIG_SB_WAIT)) {
            sbwait = true;
            continue;
        }
        qs_op_t ops[2];
        const int n = fixed_left ? -1 : qs_decode(w, ops);
        if (n >= 0) {
            for (int k = 0; k < n; k++) {
                if (S.n >= V3D_QS_MAX_WORDS)
                    return 0u;
                if (ops[k].tlb && sbwait) {
                    ops[k].sbwait = true;
                    sbwait = false;
                }
                S.op[S.n++] = ops[k];
            }
            continue;
        }

        /* in place: after everything before it, nothing passes it */
        const bool cond = sig == 15u && ((w >> 52) & 15u) != 15u;
        if (sbwait || !qs_flush(&S, cond))
            return 0u;
        qs_op_t f;
        memset(&f, 0, sizeof(f));
        qs_fixed_res(&f, w);
        i32 t = fixed_left ? (i32)S.len : qs_earliest(&S, &f, (i32)S.len);
        if (sig == 15u) {
            /* the flags settle for one instruction before the branch reads them */
            i32 lo = (i32)S.floor;
            if (cond && S.lastw[QS_FLAGS] + 2 > lo) lo = S.lastw[QS_FLAGS] + 2;
            if (lo > t) t = lo;
            /* the last instructions of the run go into empty delay slots */
            if (i + 3u < words && qs_is_nop(code[i + 1]) && qs_is_nop(code[i + 2]) &&
                qs_is_nop(code[i + 3]) && !S.leader[i + 1] && !S.leader[i + 2] && !S.leader[i + 3]) {
                const i32 end = (i32)S.len;
                const i32 b = qs_branch_at(&S, end, lo);
                if (b < end) {
                    for (i32 k = end; k > b; k--)
                        S.slot[k] = S.slot[k - 1];
                    for (int r = 0; r < QS_NRES; r++) {      /* a bit late is safe */
                        S.ready[r]++;
                        S.lastw[r]++;
                        S.lastr[r]++;
                    }
                    qs_slot_clear(&S.slot[b]);
                    S.slot[b].whole = S.slot[b].fixed = true;
                    S.slot[b].word = w;
                    for (i32 k = end + 1; k < b + 4; k++)
                        qs_slot_clear(&S.slot[k]);
                    S.new_at[i] = (u32)b;
                    S.len = S.floor = (u32)b + 4u;
                    i += 3u;
                    continue;
                }
            }
        }
        if (t >= (i32)V3D_QS_MAX_WORDS)
            return 0u;
        for (; (i32)S.len <= t; S.len++)
            qs_slot_clear(&S.slot[S.len]);
        S.slot[t].whole = S.slot[t].fixed = true;
        S.slot[t].word = w;
        S.new_at[i] = (u32)t;
        qs_commit(&S, &f, t);
        S.floor = S.len;
        if (fixed_left) fixed_left--;
        else if (sig == 15u) fixed_left = 3u;
        else if (sig == QPU_SIG_PROG_END) fixed_left = 2u;
    }
    if (sbwait || !qs_flush(&S, false) || S.len > V3D_QS_MAX_WORDS)
        return 0u;
    if (S.leader[words])
        S.new_at[words] = S.len;

    /* relocate the branches and write the program back */
    for (u32 t = 0; t < S.len; t++)
        S.out[t] = qs_encode(&S.slot[t]);
    for (u32 i = 0; i < words; i++) {
        if ((code[i] >> 60) != 15u)
            continue;
        const u32 nb = S.new_at[i];
        const i32 tgt = (i32)i + 4 + (i32)(u32)code[i] / 8;
        const i32 rel = ((i32)S.new_at[tgt] - (i32)(nb + 4u)) * 8;
        S.out[nb] = (S.out[nb] & ~0xffffffffull) | (u64)(u32)rel;
    }
    memcpy(code, S.out, S.len * sizeof(u64));
    return S.len;
}

/* Pack a program of `n` words that has room for `cap`; the length afterwards
 * (the program as it was, when it cannot be packed or would not fit). */
static inline u32 v3d_qpu_pack_program(u64 *code, u32 n)
{
    const u32 p = v3d_qpu_schedule(code, n);
    return p ? p : n;
}

/* ---- the triangle shaders, packed --------------------------------------------------- */
static inline u32 v3d_fs_gouraud_build(u64 *dst)
{
    return v3d_qpu_pack_program(dst, v3d_fs_gouraud_emit(dst));
}

static inline u32 v3d_fs_gouraud_panel_build(u64 *dst)
{
    return v3d_qpu_pack_program(dst, v3d_fs_gouraud_panel_emit(dst));
}
