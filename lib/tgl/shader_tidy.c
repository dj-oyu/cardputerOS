/* The operations of a shader, rearranged so that a pixel has less to do:
 *
 *   What depends on the time and the uniforms only (the place of a ball, the
 *   sine of an angle) is computed once for a frame, on the CPU, and comes in
 *   as one more uniform.
 *   What stays the same in all rounds of a loop moves in front of it.
 *
 * Both make values live longer, and there are 62 registers: sl_qpu() asks for
 * less when they do not fit.  No operation can fail, so doing one that a
 * branch would have skipped is harmless. */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <string.h>
#include "shader.h"
#if !__STDC_HOSTED__ && !defined(CZ_USER_LIB)
#include <cz/board.h>
#endif

enum { DEEP = 64, MAX_PRE = 512, MAX_OWN = 48, NONE = -1 };

int sl_reads(const sl_ins_t *s, i32 r[3])
{
    r[0] = s->a; r[1] = s->b; r[2] = s->c;
    switch (s->op) {
    case SL_NOP: case SL_UNIF: case SL_VARY: case SL_LOOP: case SL_ENDSKIP: return 0;
    case SL_UTOF: case SL_DERIV: case SL_MOV: case SL_FTOI: case SL_ITOF: case SL_RCP: case SL_RSQ: case SL_EXP2: case SL_LOG2: case SL_BYTE: case SL_ALPHA: case SL_ENDLOOP: case SL_SKIP: return 1;
    case SL_CUBE: case SL_SEL: case SL_COLOR: return 3;
    default: return 2;
    }
}

static bool pure(const sl_ins_t *s) { return s->op >= SL_FADD && s->op <= SL_SEL; }

static u32 cost_of(const sl_ins_t *s)
{
    return s->op == SL_SEL ? 2 : s->op == SL_LOOP || s->op == SL_ENDSKIP || s->op == SL_NOP ? 0 : s->op == SL_ENDLOOP || s->op == SL_SKIP ? 5 : (s->op == SL_TEX || s->op == SL_CUBE) ? 8 : s->op >= SL_RCP && s->op <= SL_LOG2 ? 2 : 1;
}

u32 sl_cost(const sl_ins_t *s, i32 n)
{
    u64 sum = 0, k = 1, stack[DEEP];
    int d = 0;
    for (i32 i = 0; i < n; i++) {
        if (!(i & 127)) cz_yield();
        if (s[i].op == SL_LOOP) { stack[d++] = k; k = CZ_MIN(k * (u64)s[i].c, 1u << 24); }
        sum += k * cost_of(&s[i]);
        if (s[i].op == SL_ENDLOOP) k = stack[--d];
    }
    return (u32)CZ_MIN(sum, 0xffffffffull);
}

bool sl_sweep(sl_ins_t *ins, i32 *count, i32 nv)
{
    const i32 all = *count;
    u8 *live = cz_calloc((size_t)nv + (size_t)all + 1, 1), *keep = live ? live + nv : NULL;
    if (!live) return false;
    for (bool more = true; more;) {
        more = false;
        i32 open[DEEP], d = 0;                  /* the ends of the regions     */
        bool used[DEEP];
        for (i32 i = all - 1; i >= 0; i--) {
            if (!(i & 127)) cz_yield();
            const sl_ins_t *s = &ins[i];
            bool on = keep[i] || s->op == SL_COLOR || s->op == SL_ALPHA || s->op == SL_VARY || (s->d >= 0 && live[s->d]);
            if (s->op == SL_ENDLOOP || s->op == SL_ENDSKIP) {
                open[d] = i;
                used[d++] = keep[i];
            } else if (s->op == SL_LOOP || s->op == SL_SKIP) {
                on = used[--d];
                if (on && !keep[open[d]]) { keep[open[d]] = 1; more = true; }
                if (on && d) used[d - 1] = true;
            } else if (on && d) used[d - 1] = true;
            if (!on || keep[i] == 2) continue;
            keep[i] = 2;
            more = true;
        }
        for (i32 i = 0; i < all; i++) if (keep[i]) {
            i32 r[3];
            for (int k = 0, m = sl_reads(&ins[i], r); k < m; k++) if (r[k] >= 0 && !live[r[k]]) { live[r[k]] = 1; more = true; }
        }
    }
    i32 n = 0, open[DEEP], d = 0;
    for (i32 i = 0; i < all; i++) if (keep[i]) {
        ins[n] = ins[i];
        if (ins[n].op == SL_LOOP || ins[n].op == SL_SKIP) open[d++] = n;    /* the two ends know each other */
        if (ins[n].op == SL_ENDLOOP || ins[n].op == SL_ENDSKIP) { ins[n].b = open[--d]; ins[open[d]].b = n; }
        n++;
    }
    *count = n;
    cz_free(live);
    return true;
}

