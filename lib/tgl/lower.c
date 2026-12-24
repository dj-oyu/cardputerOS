/* TinyGL sketches: stack code to register code.
 *
 * One pass per function runs the stack code on a stack of descriptions: "local
 * variable 3", "constant 2.0", "frame address 16", "temporary 1 plus 8".  An
 * instruction appears only when a value is really computed, so `a = b * 2 + c`
 * is two instructions that name their operands.  On the way:
 *   - results go straight into the variable they are assigned to;
 *   - a comparison and its jump become one instruction, and the test of a
 *     loop is repeated at its end, so a turn has one jump;
 *   - an index into an array of known place keeps its range check and drops
 *     the pointer check: the address cannot leave the sketch's memory.
 * Descriptions of locals are read late.  Everything that may write a local
 * first settles them (puts the value into a temporary). */
#include "tgl_priv.h"
#include <cz/mem.h>
#include <stdio.h>
#include <string.h>

enum { E_REG, E_CONST, E_FRAME };       /* slot + add, value, byte offset of the frame */
typedef struct {
    u8  kind;
    bool truth;                         /* 0 or 1                            */
    u32 v;
    i32 add;
    u32 room;                           /* bytes known to be valid at this address */
} ent_t;

typedef struct { u32 at, to; bool old; } fix_t;     /* a jump: to old or new index */

typedef struct {
    tgl_prog_t *p;
    const tgl_func_t *f;
    u32 cap, capk, nfix, capfix;
    u16 *lines;
    u32 pc;                             /* stack code being read             */
    u32 *map;                           /* stack code index -> register code */
    u8  *mark;                          /* J_*: jumps that lead here         */
    u8  *deep;                          /* operand stack at such a target    */
    fix_t *fix;
    ent_t st[256];
    u32 n;                              /* depth of st                       */
    u32 t0;                             /* slot of the first temporary       */
    int def;                            /* the newest instruction, if its result can go elsewhere */
    bool pointers, live, failed;        /* locals have addresses; code is reachable; out of memory */
    u16 recent[256];                    /* constants by hash                 */
} low_t;

enum { J_TARGET = 1, J_BACK = 2, J_SEEN = 4 };  /* any; from further down; one in live code */

#define W(op, x, a, b, c) ((u64)(op) | (u64)(u8)(x) << 8 | (u64)(u16)(a) << 16 | (u64)(u16)(b) << 32 | (u64)(u16)(c) << 48)
#define WI(op, x, a, imm) ((u64)(op) | (u64)(u8)(x) << 8 | (u64)(u16)(a) << 16 | (u64)(u32)(imm) << 32)
#define OP(w)  ((u32)(w) & 255u)
#define RA(w)  ((u32)((w) >> 16) & 0xffffu)
#define RB(w)  ((u32)((w) >> 32) & 0xffffu)
#define RC(w)  ((u32)((w) >> 48))

static u32 out(low_t *l, u64 w)
{
    tgl_prog_t *p = l->p;
    if (p->nins == l->cap) {
        const u32 cap = l->cap ? l->cap * 2 : 256;
        u64 *a = cz_realloc(p->ins, (size_t)cap * 8);
        if (a) p->ins = a;
        u16 *b = a ? cz_realloc(l->lines, (size_t)cap * 2) : NULL;
        if (b) l->lines = b;
        if (!a || !b) { l->failed = true; p->nins = 0; if (!l->cap) return 0; }
        else l->cap = cap;
    }
    l->lines[p->nins] = p->lines[l->pc];
    p->ins[p->nins] = w;
    l->def = -1;
    return p->nins++;
}
/* An instruction whose field a is its result. */
static void define(low_t *l, u64 w) { const u32 at = out(l, w); l->def = (int)at; }

/* Index of a constant, or -1 when the table is full. */
static int constant(low_t *l, u32 v)
{
    tgl_prog_t *p = l->p;
    u16 *slot = &l->recent[(v ^ v >> 8 ^ v >> 16 ^ v >> 24) & 255u];
    if (*slot < p->nk && p->k[*slot].u == v) return *slot;
    if (p->nk >= 32768u) return -1;
    if (p->nk == l->capk) {
        const u32 cap = l->capk ? l->capk * 2 : 64;
        tgl_cell_t *k = cz_realloc(p->k, cap * sizeof(*k));
        if (!k) { l->failed = true; return -1; }
        p->k = k;
        l->capk = cap;
    }
    p->k[p->nk].u = v;
    *slot = (u16)p->nk;
    return (int)p->nk++;
}

/* ---- operand stack --------------------------------------------------------------- */
#define T(l, i) ((l)->t0 + (u32)(i))
static ent_t reg_ent(u32 slot) { return (ent_t){ .kind = E_REG, .v = slot }; }

