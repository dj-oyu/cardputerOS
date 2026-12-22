/* drivers/vc/v3d_qpu_sched.h - a generic post-pass for hand-assembled QPU code.
 *
 * The assemblers emit one operation per 64-bit instruction, padded with NOPs
 * for the regfile and SFU latencies.  v3d_qpu_schedule() takes such a
 * program apart into operations and packs them again: within each straight
 * run of code (between branch targets, branches and special instructions)
 * an operation goes into the earliest instruction where
 *   - its inputs are ready (regfile 2 instructions after the write,
 *     accumulators 1, the SFU result r4 3, flags 1, a branch's flags 2,
 *     uniforms 3 after the stream moved),
 *   - it does not overtake a read of what it overwrites or another write,
 *   - the other pipe of that instruction is free and the read ports, the
 *     small immediate, the write swap and the flags agree.
 * NOPs that only waited for a latency disappear; the schedule keeps the
 * latencies by itself.  Branches (with their three delay slots), the
 * program end, signals, varyings, the TLB and packing stay as they are and
 * nothing moves across them; branch offsets are relocated.
 *
 * A plain copy (add OR x,x) goes into the mul pipe as V8MIN x,x when only
 * that one is free.
 * Nothing in it knows the program: any shader built with the qpu_asm_t
 * helpers can be passed through it.  Returns the new length, or 0 when the
 * program has something it does not understand (then dst is unchanged). */
#pragma once
#include <cz/types.h>
#include <string.h>
#include "v3d_shaders.h"

#define V3D_QS_MAX_WORDS 2048u

enum { QS_RES_RA = 0, QS_RES_RB = 32, QS_RES_ACC = 64, QS_RES_R4 = 68, QS_RES_R5 = 69,
       QS_RES_FLAGS = 70, QS_RES_UNIF = 71, QS_NRES = 72 };

enum { QS_ADD = 0, QS_MUL = 1, QS_LDI = 2, QS_FIXED = 3 };
enum { QS_ADD_OR = QPU_OP_ADD_OR, QS_MUL_V8MIN = QPU_OP_MUL_V8MIN };   /* x,x: a copy */


typedef struct {
    u8   kind;
    u8   nr, nw;
    u8   rd[5];
    u8   wr[3];
    u8   wlat[3];
    bool sf, ws, ws_matters, simm;
    bool mov;                        /* a plain copy: either pipe will do    */
    u32  op, cond, waddr, mux_a, mux_b;
    int  raddr_a, raddr_b;           /* -1: not read                        */
    u64  word;                       /* LDI / FIXED: the instruction itself  */
} qs_op_t;

typedef struct {
    bool used_add, used_mul, whole;  /* whole: an LDI or a fixed word       */
    int  raddr_a, raddr_b, ws;       /* -1: free                            */
    bool simm, sf;
    qs_op_t add, mul;
    u64  word;
} qs_slot_t;

/* The same copy in the other pipe (add OR x,x <-> mul V8MIN x,x), writing the
 * same register: ws picks the regfiles the other way round in the mul pipe. */
static inline qs_op_t qs_other_pipe(const qs_op_t *o)
{
    qs_op_t m = *o;
    m.kind = o->kind == QS_ADD ? QS_MUL : QS_ADD;
    m.op = m.kind == QS_ADD ? QS_ADD_OR : QS_MUL_V8MIN;
    m.ws = !o->ws;
    return m;
}

static inline void qs_add_rd(qs_op_t *o, int r)
{
    for (int k = 0; k < o->nr; k++)
        if (o->rd[k] == r)
            return;
    if (o->nr < 5)
        o->rd[o->nr++] = (u8)r;
}

static inline void qs_add_wr(qs_op_t *o, int r, int lat)
{
    if (o->nw < 3) {
        o->wr[o->nw] = (u8)r;
        o->wlat[o->nw++] = (u8)lat;
    }
}