typedef struct {
    i32 rep;                        /* of the frame's values: the first equal one */
    i32 last;                       /* where it is written last                */
    u32 uses;
    u32 cone;                       /* operations behind it                    */
    u64 gain;
    i16 pre;                        /* its place in p->pre, or NONE            */
    u8  defs, frame, own;           /* own: comes in as a uniform              */
} val_t;

static i32 rep_of(const val_t *v, i32 r) { return r >= 0 && v[r].frame ? v[r].rep : r; }

/* Copies what value r (a frame's) is made of to p->pre; the operand for it. */
static i32 precede(sl_prog_t *p, val_t *v, const i32 *at, i32 r)
{
    if (r < 0) return r;
    r = v[r].rep;
    const sl_ins_t *s = &p->raw[at[r]];
    if (s->op == SL_UNIF) return SL_PRE_INPUT + s->a;
    if (v[r].pre != NONE) return v[r].pre;
    i32 o[3], q[3] = { 0, 0, 0 };
    const int m = sl_reads(s, o);
    for (int j = 0; j < m; j++) q[j] = precede(p, v, at, o[j]);
    p->pre[p->npre] = (sl_ins_t){ .op = s->op, .cc = s->cc, .a = q[0], .b = q[1], .c = q[2] };
    return v[r].pre = (i16)p->npre++;
}

/* From the start of a chain to its end there may be thousands of operations;
 * only chains that fit into p->pre are taken. */