static void move(low_t *l, u32 slot, const ent_t *e)
{
    if (e->kind == E_CONST) define(l, WI(R_MOVI, 0, slot, e->v));
    else if (e->kind == E_FRAME) define(l, WI(R_LEA, 0, slot, e->v));
    else if (e->add) {
        if (e->add >= -32768 && e->add < 32768) define(l, W(R_ADDI, 0, slot, e->v, e->add));
        else {
            const int k = constant(l, (u32)e->add);
            if (k >= 0) define(l, W(R_ADDK, 0, slot, e->v, k));
            else {
                /* no room for the constant: in two steps */
                out(l, W(R_ADDI, 0, slot, e->v, (i16)e->add));
                for (i32 left = (i32)((u32)e->add - (u32)(i32)(i16)e->add); left;) {
                    const i32 step = CZ_CLAMP(left, -32768, 32767);
                    out(l, W(R_ADDI, 0, slot, slot, step));
                    left -= step;
                }
            }
        }
    } else if (e->v != slot) define(l, W(R_MOV, 0, slot, e->v, 0));
}

/* Entry i lives in its own temporary. */
static void settle(low_t *l, u32 i)
{
    ent_t *e = &l->st[i];
    if (e->kind == E_REG && e->v == T(l, i) && !e->add) return;
    move(l, T(l, i), e);
    const u32 room = e->kind == E_FRAME ? l->f->frame - CZ_MIN(e->v, l->f->frame) :
                     e->add < 0 || (u32)e->add > e->room ? 0 : e->room - (u32)e->add;
    *e = (ent_t){ .kind = E_REG, .truth = e->truth, .v = T(l, i), .room = room };
}
static void settle_all(low_t *l) { for (u32 i = 0; i < l->n; i++) settle(l, i); }
/* Before slot is written. */
static void settle_slot(low_t *l, u32 slot)
{
    for (u32 i = 0; i < l->n; i++) if (l->st[i].kind == E_REG && l->st[i].v == slot) settle(l, i);
}
/* Before memory is written through a pointer; the top `used` entries are the operands. */
static void settle_locals(low_t *l, u32 used)
{
    if (l->pointers)
        for (u32 i = 0; i + used < l->n; i++) if (l->st[i].kind == E_REG && l->st[i].v < l->t0) settle(l, i);
}
/* The slot that holds entry i. */
static u32 slot(low_t *l, u32 i)
{
    if (l->st[i].kind != E_REG || l->st[i].add) settle(l, i);
    return l->st[i].v;
}
static void push(low_t *l, ent_t e) { l->st[l->n++] = e; }
/* Is entry i the result of the newest instruction, and only that? */
static bool fresh(const low_t *l, u32 i)
{
    const ent_t *e = &l->st[i];
    if (l->def < 0 || e->kind != E_REG || e->add || e->v < l->t0 || RA(l->p->ins[l->def]) != e->v) return false;
    for (u32 k = 0; k < l->n; k++) if (k != i && l->st[k].kind == E_REG && l->st[k].v == e->v) return false;
    return true;
}

/* Local variable = top entry. */
static void set_local(low_t *l, u32 to, bool keep)
{
    const u32 i = l->n - 1;
    const ent_t e = l->st[i];
    bool busy = false;
    for (u32 k = 0; k < i; k++) busy |= l->st[k].kind == E_REG && l->st[k].v == to;
    if (!busy && fresh(l, i)) l->p->ins[l->def] = (l->p->ins[l->def] & ~0xffff0000ull) | (u64)to << 16;
    else {
        l->n--;
        settle_slot(l, to);
        move(l, to, &e);
    }
    /* what follows may not redirect this write */
    l->def = -1;
    l->n = i;
    if (!keep) return;
    push(l, e.kind == E_CONST ? e : reg_ent(to));
    l->st[i].truth = e.truth;
}

/* ---- operators -------------------------------------------------------------------- */
enum {
#define X(n, t, e) C_##n,
    TGL_CMP(X)
#undef X
    C_Z, C_NZ
};
static const u8 mirrored[] = {          /* a op b = b mirrored(op) a         */
    C_EQ, C_NE, C_GT, C_LE, C_GE, C_LT, C_GTU, C_LEU, C_GEU, C_LTU, C_EQF, C_NEF,
    C_GTF, C_NGTF, C_GEF, C_NGEF, C_LTF, C_NLTF, C_LEF, C_NLEF,
};
#define R_CMP(i)  ((u32)R_CEQ + 2u * (u32)(i))
#define R_JUMP(i) ((u32)R_JEQ + 4u * (u32)(i))