/* the source behind a mux; false when it is something to leave in place */
static inline bool qs_src(qs_op_t *o, u32 mux, u32 sig, u32 raddr_a, u32 raddr_b)
{
    if (mux < 4u) { qs_add_rd(o, QS_RES_ACC + (int)mux); return true; }
    if (mux == 4u) { qs_add_rd(o, QS_RES_R4); return true; }
    if (mux == 5u) { qs_add_rd(o, QS_RES_R5); return true; }
    if (mux == 6u) {
        o->raddr_a = (int)raddr_a;
        if (raddr_a < 32u) { qs_add_rd(o, QS_RES_RA + (int)raddr_a); return true; }
        if (raddr_a == QPU_R_UNIF) {     /* reads and advances the stream    */
            qs_add_rd(o, QS_RES_UNIF);
            qs_add_wr(o, QS_RES_UNIF, 1);
            return true;
        }
        return false;
    }
    o->raddr_b = (int)raddr_b;
    if (sig == QPU_SIG_SMALL_IMM) { o->simm = true; return raddr_b < 48u; }
    if (raddr_b < 32u) { qs_add_rd(o, QS_RES_RB + (int)raddr_b); return true; }
    return false;
}

/* the destination of one pipe; false when it is something to leave in place */
static inline bool qs_dst(qs_op_t *o, bool mul, u32 waddr, bool ws, u32 cond)
{
    o->waddr = waddr;
    o->ws = ws;
    if (cond != QPU_COND_ALWAYS && cond != QPU_COND_NEVER)
        qs_add_rd(o, QS_RES_FLAGS);
    if (waddr == QPU_W_NOP || cond == QPU_COND_NEVER)
        return true;
    const bool to_a = mul ? ws : !ws;
    if (waddr < 32u) {
        if (waddr == QPU_R_PAYLOAD_W && to_a)
            return false;
        o->ws_matters = true;
        qs_add_wr(o, (to_a ? QS_RES_RA : QS_RES_RB) + (int)waddr, 2);
        return true;
    }
    if (waddr <= 35u) { qs_add_wr(o, QS_RES_ACC + (int)(waddr - 32u), 1); return true; }
    if (waddr == 40u && to_a) {          /* uniforms address                 */
        o->ws_matters = true;
        qs_add_wr(o, QS_RES_UNIF, 3);
        return true;
    }
    if (waddr >= 52u && waddr <= 55u) { qs_add_wr(o, QS_RES_R4, 3); return true; }
    return false;
}

/* Every resource an instruction left in place touches, for the latencies
 * around it (reads of everything its muxes use, writes of both pipes). */
static inline void qs_fixed_res(qs_op_t *o, u64 w)
{
    const u32 sig = (u32)(w >> 60);
    if (sig == 15u) {                    /* branch: its condition            */
        if (((w >> 52) & 15u) != 15u)
            qs_add_rd(o, QS_RES_FLAGS);
        return;
    }
    const u32 ca = (u32)(w >> 49) & 7u, cm = (u32)(w >> 46) & 7u;
    const bool ws = (w >> 44) & 1u;
    const u32 wa = (u32)(w >> 38) & 63u, wm = (u32)(w >> 32) & 63u;
    if (sig != QPU_SIG_LOAD_IMM) {
        const u32 ra = (u32)(w >> 18) & 63u, rb = (u32)(w >> 12) & 63u;
        const u32 mux[4] = { (u32)(w >> 9) & 7u, (u32)(w >> 6) & 7u,
                             (u32)(w >> 3) & 7u, (u32)w & 7u };
        const bool add_used = ((w >> 24) & 31u) != 0u, mul_used = ((w >> 29) & 7u) != 0u;
        for (int k = 0; k < 4; k++)
            if ((k < 2 && add_used) || (k >= 2 && mul_used))
                (void)qs_src(o, mux[k], sig, ra, rb);
        if (ra == 35u)                   /* a varying: C arrives in r5       */
            qs_add_wr(o, QS_RES_R5, 1);
    }
    qs_op_t t = { 0 };
    (void)qs_dst(&t, false, wa, ws, ca);
    (void)qs_dst(&t, true, wm, ws, cm);
    for (int k = 0; k < t.nr; k++) qs_add_rd(o, t.rd[k]);
    for (int k = 0; k < t.nw; k++) qs_add_wr(o, t.wr[k], t.wlat[k]);
    if ((w >> 45) & 1u)
        qs_add_wr(o, QS_RES_FLAGS, 1);
}