static i32 frame_values(sl_prog_t *p, val_t *v, i32 *at, i32 most, sl_ins_t *to)
{
    const i32 n = (i32)p->nraw;
    u64 w = 1, stack[DEEP];
    i32 d = 0, nf = 0, *f = cz_malloc((size_t)n * sizeof(*f));
    if (!f) return NONE;
    for (i32 i = 0; i < n; i++) if (p->raw[i].d >= 0) { v[p->raw[i].d].defs++; at[p->raw[i].d] = i; }
    for (i32 i = 0; i < n; i++) {
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &p->raw[i];
        i32 r[3];
        const int m = sl_reads(s, r);
        if (s->op == SL_UNIF) { v[s->d].frame = 1; v[s->d].rep = s->d; }
        if (!pure(s) || v[s->d].defs != 1) continue;
        bool all = true;
        u64 cone = cost_of(s);
        i32 depth = 0;
        for (int j = 0; j < m; j++) if (r[j] >= 0) { all &= v[r[j]].frame; cone += v[r[j]].cone; depth = CZ_MAX(depth, v[r[j]].last); }
        if (!all || cone > MAX_PRE / 2 || depth >= DEEP) continue;      /* last: here how deep the chain is */
        val_t *q = &v[s->d];
        q->frame = 1;
        q->cone = (u32)cone;
        q->last = depth + 1;
        q->rep = s->d;
        for (i32 k = 0; k < nf; k++) {
            const sl_ins_t *t = &p->raw[f[k]];
            i32 o[3];
            if (t->op != s->op || t->cc != s->cc) continue;
            sl_reads(t, o);
            bool same = true;
            for (int j = 0; j < m; j++) same &= rep_of(v, o[j]) == rep_of(v, r[j]);
            if (same) { q->rep = t->d; break; }
        }
        if (q->rep == s->d) f[nf++] = i;
    }
    for (i32 i = 0; i < n; i++) {               /* read by one that is not the frame's */
        if (!(i & 127)) cz_yield();
        const sl_ins_t *s = &p->raw[i];
        i32 r[3];
        const int m = sl_reads(s, r);
        for (int j = 0; j < m; ++j) if (r[j] >= 0) ++v[r[j]].uses;
        if (s->op == SL_LOOP) { stack[d++] = w; w = CZ_MIN(w * (u64)s->c, 1u << 20); }
        if (s->d < 0 || !v[s->d].frame)
            for (int j = 0; j < m; j++) if (r[j] >= 0 && v[r[j]].cone && v[r[j]].frame) v[v[r[j]].rep].gain += w * v[r[j]].cone;
        if (s->op == SL_ENDLOOP) w = stack[--d];
    }
    i32 out = 0, i = 0;
    for (; i < n && (p->raw[i].op == SL_VARY || p->raw[i].op == SL_UNIF); i++) to[out++] = p->raw[i];
    p->npre = p->nown = 0;
    for (i32 got = 0; got < CZ_MIN(most, MAX_OWN); got++) {
        i32 best = NONE;
        for (i32 k = 0; k < nf; k++) {
            const i32 x = p->raw[f[k]].d;
            if (!v[x].own && v[x].gain > 2 && (best < 0 || v[x].gain > v[best].gain)) best = x;
        }
        if (best < 0) break;
        v[best].own = 1;
        if (p->npre + v[best].cone > MAX_PRE) continue;
        p->own[p->nown] = (u16)precede(p, v, at, best);
        v[best].own = 2;
        to[out++] = (sl_ins_t){ .op = SL_UNIF, .d = best, .a = SL_U_OWN + (i32)p->nown++ };
    }
    /* A one-op transform falls below the usual threshold. If it consumes
     * the last use of a uniform, the new result replaces that FIFO word
     * rather than increasing the live input set. Keep the original QPU
     * rounding on these extra operations, even if another pre expression
     * uses an ordinary CPU-rounded copy of the same intermediate. */
    for (i32 k = 0; k < nf && (i32)p->nown < CZ_MIN(most, MAX_OWN) && p->npre < MAX_PRE; ++k) {
        const sl_ins_t *s = &p->raw[f[k]];
        val_t *q = &v[s->d];
        if (q->own || !q->gain || q->cone != 1 ||
            (s->op != SL_FADD && s->op != SL_FSUB && s->op != SL_FMUL)) continue;
        if ((s->a < 0 || v[s->a].uses != 1) && (s->b < 0 || v[s->b].uses != 1)) continue;
        /* A cone of one has only literal and SL_UNIF operands. */
        const i32 x = s->a < 0 ? s->a : SL_PRE_INPUT + p->raw[at[s->a]].a;
        const i32 y = s->b < 0 ? s->b : SL_PRE_INPUT + p->raw[at[s->b]].a;
        p->own[p->nown] = (u16)p->npre;
        p->pre[p->npre++] = (sl_ins_t){ .op = s->op, .closed = 1, .a = x, .b = y };
        q->own = 2;
        to[out++] = (sl_ins_t){ .op = SL_UNIF, .d = s->d, .a = SL_U_OWN + (i32)p->nown++ };
    }
    for (; i < n; i++) {
        sl_ins_t s = p->raw[i];
        i32 r[3];
        const int m = sl_reads(&s, r);
        if (s.d >= 0 && v[s.d].frame && v[v[s.d].rep].own == 2) continue;
        for (int j = 0; j < m; j++) if (r[j] >= 0 && v[r[j]].frame && v[v[r[j]].rep].own == 2) r[j] = v[r[j]].rep;
        if (m > 0) s.a = r[0];
        if (m > 1) s.b = r[1];
        if (m > 2) s.c = r[2];
        to[out++] = s;
    }
    cz_free(f);
    return out;
}

/* Every operation goes in front of the outermost loop that does not change
 * what it reads. */