/* Register opcode of a stack operator; compare: index into TGL_CMP. */
static u32 bin_code(int op, bool *compare)
{
    *compare = false;
    switch (op) {
#define X(n, t, e) case OP_##n: return R_##n;
    TGL_BIN(X) TGL_DIV(X)
#undef X
    default: *compare = true;
    }
    switch (op) {
    case OP_EQ: return C_EQ;   case OP_NE: return C_NE;   case OP_LT: return C_LT;   case OP_GE: return C_GE;
    case OP_LE: return C_LE;   case OP_GT: return C_GT;   case OP_LTU: return C_LTU; case OP_GEU: return C_GEU;
    case OP_LEU: return C_LEU; case OP_GTU: return C_GTU; case OP_EQF: return C_EQF; case OP_NEF: return C_NEF;
    case OP_LTF: return C_LTF; case OP_LEF: return C_LEF; case OP_GTF: return C_GTF; default: return C_GEF;
    }
}

static void binary(low_t *l, int op)
{
    const u32 i = l->n - 2;
    ent_t *a = &l->st[i], *b = a + 1;
    bool compare;
    u32 code = bin_code(op, &compare);
    if (b->kind == E_CONST && (op == OP_ADD || op == OP_SUB)) {
        const u32 d = op == OP_ADD ? b->v : 0u - b->v;
        if (a->kind == E_REG) a->add = (i32)((u32)a->add + d); else a->v += d;
        a->truth = false;
        l->n--;
        return;
    }
    if (a->kind == E_CONST && b->kind != E_CONST) {
        const bool swaps = compare || op == OP_ADD || op == OP_MUL || op == OP_AND || op == OP_OR || op == OP_XOR ||
                           op == OP_ADDF || op == OP_MULF;
        const int k = op == OP_SUBF || op == OP_DIVF ? constant(l, a->v) : -1;
        if (k >= 0) {
            const u32 r = slot(l, i + 1);
            l->n = i;
            define(l, W(op == OP_SUBF ? R_RSUBFK : R_RDIVFK, 0, T(l, i), r, k));
            push(l, reg_ent(T(l, i)));
            return;
        }
        if (swaps) {
            /* the constant has no temporary, so only b may have to move */
            const u32 r = slot(l, i + 1);
            const int c = constant(l, a->v);
            if (c >= 0) {
                l->n = i;
                if (compare) code = mirrored[code];
                define(l, W((compare ? R_CMP(code) : code) + 1u, 0, T(l, i), r, c));
                push(l, reg_ent(T(l, i)));
                l->st[i].truth = compare;
                return;
            }
        }
    }
    const int k = b->kind == E_CONST ? constant(l, b->v) : -1;
    const u32 ra = slot(l, i), rb = k >= 0 ? (u32)k : slot(l, i + 1);
    l->n = i;
    define(l, W((compare ? R_CMP(code) : code) + (k >= 0), 0, T(l, i), ra, rb));
    push(l, reg_ent(T(l, i)));
    l->st[i].truth = compare;
}

static void unary(low_t *l, u32 i, u32 code)
{
    ent_t *e = &l->st[i];
    if (e->kind == E_CONST && (code == R_I2F || code == R_U2F)) {
        const tgl_cell_t v = { .f = code == R_I2F ? (float)(i32)e->v : (float)e->v };
        e->v = v.u;
        return;
    }
    if (code == R_BOOL && e->truth) return;
    if (code == R_LNOT && fresh(l, i)) {
        u64 *w = &l->p->ins[l->def];
        if (OP(*w) >= R_CEQ && OP(*w) < R_JEQ) { *w = (*w & ~255ull) | (((OP(*w) - R_CEQ) ^ 2u) + R_CEQ); return; }
    }
    const u32 r = slot(l, i);
    define(l, W(code, 0, T(l, i), r, 0));
    *e = reg_ent(T(l, i));
    e->truth = code == R_BOOL || code == R_BOOLF || code == R_LNOT;
}

/* ---- memory ------------------------------------------------------------------------ */
static bool in_data(const low_t *l, u32 at, u64 n) { return at >= TGL_NULL && at + n <= (u64)TGL_NULL + l->p->ndata; }
static bool in_frame(const low_t *l, u32 at, u64 n) { return at + n <= (u64)l->f->frame; }
/* A whole register of the frame. */
static bool is_slot(const low_t *l, const ent_t *e, u32 size) { return e->kind == E_FRAME && size == 4 && !(e->v & 3u) && in_frame(l, e->v, 4); }