/* Split one instruction into its operations; returns how many (0: a NOP
 * that only waited), or -1 for one to leave in place. */
static inline int qs_decode(u64 w, qs_op_t out[2])
{
    const u32 sig = (u32)(w >> 60);
    memset(out, 0, 2 * sizeof(qs_op_t));
    out[0].raddr_a = out[0].raddr_b = out[1].raddr_a = out[1].raddr_b = -1;
    if (sig == QPU_SIG_LOAD_IMM) {
        qs_op_t *o = &out[0];
        o->kind = QS_LDI;
        o->word = w;
        if ((w >> 45) & 1u)
            return -1;
        const bool ws = (w >> 44) & 1u;
        qs_op_t t = { 0 };
        if (!qs_dst(&t, false, (u32)(w >> 38) & 63u, ws, (u32)(w >> 49) & 7u) ||
            !qs_dst(&t, true, (u32)(w >> 32) & 63u, ws, (u32)(w >> 46) & 7u))
            return -1;
        memcpy(o->rd, t.rd, sizeof(o->rd));
        memcpy(o->wr, t.wr, sizeof(o->wr));
        memcpy(o->wlat, t.wlat, sizeof(o->wlat));
        o->nr = t.nr;
        o->nw = t.nw;
        o->ws = ws;
        o->ws_matters = t.ws_matters;
        return 1;
    }
    if (sig != QPU_SIG_NONE && sig != QPU_SIG_SMALL_IMM)
        return -1;
    if (((w >> 57) & 7u) || ((w >> 56) & 1u) || ((w >> 52) & 15u))
        return -1;                       /* unpack / pack                    */
    const u32 op_add = (u32)(w >> 24) & 31u, op_mul = (u32)(w >> 29) & 7u;
    const u32 ca = (u32)(w >> 49) & 7u, cm = (u32)(w >> 46) & 7u;
    const u32 wa = (u32)(w >> 38) & 63u, wm = (u32)(w >> 32) & 63u;
    const u32 ra = (u32)(w >> 18) & 63u, rb = (u32)(w >> 12) & 63u;
    const bool ws = (w >> 44) & 1u, sf = (w >> 45) & 1u;
    if (op_add == 0u && ca != QPU_COND_NEVER && wa != QPU_W_NOP)
        return -1;                       /* a NOP that writes                */
    if (op_mul == 0u && cm != QPU_COND_NEVER && wm != QPU_W_NOP)
        return -1;
    if (sf && op_add == 0u)
        return -1;
    const u32 mxa = (u32)(w >> 3) & 7u, mxb = (u32)w & 7u;
    if (op_mul > 1u && !(op_mul == QS_MUL_V8MIN && mxa == mxb))
        return -1;                       /* FMUL, and V8MIN as a copy        */
    int n = 0;
    if (op_add != 0u) {
        qs_op_t *o = &out[n++];
        o->kind = QS_ADD;
        o->op = op_add;
        o->cond = ca;
        o->sf = sf;
        o->mux_a = (u32)(w >> 9) & 7u;
        o->mux_b = (u32)(w >> 6) & 7u;
        if (!qs_src(o, o->mux_a, sig, ra, rb) || !qs_src(o, o->mux_b, sig, ra, rb) ||
            !qs_dst(o, false, wa, ws, ca))
            return -1;
        if (sf)
            qs_add_wr(o, QS_RES_FLAGS, 1);
        o->mov = op_add == QS_ADD_OR && o->mux_a == o->mux_b && !sf;
    }
    if (op_mul != 0u) {
        qs_op_t *o = &out[n++];
        o->kind = QS_MUL;
        o->op = op_mul;
        o->cond = cm;
        o->mux_a = (u32)(w >> 3) & 7u;
        o->mux_b = (u32)w & 7u;
        if (!qs_src(o, o->mux_a, sig, ra, rb) || !qs_src(o, o->mux_b, sig, ra, rb) ||
            !qs_dst(o, true, wm, ws, cm))
            return -1;
        o->mov = op_mul == QS_MUL_V8MIN;
    }
    if (n == 0 && (ra == QPU_R_UNIF || ra == 35u || (sig != QPU_SIG_SMALL_IMM && rb >= 32u && rb != QPU_R_NOP)))
        return -1;                       /* a NOP with a read side effect    */
    if (n == 2 && out[0].raddr_a == QPU_R_UNIF && out[1].raddr_a == QPU_R_UNIF) {
        /* one uniform read shared by both pipes: keep the pair together */
        return -1;
    }
    return n;
}