static i32 out_of_loops(const sl_ins_t *s, i32 n, i32 nv, val_t *v, sl_ins_t *to)
{
    i32 *goal = cz_malloc(((size_t)n + (size_t)nv) * sizeof(*goal)), *is = goal + n;    /* is: the equal one that moved before */
    if (!goal) return NONE;
    for (i32 i = 0; i < nv; i++) { v[i].last = -1; v[i].defs = 0; is[i] = i; }
    for (i32 i = 0; i < n; i++) if (s[i].d >= 0) { v[s[i].d].last = i; v[s[i].d].defs++; }
    i32 loops[DEEP], d = 0, out = 0;
    sl_ins_t *q = cz_malloc((size_t)n * sizeof(*q));
    if (!q) { cz_free(goal); return NONE; }
    for (i32 i = 0; i < n; i++) {
        if (!(i & 127)) cz_yield();
        i32 r[3];
        q[i] = s[i];
        goal[i] = NONE;
        const int m = sl_reads(&s[i], r);
        for (int j = 0; j < m; j++) if (r[j] >= 0) r[j] = is[r[j]];
        if (m > 0) q[i].a = r[0];
        if (m > 1) q[i].b = r[1];
        if (m > 2) q[i].c = r[2];
        if (s[i].op == SL_LOOP) loops[d++] = i;
        if (s[i].op == SL_ENDLOOP) d--;
        if (!d || !pure(&s[i]) || v[s[i].d].defs != 1) continue;
        i32 k = d;                              /* loops it stays in          */
        for (; k > 0; k--) {
            bool fixed = true;
            for (int j = 0; j < m; j++) fixed &= r[j] < 0 || v[r[j]].last < loops[k - 1];
            if (!fixed) break;
        }
        if (k == d) continue;
        goal[i] = loops[k];
        v[s[i].d].last = loops[k] - 1;
        for (i32 j = loops[k] + 1; j < i; j++)
            if (goal[j] == loops[k] && q[j].op == q[i].op && q[j].cc == q[i].cc && q[j].a == q[i].a && (m < 2 || q[j].b == q[i].b) && (m < 3 || q[j].c == q[i].c)) {
                is[s[i].d] = q[j].d;
                goal[i] = NONE;
                q[i].op = SL_NOP;
                q[i].d = NONE;
                break;
            }
    }
    /* a value read before its equal one was found (by a phi's second round) keeps its name: only later reads were renamed */
    for (i32 i = 0; i < n; i++) {
        if (!(i & 127)) cz_yield();
        if (q[i].op == SL_LOOP) for (i32 j = i + 1; j < n; j++) if (goal[j] == i) to[out++] = q[j];
        if (goal[i] == NONE && q[i].op != SL_NOP) to[out++] = q[i];
    }
    cz_free(q);
    cz_free(goal);
    return out;
}

/* A TMU result lives in r4 only until the next lookup or SFU operation.
 * Share its already unpacked components, never the packed value itself.
 * A missing channel, or one written directly to a phi, keeps both reads. */
static bool share_tex(const sl_ins_t *s, i32 n, i32 first, i32 next, val_t *v)
{
    i32 channel[4] = { NONE, NONE, NONE, NONE };
    for (i32 j = first + 1; j < n && s[j].op == SL_BYTE && s[j].a == s[first].d; j++)
        if (v[s[j].d].defs == 1) channel[s[j].cc] = s[j].d;
    i32 end = next + 1;
    while (end < n && s[end].op == SL_BYTE && s[end].a == s[next].d) {
        if (v[s[end].d].defs != 1 || channel[s[end].cc] < 0) return false;
        end++;
    }
    for (i32 j = next + 1; j < end; j++) v[s[j].d].rep = channel[s[j].cc];
    return end > next + 1;
}

/* Revisit expressions after hoisting and dead-code removal. The parser's
 * short search cannot see through aliases or across long straight blocks.
 * Only redirect single-definition values. Keep the original operations for
 * sl_sweep to remove, and retry without sharing if live ranges grow too far. */