/* Address in entry i as base register + 16-bit offset.  true: known to be valid. */
static bool base(low_t *l, u32 i, u32 size, u32 *b, i32 *off)
{
    ent_t *e = &l->st[i];
    if (e->kind != E_REG || e->add < -32768 || e->add > 32767) settle(l, i);
    *b = e->v;
    *off = e->add;
    return e->add >= 0 && (u64)(u32)e->add + size <= e->room;
}

static void load(low_t *l, int op)
{
    const u32 i = l->n - 1, size = op == OP_LD32 ? 4 : op == OP_LDU8 || op == OP_LDI8 ? 1 : 2, kind = (u32)(op - OP_LD32);
    ent_t *e = &l->st[i];
    if (is_slot(l, e, size)) { *e = reg_ent(e->v / 4); return; }
    if (e->kind == E_CONST && in_data(l, e->v, size)) define(l, WI(R_LG32 + kind, 0, T(l, i), e->v));
    else {
        /* the element was the newest result: load it in the same instruction */
        const i32 add = e->kind == E_REG ? e->add : 0;
        e->add = 0;
        const u32 last = l->p->nins - 2;
        if (op == OP_LD32 && e->kind == E_REG && add >= 0 && (u32)add + 4 <= e->room && fresh(l, i) &&
            (OP(l->p->ins[l->def]) == R_ELEMK || OP(l->p->ins[l->def]) == R_ELEMF)) {
            u64 *w = &l->p->ins[l->def];
            *w += (u64)(R_LDEK - R_ELEMK);
            l->p->ins[last + 1] += (u32)add;    /* the low half is the array's place */
        } else {
            u32 b;
            i32 off;
            e->add = add;
            const bool ok = base(l, i, size, &b, &off);
            define(l, W((ok ? R_LN32 : R_LD32) + kind, 0, T(l, i), b, off));
        }
    }
    *e = reg_ent(T(l, i));
}

static void store(low_t *l, u32 kind, bool keep)        /* kind: 0 32 bits, 1 16, 2 8 */
{
    const u32 size = 4u >> kind, i = l->n - 2;
    ent_t *a = &l->st[i];
    if (is_slot(l, a, size)) {
        /* the address needs no register: the value takes its place */
        const u32 to = a->v / 4;
        const ent_t v = a[1];
        if (v.kind == E_REG && v.v == T(l, i + 1)) {
            if (fresh(l, i + 1)) {
                bool busy = false;
                for (u32 k = 0; k < i; k++) busy |= l->st[k].kind == E_REG && l->st[k].v == to;
                if (!busy) {
                    l->p->ins[l->def] = (l->p->ins[l->def] & ~0xffff0000ull) | (u64)to << 16;
                    l->def = -1;
                    l->n = i;
                    if (keep) push(l, reg_ent(to));
                    return;
                }
            }
            l->n = i;
            settle_slot(l, to);
            move(l, to, &v);
            l->def = -1;
            if (keep) push(l, reg_ent(to));
            return;
        }
        *a = v;
        l->n = i + 1;
        set_local(l, to, keep);
        return;
    }
    settle_locals(l, 2);
    const u32 v = slot(l, i + 1);
    if (a->kind == E_CONST && in_data(l, a->v, size)) out(l, WI(R_SG32 + kind, 0, v, a->v));
    else {
        u32 b;
        i32 off;
        const bool ok = base(l, i, size, &b, &off);
        out(l, W((ok ? R_SN32 : R_ST32) + kind, 0, v, b, off));
    }
    ent_t e = a[1];
    l->n = i;
    if (!keep) return;
    if (e.kind == E_REG && e.v == T(l, i + 1)) { move(l, T(l, i), &e); e = (ent_t){ .kind = E_REG, .truth = e.truth, .v = T(l, i) }; }
    push(l, e);
}