static inline bool qs_fits(const qs_slot_t *s, const qs_op_t *o)
{
    if (s->whole)
        return false;
    if (o->kind == QS_LDI)
        return !s->used_add && !s->used_mul;
    if (o->kind == QS_ADD ? s->used_add : s->used_mul)
        return false;
    if (o->raddr_a >= 0 && s->raddr_a >= 0 &&
        (s->raddr_a != o->raddr_a || o->raddr_a == QPU_R_UNIF))
        return false;
    if (o->raddr_b >= 0 && s->raddr_b >= 0 && (s->raddr_b != o->raddr_b || s->simm != o->simm))
        return false;
    if (o->ws_matters && s->ws >= 0 && s->ws != (int)o->ws)
        return false;
    if (o->kind == QS_MUL && s->sf)
        return true;                     /* flags still come from the add    */
    return true;
}

static inline void qs_put(qs_slot_t *s, const qs_op_t *o)
{
    if (o->kind == QS_LDI || o->kind == QS_FIXED) {
        s->whole = true;
        s->word = o->word;
        return;
    }
    if (o->kind == QS_ADD) { s->used_add = true; s->add = *o; s->sf = o->sf; }
    else { s->used_mul = true; s->mul = *o; }
    if (o->raddr_a >= 0) s->raddr_a = o->raddr_a;
    if (o->raddr_b >= 0) { s->raddr_b = o->raddr_b; s->simm = o->simm; }
    if (o->ws_matters) s->ws = o->ws;
}

static inline u64 qs_encode(const qs_slot_t *s)
{
    if (s->whole)
        return s->word;
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(s->simm ? QPU_SIG_SMALL_IMM : QPU_SIG_NONE);
    i.ws = s->ws > 0;
    if (s->used_add) {
        i.cond_add = s->add.cond;
        i.waddr_add = s->add.waddr;
        i.op_add = s->add.op;
        i.mux_add_a = s->add.mux_a;
        i.mux_add_b = s->add.mux_b;
        i.sf = s->add.sf;
    }
    if (s->used_mul) {
        i.cond_mul = s->mul.cond;
        i.waddr_mul = s->mul.waddr;
        i.op_mul = s->mul.op;
        i.mux_mul_a = s->mul.mux_a;
        i.mux_mul_b = s->mul.mux_b;
    }
    if (s->raddr_a >= 0) i.raddr_a = (u32)s->raddr_a;
    if (s->raddr_b >= 0) i.raddr_b = (u32)s->raddr_b;
    return v3d_qpu_msf(&i);
}

typedef struct {
    qs_slot_t slot[V3D_QS_MAX_WORDS];
    u32  new_at[V3D_QS_MAX_WORDS + 1];   /* old index -> new index           */
    bool leader[V3D_QS_MAX_WORDS + 1];
    i32  ready[QS_NRES], lastw[QS_NRES], lastr[QS_NRES];
    u32  len;
} qs_state_t;

static inline bool qs_new_slot(qs_state_t *S)
{
    if (S->len >= V3D_QS_MAX_WORDS)
        return false;
    qs_slot_t *s = &S->slot[S->len++];
    memset(s, 0, sizeof(*s));
    s->raddr_a = s->raddr_b = s->ws = -1;
    return true;
}