static void share_values(sl_ins_t *s, i32 n, i32 nv, val_t *v)
{
    enum { BUCKETS = 256 };
    i32 head[BUCKETS] = { 0 }, start = 0;
    for (i32 i = 0; i < nv; i++) { v[i].rep = i; v[i].defs = 0; }
    for (i32 i = 0; i < n; i++) if (s[i].d >= 0 && v[s[i].d].defs < 2) v[s[i].d].defs++;
    for (i32 i = 0; i < n; i++) {
        if (!(i & 127)) cz_yield();
        sl_ins_t *p = &s[i];
        i32 r[3];
        int m = sl_reads(p, r);
        if (m > 0 && p->a >= 0) p->a = v[p->a].rep;
        if (m > 1 && p->b >= 0) p->b = v[p->b].rep;
        if (m > 2 && p->c >= 0) p->c = v[p->c].rep;
        if ((p->op >= SL_LOOP && p->op <= SL_ENDSKIP) || (p->d >= 0 && v[p->d].defs != 1)) {
            start = i + 1;
            continue;
        }
        if ((!pure(p) && p->op != SL_TEX) || p->op == SL_BYTE) continue;
        u32 key = ((u32)p->a * 37u + (u32)p->b * 17u + (u32)p->c * 13u +
                   p->op * 7u + p->cc) % BUCKETS;
        bool found = false;
        for (i32 j = head[key] - 1; j >= start; j = v[s[j].d].last) {
            const sl_ins_t *q = &s[j];
            if (p->op != q->op || p->cc != q->cc || p->a != q->a || p->b != q->b || p->c != q->c) continue;
            if (p->op == SL_TEX) {
                if (!share_tex(s, n, j, i, v)) continue;
            } else v[p->d].rep = q->d;
            found = true;
            break;
        }
        if (!found) {
            v[p->d].last = head[key] - 1;
            head[key] = i + 1;
        }
    }
}

void sl_lists(sl_prog_t *p)
{
    p->inputs = p->lookups = 0;
    for (u32 i = 0; i < p->n; i++) {
        if (p->ins[i].op == SL_UNIF) p->input[p->inputs++] = (u8)p->ins[i].a;
        if (p->ins[i].op == SL_TEX) p->lookup[p->lookups++] = p->ins[i].cc;
    }
}

#ifdef CZ_JIT_SEARCH
/* Recompute a cheap scalar before its distant final use. Only use names
 * absent from the swept program and spare instruction storage. The original
 * expression and its final use must be in the same block. Each nonliteral
 * operand must have a single earlier definition. After the first sweep
 * rep, last and uses are scratch for definition, last and prior read. */
static i32 remat(const sl_ins_t *in, i32 n, i32 nv, val_t *v, sl_ins_t *out,
                 i32 room, i32 gap)
{
    for (i32 i = 0; i < nv; i++) v[i] = (val_t){ .last = NONE, .rep = NONE };
    for (i32 i = 0; i < n; i++) {
        i32 r[3];
        for (int j = 0, m = sl_reads(&in[i], r); j < m; j++)
            if (r[j] >= 0) v[r[j]].last = i;
        if (in[i].d >= 0) {
            val_t *x = &v[in[i].d];
            x->rep = i;
            if (x->defs < 2) x->defs++;
        }
    }
    i32 start = 0, next = 0, k = 0;
    for (i32 i = 0; i < n; i++) {
        sl_ins_t s = in[i];
        if (s.op >= SL_LOOP && s.op <= SL_ENDSKIP) start = i + 1;
        if (s.op >= SL_FADD && s.op <= SL_FMUL) {
            i32 r[3];
            for (int j = 0, m = sl_reads(&s, r); j < m && k - i < room - n; j++) {
                i32 id = r[j];
                if (id < 0 || v[id].defs != 1 || v[id].last != i ||
                    v[id].rep < start || v[id].rep >= i || !v[id].uses ||
                    i - (i32)v[id].uses < gap) continue;
                sl_ins_t copy = in[v[id].rep];
                if (copy.op < SL_FADD || copy.op > SL_FMUL) continue;
                i32 a[3];
                bool ok = true;
                for (int h = 0, l = sl_reads(&copy, a); h < l; h++)
                    if (a[h] >= 0 && (v[a[h]].defs != 1 || v[a[h]].rep >= v[id].rep)) ok = false;
                if (!ok) continue;
                while (next < nv && (v[next].defs || v[next].last >= 0)) next++;
                if (next >= nv) break;
                copy.d = next++;
                out[k++] = copy;
                if (s.a == id) s.a = copy.d;
                if (m == 2 && s.b == id) s.b = copy.d;
                break;
            }
        }
        i32 r[3];
        for (int j = 0, m = sl_reads(&in[i], r); j < m; j++)
            if (r[j] >= 0) v[r[j]].uses = (u32)i + 1;
        out[k++] = s;
    }
    return k;
}
#endif