/* base, index -> address of an element; count 0: no array, plain pointer. */
static void element(low_t *l, u32 count, u32 scale)
{
    const u32 i = l->n - 2;
    ent_t *a = &l->st[i];
    const u32 all = count * scale;              /* both come from a type of at most 4 MiB */
    if (a[1].kind == E_CONST && (!count || a[1].v < count)) {
        if (a->kind == E_REG) a->add = (i32)((u32)a->add + a[1].v * scale); else a->v += a[1].v * scale;
        l->n--;
        return;
    }
    const u32 r = slot(l, i + 1);
    if (!count) {
        const u32 b = slot(l, i);
        if (scale < 256) define(l, W(R_IDX, scale, T(l, i), b, r));
        else {
            const int k = constant(l, scale);
            if (k < 0) out(l, WI(R_MOVI, 0, T(l, l->f->cells), scale));
            out(l, W(k < 0 ? R_MUL : R_MULK, 0, T(l, i + 1), r, k < 0 ? T(l, l->f->cells) : (u32)k));
            define(l, W(R_ADD, 0, T(l, i), b, T(l, i + 1)));
        }
        l->n = i;
        push(l, reg_ent(T(l, i)));
        return;
    }
    u32 op = R_ELEM, b = 0, place = 0, room = scale;
    if (a->kind == E_CONST && in_data(l, a->v, all) && scale < 65536) { op = R_ELEMK; place = a->v; }
    else if (a->kind == E_FRAME && in_frame(l, a->v, all) && scale < 65536) { op = R_ELEMF; place = a->v; }
    else {
        if (a->kind != E_REG) settle(l, i);
        if (a->add < 0 || (u64)(u32)a->add + all > a->room) room = 0;
        b = a->v;
        place = (u32)a->add;
    }
    l->n = i;
    /* second word: place and count; ELEM has the scale in a third one */
    const u32 at = out(l, W(op, 0, T(l, i), op == R_ELEM ? b : scale, r));
    out(l, (u64)count << 32 | place);
    if (op == R_ELEM) out(l, scale);
    l->def = (int)at;
    push(l, reg_ent(T(l, i)));
    l->st[i].room = room;
}

static void bump(low_t *l, i32 a, bool real)
{
    const u32 i = l->n - 1, kind = (u32)a & 15u;
    const bool post = a & 16;
    const i32 d = a >> 5;
    ent_t *e = &l->st[i];
    const tgl_cell_t f = { .f = (float)d };
    const int k = real ? constant(l, f.u) : 0;
    if (is_slot(l, e, kind > 5 ? 4 : 1) && k >= 0) {
        const u32 s = e->v / 4;
        l->n = i;
        settle_slot(l, s);
        if (post) out(l, W(R_MOV, 0, T(l, i), s, 0));
        if (real) out(l, W(R_ADDFK, 0, s, s, k));
        else { const ent_t v = { .kind = E_REG, .v = s, .add = d }; move(l, s, &v); }
        l->def = -1;
        push(l, reg_ent(post ? T(l, i) : s));
        return;
    }
    settle_locals(l, 1);
    const u32 b = slot(l, i);
    l->n = i;
    const u32 at = out(l, W(real ? R_INCF : R_INC, a & 31, T(l, i), b, 0));
    out(l, (u32)d);
    l->def = (int)at;
    push(l, reg_ent(T(l, i)));
}

/* ---- jumps ------------------------------------------------------------------------- */
#define TARGET(t) ((u64)((t) >> 16 & 255u) << 8 | (u64)((t) & 0xffffu) << 48)
static void later(low_t *l, u32 at, u32 to, bool old)
{
    if (l->nfix == l->capfix) {
        const u32 cap = l->capfix ? l->capfix * 2 : 64;
        fix_t *f = cz_realloc(l->fix, cap * sizeof(*f));
        if (!f) { l->failed = true; return; }
        l->fix = f;
        l->capfix = cap;
    }
    l->fix[l->nfix++] = (fix_t){ at, to, old };
    if (old) { l->deep[to] = (u8)l->n; l->mark[to] |= J_SEEN; }
}
static bool is_jump(u32 op) { return op >= R_JEQ && op <= R_JNZP_; }

static void branch(low_t *l, u32 to, bool when)
{
    const u32 i = l->n - 1;
    const ent_t e = l->st[i];
    if (e.kind == E_CONST) {
        l->n = i;
        if ((e.v != 0) != when) return;
        settle_all(l);
        later(l, out(l, W(R_JMP, 0, 0, 0, 0)), to, true);
        l->live = false;
        return;
    }
    u64 w = 0;
    while (fresh(l, i)) {
        w = l->p->ins[l->def];
        const u32 op = OP(w);
        if (op >= R_CEQ && op < R_JEQ) {
            const u32 k = (op - R_CEQ) / 2u;
            w = W(R_JUMP(when ? k : k ^ 1u) + ((op - R_CEQ) & 1u), 0, RB(w), RC(w), 0);
        } else if (op == R_LNOT || op == R_BOOL) {
            when ^= op == R_LNOT;
            w = W(when ? R_JNZ : R_JZ, 0, RB(w), 0, 0);
        } else { w = 0; break; }
        l->p->nins--;                   /* one word, and nobody else needs it */
        l->def = -1;
    }
    if (!w) w = W(when ? R_JNZ : R_JZ, 0, slot(l, i), 0, 0);
    l->n = i;
    settle_all(l);
    later(l, out(l, w), to, true);
}