/* the earliest instruction the operation may go into */
static inline i32 qs_earliest(const qs_state_t *S, const qs_op_t *o, i32 floor)
{
    i32 t = floor;
    for (int k = 0; k < o->nr; k++)
        if (S->ready[o->rd[k]] > t) t = S->ready[o->rd[k]];
    for (int k = 0; k < o->nw; k++) {
        const int r = o->wr[k];
        /* overwrite after the reads of the old value (flags: strictly
         * after, a condition beside the flag write would see the new ones) */
        const i32 war = S->lastr[r] + (r == QS_RES_FLAGS ? 1 : 0);
        if (war > t) t = war;
        if (S->lastw[r] + 1 > t) t = S->lastw[r] + 1;
        /* r4 and the uniforms change under readers that wait for them */
        if ((r == QS_RES_R4 || r == QS_RES_UNIF) && S->ready[r] > t) t = S->ready[r];
    }
    return t;
}

static inline void qs_commit(qs_state_t *S, const qs_op_t *o, i32 t, int flag_lat)
{
    for (int k = 0; k < o->nr; k++)
        if (t > S->lastr[o->rd[k]]) S->lastr[o->rd[k]] = t;
    for (int k = 0; k < o->nw; k++) {
        const int r = o->wr[k];
        const int lat = r == QS_RES_FLAGS ? flag_lat : o->wlat[k];
        S->lastw[r] = t;
        S->ready[r] = t + lat;
    }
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
    S.len = 0;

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

    i32 floor = 0;
    u32 fixed_left = 0;                  /* delay slots / program end tail   */
    for (u32 i = 0; i < words; i++) {
        const u64 w = code[i];
        if (S.leader[i] && (i32)S.len > floor)
            floor = (i32)S.len;
        S.new_at[i] = (u32)floor;
        if (S.leader[i])
            S.new_at[i] = (u32)S.len;

        qs_op_t ops[2];
        int n = fixed_left ? -1 : qs_decode(w, ops);
        const u32 sig = (u32)(w >> 60);
        if (n < 0) {
            /* in place: after everything before it, nothing passes it */
            qs_op_t f;
            memset(&f, 0, sizeof(f));
            f.kind = QS_FIXED;
            f.word = w;
            f.raddr_a = f.raddr_b = -1;
            qs_fixed_res(&f, w);
            i32 t = qs_earliest(&S, &f, (i32)S.len);
            if (fixed_left) t = (i32)S.len;          /* slots follow at once  */
            if (sig == 15u && ((w >> 52) & 15u) != 15u && S.lastw[QS_RES_FLAGS] + 2 > t)
                t = S.lastw[QS_RES_FLAGS] + 2;       /* flags settle for a branch */
            while ((i32)S.len <= t)
                if (!qs_new_slot(&S)) return 0u;
            S.new_at[i] = (u32)t;
            qs_put(&S.slot[t], &f);
            qs_commit(&S, &f, t, 1);
            floor = t + 1;
            if (fixed_left) fixed_left--;
            else if (sig == 15u) fixed_left = 3u;
            else if (sig == QPU_SIG_PROG_END) fixed_left = 2u;
            continue;
        }
        for (int k = 0; k < n; k++) {
            const qs_op_t *o = &ops[k];
            const qs_op_t alt = qs_other_pipe(o);
            i32 t = qs_earliest(&S, o, floor);
            for (;; t++) {
                while ((i32)S.len <= t)
                    if (!qs_new_slot(&S)) return 0u;
                if (qs_fits(&S.slot[t], o))
                    break;
                if (o->mov && qs_fits(&S.slot[t], &alt)) {
                    o = &alt;            /* a copy goes where a pipe is free */
                    break;
                }
            }
            qs_put(&S.slot[t], o);
            qs_commit(&S, o, t, 1);
        }
    }
    if (S.leader[words])
        S.new_at[words] = S.len;

    /* relocate the branches and write the program back */
    static u64 out[V3D_QS_MAX_WORDS];
    for (u32 t = 0; t < S.len; t++)
        out[t] = qs_encode(&S.slot[t]);
    for (u32 i = 0; i < words; i++) {
        if ((code[i] >> 60) != 15u)
            continue;
        const u32 nb = S.new_at[i];
        const i32 tgt = (i32)i + 4 + (i32)(u32)code[i] / 8;
        const i32 rel = ((i32)S.new_at[tgt] - (i32)(nb + 4u)) * 8;
        out[nb] = (out[nb] & ~0xffffffffull) | (u64)(u32)rel;
    }
    memcpy(code, out, S.len * sizeof(u64));
    return S.len;
}