bool sl_tidy(sl_prog_t *p, i32 frame, bool loops)
{
    const size_t room = p->nraw + MAX_OWN + 1;
    val_t *v = cz_calloc(p->nv + 1, sizeof(*v));
    i32 *at = cz_malloc((p->nv + 1) * sizeof(*at));
    sl_ins_t *a = cz_malloc(room * sizeof(*a)), *b = cz_malloc(room * sizeof(*b));
    if (!p->pre) p->pre = cz_malloc(MAX_PRE * sizeof(*p->pre));
    i32 n = NONE;
    if (v && at && a && b && p->pre) {
        for (u32 i = 0; i < p->nv; i++) v[i].pre = NONE;
        n = frame_values(p, v, at, frame, a);
        if (n >= 0 && loops) {
            n = out_of_loops(a, n, (i32)p->nv, v, b);
            sl_ins_t *t = a; a = b; b = t;
        }
        if (n >= 0 && loops) share_values(a, n, (i32)p->nv, v);
        if (n >= 0 && !sl_sweep(a, &n, (i32)p->nv)) n = NONE;
#ifdef CZ_JIT_SEARCH
        extern unsigned jit_remat;
        if (n >= 0 && jit_remat && loops) {
            i32 gap = jit_remat == 1 ? 8 : jit_remat == 2 ? 32 : 128;
            i32 count = remat(a, n, (i32)p->nv, v, b, (i32)room, gap);
            if (count > n) {
                sl_ins_t *t = a; a = b; b = t;
                n = count;
                if (!sl_sweep(a, &n, (i32)p->nv)) n = NONE;
            }
        }
#endif
    }
    if (n >= 0) {
        cz_free(p->ins);
        p->ins = a;
        a = NULL;
        p->n = (u32)n;
        sl_lists(p);
        p->cost = sl_cost(p->ins, n);
    }
    cz_free(v); cz_free(at); cz_free(a); cz_free(b);
    return n >= 0;
}

/* Match the measured VC4 arithmetic used by the shader simulator. Only
 * newly moved add/sub/mul operations (closed in pre[]) take this path. */
static u32 frame_alu(const sl_ins_t *s, u32 x, u32 y)
{
#if defined(CZ_SELFTEST_TGL)
    bool vc4 = sl_like_v3d == 1 || sl_like_v3d == 2;
#elif !__STDC_HOSTED__ && !defined(CZ_USER_LIB)
    bool vc4 = !cz_is_emulated();
#else
    bool vc4 = false;
#endif
    if (!s->closed || !vc4) return sl_alu(s->op, x, y);
    const tgl_cell_t a = { .u = x }, b = { .u = y };
    if (s->op == SL_FMUL && (!a.f || !b.f)) return 0;
    const double exact = s->op == SL_FMUL ? (double)a.f * b.f :
                         s->op == SL_FSUB ? (double)a.f - b.f : (double)a.f + b.f;
    tgl_cell_t result = { .f = (float)exact };
    if ((exact > 0 ? result.f > exact : result.f < exact) &&
        (result.u & 0x7fffffffu) < 0x7f800000u) --result.u;
    return (result.u & 0x7f800000u) ? result.u : 0;
}

void sl_inputs(const sl_prog_t *p, const u32 *u, float t, u32 frame, const sl_bind_t *bind, int w, int h, u32 *in)
{
    u32 x[MAX_PRE];
    #define GET(r) ((r) < 0 ? p->k[~(r)] : (r) >= SL_PRE_INPUT ? sl_input((u32)((r) - SL_PRE_INPUT), u, t, frame, bind, w, h) : x[r])
    for (u32 i = 0; i < p->npre; i++) {
        const sl_ins_t *s = &p->pre[i];
        x[i] = s->op == SL_SEL ? sl_cond(s->cc, GET(s->a)) ? GET(s->b) : GET(s->c) : frame_alu(s, GET(s->a), GET(s->b));
    }
    for (u32 i = 0; i < p->inputs; i++) {
        const u32 id = p->input[i];
        in[i] = id >= SL_U_OWN && id < SL_U_TIME ? x[p->own[id - SL_U_OWN]] : sl_input(id, u, t, frame, bind, w, h);
    }
    #undef GET
}