static void loop(low_t *l, u32 top)
{
    settle_all(l);
    tgl_prog_t *p = l->p;
    const u32 from = l->map[top], next = l->pc + 1;
    /* do ... while: the test is right here */
    if (l->nfix && l->fix[l->nfix - 1].at == p->nins - 1 && l->fix[l->nfix - 1].old && l->fix[l->nfix - 1].to == next &&
        !l->mark[l->pc] && is_jump(OP(p->ins[p->nins - 1]))) {
        const u32 op = OP(p->ins[p->nins - 1]) - R_JEQ;
        p->ins[p->nins - 1] = (p->ins[p->nins - 1] & ~255ull) | (R_JEQ + ((op ^ 4u) | 2u));
        l->lines[p->nins - 1] = p->lines[l->pc];
        l->fix[l->nfix - 1] = (fix_t){ p->nins - 1, from, false };
        return;
    }
    /* repeat a short test at the end */
    u32 k = from;
    for (u32 words = 0; k < p->nins && words < 4; words++, k++) {
        const u32 op = OP(p->ins[k]);
        if (is_jump(op)) break;
        if (op == R_ELEM || op == R_COPY || op == R_ZERO || op == R_INC || op == R_INCF || op >= R_JMP) { k = p->nins; break; }
        if (op == R_ELEMK || op == R_ELEMF || op == R_LDEK || op == R_LDEF) { k++; words++; }
    }
    if (k < p->nins && k - from <= 4 && is_jump(OP(p->ins[k])) && !((OP(p->ins[k]) - R_JEQ) & 2u)) {
        u32 exit = ~0u;
        for (u32 i = l->nfix; i-- && exit == ~0u;) if (l->fix[i].at == k && l->fix[i].old) exit = l->fix[i].to;
        if (exit != ~0u) {
            for (u32 i = from; i < k; i++) {
                const u16 line = l->lines[i];
                const u32 at = out(l, p->ins[i]);
                l->lines[at] = line;
            }
            const u32 op = OP(p->ins[k]) - R_JEQ;
            const u32 at = out(l, (p->ins[k] & ~255ull) | (R_JEQ + ((op ^ 4u) | 2u)));
            later(l, at, k + 1, false);
            if (exit != next) later(l, out(l, W(R_JMP, 0, 0, 0, 0)), exit, true);
            return;
        }
    }
    later(l, out(l, W(R_LOOP, 0, 0, 0, 0)), from, false);
}

/* ---- calls -------------------------------------------------------------------------- */
/* The operands of a call, four to a word: a register, or bit 15 and a constant. */
static void operands(low_t *l, u32 first, u32 n)
{
    u64 w = 0;
    for (u32 i = 0; i < n; i++) {
        w |= (u64)l->st[first + i].v << (16 * (i & 3u));
        if ((i & 3u) == 3 || i == n - 1) { out(l, w); w = 0; }
    }
}
static void prepare(low_t *l, u32 first, u32 n)
{
    for (u32 i = first; i < first + n; i++) {
        ent_t *e = &l->st[i];
        const int k = e->kind == E_CONST ? constant(l, e->v) : -1;
        if (k >= 0) *e = (ent_t){ .kind = E_CONST, .v = 0x8000u | (u32)k };
        else slot(l, i);
    }
}
static void invoke(low_t *l, u64 w, u32 n, bool value)
{
    const u32 first = l->n - n;
    prepare(l, first, n);
    const u32 at = out(l, w | (u64)T(l, first) << 16);
    if (OP(w) == R_NATIVEF) out(l, l->p->code[l->pc + 1] >> 8);
    operands(l, first, n);
    l->n = first;
    if (!value) return;
    l->def = (int)at;
    push(l, reg_ent(T(l, first)));
}

/* ---- one function -------------------------------------------------------------------- */
static void step(low_t *l, u32 word)
{
    const int op = (int)(word & 255u);
    const i32 a = (i32)word >> 8;
    tgl_prog_t *p = l->p;
    const u32 top = l->n - 1;
    switch (op) {
    case OP_CONST: push(l, (ent_t){ .kind = E_CONST, .v = (u32)a }); break;
    case OP_CONST32: push(l, (ent_t){ .kind = E_CONST, .v = p->code[++l->pc] }); break;
    case OP_LEA: push(l, (ent_t){ .kind = E_FRAME, .v = (u32)a }); break;
    case OP_LDL: push(l, reg_ent((u32)a / 4)); break;
    case OP_STL: case OP_STLK: set_local(l, (u32)a / 4, op == OP_STLK); break;
    case OP_DUP: push(l, l->st[top]); break;
    case OP_POP: l->n--; break;
    case OP_SWAP: {
        ent_t *x = &l->st[top - 1], *y = x + 1;
        const bool low = x->kind == E_REG && x->v == T(l, top - 1), high = y->kind == E_REG && y->v == T(l, top);
        const bool both = y->kind == E_REG && y->v == T(l, top - 1);
        ent_t t = *x;
        if (low && !both) {
            if (high) { out(l, W(R_MOV, 0, T(l, l->f->cells), x->v, 0)); t.v = T(l, l->f->cells); }
            else { out(l, W(R_MOV, 0, T(l, top), x->v, 0)); t.v = T(l, top); }
        }
        if (high) { out(l, W(R_MOV, 0, T(l, top - 1), y->v, 0)); y->v = T(l, top - 1); }
        *x = *y;
        *y = t;
        if (low && high) { out(l, W(R_MOV, 0, T(l, top), t.v, 0)); y->v = T(l, top); }
        break;
    }
    case OP_LD32: case OP_LDU8: case OP_LDI8: case OP_LDU16: case OP_LDI16: load(l, op); break;
    case OP_ST32: case OP_ST32K: store(l, 0, op == OP_ST32K); break;
    case OP_ST16: case OP_ST16K: store(l, 1, op == OP_ST16K); break;
    case OP_ST8: case OP_ST8K: store(l, 2, op == OP_ST8K); break;
    case OP_COPY: {
        settle_locals(l, 0);
        const u32 s = slot(l, top), d = slot(l, top - 1);
        out(l, W(R_COPY, 0, d, s, 0));
        out(l, (u32)a);
        l->n--;
        break;
    }
    case OP_ZERO: {
        settle_locals(l, 0);
        ent_t *e = &l->st[top];
        if (e->kind == E_FRAME && !(e->v & 3u) && !(a & 3) && a <= 16 && in_frame(l, e->v, (u32)a)) {
            for (u32 i = 0; i < (u32)a / 4; i++) out(l, WI(R_MOVI, 0, e->v / 4 + i, 0));
            break;
        }
        out(l, WI(R_ZERO, 0, slot(l, top), a));
        break;
    }
    case OP_NEG: unary(l, top, R_NEG); break;
    case OP_NOT: unary(l, top, R_NOT); break;
    case OP_LNOT: unary(l, top, R_LNOT); break;
    case OP_NEGF: unary(l, top, R_NEGF); break;
    case OP_I2F: unary(l, top, R_I2F); break;
    case OP_U2F: unary(l, top, R_U2F); break;
    case OP_F2I: unary(l, top, R_F2I); break;
    case OP_F2U: unary(l, top, R_F2U); break;
    case OP_BOOL: unary(l, top, R_BOOL); break;
    case OP_BOOLF: unary(l, top, R_BOOLF); break;
    case OP_SX8: unary(l, top, R_SX8); break;
    case OP_ZX8: unary(l, top, R_ZX8); break;
    case OP_SX16: unary(l, top, R_SX16); break;
    case OP_ZX16: unary(l, top, R_ZX16); break;
    case OP_I2F1: case OP_U2F1:
        if (l->st[top].kind == E_REG && l->st[top].v == T(l, top - 1)) settle(l, top);
        unary(l, top - 1, op == OP_I2F1 ? R_I2F : R_U2F);
        break;
    case OP_ADDI: {
        ent_t *e = &l->st[top];
        if (e->kind == E_REG) e->add = (i32)((u32)e->add + (u32)a); else e->v += (u32)a;
        e->truth = false;
        break;
    }
    case OP_CHK:
        if ((p->code[l->pc + 1] & 255u) == OP_IDX) { l->pc++; element(l, (u32)a, p->code[l->pc] >> 8); break; }
        out(l, WI(R_CHK, 0, slot(l, top), a));
        break;
    case OP_IDX: element(l, 0, (u32)a); break;
    case OP_INCL: {
        const u32 s = (word >> 8 & 0xfffu) / 4;
        settle_slot(l, s);
        const ent_t v = { .kind = E_REG, .v = s, .add = (i32)word >> 20 };
        move(l, s, &v);
        l->def = -1;
        break;
    }
    case OP_INC: bump(l, a, false); break;
    case OP_INCF: bump(l, a, true); break;
    case OP_JMP:
        settle_all(l);
        later(l, out(l, W(R_JMP, 0, 0, 0, 0)), (u32)a, true);
        l->live = false;
        break;
    case OP_JZ: branch(l, (u32)a, false); break;
    case OP_JNZ: branch(l, (u32)a, true); break;
    case OP_LOOP: loop(l, (u32)a); l->live = false; break;
    case OP_CALL: {
        const tgl_func_t *f = &p->funcs[a];
        settle_locals(l, f->params);
        invoke(l, W(R_CALL, 0, 0, a, f->params), f->params, f->value);
        break;
    }
    case OP_NATIVE: {
        const tgl_native_t *t = &tgl_natives[a];
        const u32 n = p->code[l->pc + 1] & 255u, floats = p->code[l->pc + 1] >> 8;
        if (strchr(t->sig, 'w')) settle_locals(l, n);
        invoke(l, W(floats ? R_NATIVEF : R_NATIVE, 0, 0, a, n), n, t->sig[0] != 'v');
        l->pc++;
        break;
    }
    case OP_RET: out(l, R_RET0); l->live = false; break;
    case OP_RETV: {
        const int k = l->st[top].kind == E_CONST ? constant(l, l->st[top].v) : -1;
        out(l, k >= 0 ? W(R_RETK, 0, 0, k, 0) : W(R_RET, 0, 0, slot(l, top), 0));
        l->n--;
        l->live = false;
        break;
    }
    default: binary(l, op); break;
    }
}

static u32 words(u32 op) { return op == OP_CONST32 || op == OP_NATIVE ? 2 : 1; }

static void function(low_t *l, tgl_func_t *f)
{
    tgl_prog_t *p = l->p;
    l->f = f;
    l->t0 = f->frame / 4;               /* the compiler rounds the frame     */
    f->total = (f->frame + (f->cells + 1u) * 4u + 15u) & ~15u;
    l->n = l->nfix = 0;
    l->def = -1;
    l->live = true;
    l->pointers = false;
    for (u32 i = f->entry; i < f->end; i += words(p->code[i] & 255u)) {
        const u32 op = p->code[i] & 255u, next = i + 1 < f->end ? p->code[i + 1] & 255u : 0;
        if (op == OP_JMP || op == OP_JZ || op == OP_JNZ || op == OP_LOOP) {
            const u32 to = p->code[i] >> 8;
            l->mark[to] |= to <= i ? J_TARGET | J_BACK : J_TARGET;
        }
        if (op == OP_LEA && next != OP_INCF && next != OP_INC && next != OP_LD32) l->pointers = true;
    }
    const u32 entry = p->nins;
    for (l->pc = f->entry; l->pc < f->end && !l->failed; l->pc++) {
        const u32 at = l->pc;
        /* a target that only dead code jumps to is dead too; jumps back lead to
         * statements, where the operand stack is empty */
        if (l->live ? l->mark[at] != 0 : (l->mark[at] & (J_BACK | J_SEEN)) != 0) {
            if (l->live) settle_all(l);
            else l->n = l->deep[at];
            for (u32 i = 0; i < l->n; i++) l->st[i] = reg_ent(T(l, i));
            l->def = -1;
            l->live = true;
        }
        l->map[at] = p->nins;
        if (l->live) step(l, p->code[at]);
        else l->pc += words(p->code[at] & 255u) - 1;
    }
    if (l->failed) return;
    for (u32 i = 0; i < l->nfix; i++) {
        const fix_t *x = &l->fix[i];
        u32 to = x->old ? l->map[x->to] : x->to;
        for (int hops = 0; hops < 8 && to < p->nins && OP(p->ins[to]) == R_JMP; hops++) {
            const fix_t *n = NULL;      /* a jump to a jump goes to its end  */
            for (u32 k = 0; k < l->nfix && !n; k++) if (l->fix[k].at == to) n = &l->fix[k];
            if (!n) break;
            to = n->old ? l->map[n->to] : n->to;
        }
        p->ins[x->at] = (p->ins[x->at] & 0x0000ffffffff00ffull) | TARGET(to);
    }
    f->entry = entry;
    f->end = p->nins;
}

bool tgl_lower(tgl_prog_t *p, tgl_error_t *err)
{
    low_t *l = cz_calloc(1, sizeof(*l));
    if (l) {
        l->p = p;
        l->map = cz_calloc(p->ncode + 1u, 4);
        l->mark = cz_calloc(p->ncode + 1u, 1);
        l->deep = cz_calloc(p->ncode + 1u, 1);
    }
    bool ok = l && l->map && l->mark && l->deep;
    for (u32 i = 0; ok && i < p->nfuncs; i++) { function(l, &p->funcs[i]); ok = !l->failed; }
    const bool large = p->nins >= 1u << 24 || p->nfuncs > 65535u;
    if (!ok || large) strlcpy(err->msg, ok ? "the program is too large" : "out of memory", sizeof(err->msg));
    if (l) {
        if (l->lines) { cz_free(p->lines); p->lines = l->lines; }
        cz_free(l->map);
        cz_free(l->mark);
        cz_free(l->deep);
        cz_free(l->fix);
    }
    cz_free(l);
    cz_free(p->code);
    p->code = NULL;
    p->ncode = 0;
    return ok && !large;
}
