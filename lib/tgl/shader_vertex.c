/* Lower linked vertex IR to a VC4 coordinate program for the binner
 * and a vertex program for the renderer. Both use identical clip math.
 * The coordinate program drops the varying expressions and their uniforms. */
#include "shader_native.h"
#include "../../drivers/vc/v3d_vs_shader.h"
#include "../../drivers/vc/v3d_feedback.h"
#include <cz/mem.h>
#include <cz/v3d.h>
#include <string.h>
#include "shader_uint.inc"
#include "shader_divide.inc"

enum { ATTRS = 8, VARYINGS = 8, MAX_VALUES = 4096 };

typedef struct {
    u16 last;                 /* one-based final use, 0 when not needed */
    u16 def;                  /* one-based defining instruction */
    u8 reg, pick;
    u16 gather; /* selector SSA index + 1, or zero */
} value_t;

static const sl_ins_t *definition(const sl_prog_t *p, const value_t *v, i32 id)
{
    if ((u32)id >= p->nv || !v[id].def) return NULL;
    return &p->raw[v[id].def - 1];
}

/* element() lowers a dynamic read into one equality/select chain per
 * component. Recognize only a complete, contiguous chain using one
 * selector. Uniform selection is resolved once per submission. */
static bool indexed(const sl_prog_t *p, const value_t *v, const sl_ins_t *op, sl_native_pick_t *pick, u16 *gather)
{
    unsigned n = 0, stride = 0, last = 0, selector = 0;
    while (op && op->op == SL_SEL && op->cc == SL_ZS) {
        const sl_ins_t *cond = definition(p, v, op->a);
        const sl_ins_t *src = definition(p, v, op->b);
        if (!src || src->op != SL_UNIF || (u32)src->a >= p->uniforms ||
            !cond || cond->op != SL_FSUB || cond->b >= 0 || (u32)~cond->b >= p->nk) return false;
        const sl_ins_t *index = definition(p, v, cond->a);
        if (!index) return false;
        union { u32 bits; float value; } k = { .bits = p->k[~cond->b] };
        if (!n) {
            if (!(k.value >= 2.f && k.value < (float)p->uniforms)) return false;
            n = (unsigned)k.value + 1;
            selector = cond->a;
            pick->elements = n;
        } else {
            if ((unsigned)src->a >= last) return false;
            if (!stride) stride = last - src->a;
            if (last - src->a != stride || (unsigned)cond->a != selector) return false;
        }
        if (--n == 0 || k.value != (float)n) return false;
        last = src->a;
        op = definition(p, v, op->c);
    }
    if (!op || n != 1 || op->op != SL_UNIF || (u32)op->a >= p->uniforms ||
        !stride || (u32)op->a + stride != last) return false;
    pick->base = op->a;
    const sl_ins_t *idx = definition(p, v, selector);
    if (idx->op == SL_UNIF) {
        if ((u32)idx->a >= p->uniforms) return false;
        pick->selector = idx->a;
    } else {
        *gather = selector + 1;
        pick->selector = 0;
    }
    pick->stride = stride;
    return true;
}

/* Direct TMU reads add the uniform bus base to a byte offset. Compute
 * offsets entirely in registers. Even an arbitrary FTOI result is masked
 * to nine bits, then range checked against the compile-time array length.
 * The equality chain defaults to element zero on invalid indices. */
static void gather_word(qpu_asm_t *a, const sl_native_pick_t *pick, int selector, int dst)
{
    QX_A(FTOI, QR_R0, selector, selector);
    QX_LDU(QR_R1, SL_VERTEX_UNIFORMS - 1);
    QX_A(AND, QR_R0, QR_R0, QR_R1);
    QX_LDU(QR_R1, pick->elements);
    QX_FLAGS(SUB, QR_R0, QR_R1);
    qx_mov(a, QPU_COND_NC, QR_R0, QX_SIMM(0));
    QX_A(ITOF, QR_R1, QR_R0, QR_R0);
    QX_FLAGS(FSUB, QR_R1, selector);
    qx_mov(a, QPU_COND_ZC, QR_R0, QX_SIMM(0));
    QX_LDU(QR_R1, 4u * pick->stride);
    qx_alu(a, true, QPU_OP_MUL_MUL24, QPU_COND_ALWAYS, false, QR_R0, QR_R0, QR_R1);
    v3d_qpu_msf_t t = v3d_qpu_idle_pair(QPU_SIG_NONE);
    t.raddr_a = QPU_R_UNIF;
    t.mux_add_a = QPU_MUX_R0;
    t.mux_add_b = QPU_MUX_A;
    t.op_add = QPU_OP_ADD_ADD;
    t.cond_add = QPU_COND_ALWAYS;
    t.waddr_add = 56; /* TMU0_S, direct mode */
    qa_raw(a, v3d_qpu_msf(&t), -1, -1, false);
    qa_nop(a, 10); /* LOAD_TMU0 */
    qa_nop(a, QPU_SIG_NONE);
    QX_MOV(dst, QR_R4);
}

/* r0..2 materialize literals. r3 handles port conflicts and r4 holds SFU
 * results. Save ra5 for the screen mask, rb4..7 for clip, ra16..23 for
 * fetched attributes and leave both payload registers alone. */
static int alloc_reg(u16 until[64], u32 pc, u16 last)
{
    for (int r = 0; r < 32; r++) {
        if (r == 15) continue;
        if (r != 5 && (r < 16 || r >= 24) && until[r] < pc) {
            until[r] = last;
            return QRA(r);
        }
        if ((r < 4 || r > 7) && until[32+r] < pc) {
            until[32+r] = last;
            return QRB(r);
        }
    }
    return -1;
}

/* A world matrix may be used both before and after two other products.
 * Under pressure, discard a cached FIFO value outside the current operand
 * set. A later use simply emits another uniform token, with no spill RAM.
 * Stale owners are harmless once their register's live range ends. */
static int alloc_value(u16 until[64], u32 pc, u16 last, u16 owner[64],
                       value_t *v, const i32 src[3], int n)
{
    int reg = alloc_reg(until, pc, last);
    if (reg >= 0) {
        owner[reg - QR_RA_BASE] = 0;
        return reg;
    }
    int best = -1;
    for (int k = 0; k < 64; ++k) {
        if (!owner[k] || (best >= 0 && until[k] <= until[best])) continue;
        int j = 0;
        while (j < n && src[j] != owner[k] - 1) ++j;
        if (j == n) best = k;
    }
    if (best < 0) return -1;
    v[owner[best]-1].reg = 0;
    owner[best] = 0;
    until[best] = last;
    return QR_RA_BASE + best;
}

static bool mark(const sl_prog_t *p, value_t *v, i32 id, u16 use)
{
    if (id < 0) return (u32)~id < p->nk;
    if ((u32)id >= p->nv) return false;
    if (!v[id].last) v[id].last = use;
    return true;
}

static void move_value(qpu_asm_t *a, const sl_prog_t *p, const value_t *v, int dst, i32 id)
{
    if (id < 0) {
        QX_LDU(QR_R0, p->k[~id]);
        QX_MOV(dst, QR_R0);
    } else {
        QX_MOV(dst, v[id].reg);
    }
}

/* A single-use uniform can feed the ALU directly. qx_alu normally
 * reserves A for the FIFO, which adds a move for A-bank attributes.
 * Select B instead in that case. Keep operand order, including FSUB. */
static void uniform_b(qpu_asm_t *a, int dst, int x, int y, int op)
{
    int ra = (x == QX_USRC ? y : x) - QR_RA_BASE;
    qa_guard(a, ra, -1, false, false);
    v3d_qpu_msf_t i = v3d_qpu_idle_pair(QPU_SIG_NONE);
    i.raddr_a = ra;
    i.raddr_b = QPU_R_UNIF;
    unsigned lhs = x == QX_USRC ? QPU_MUX_B : QPU_MUX_A;
    unsigned rhs = y == QX_USRC ? QPU_MUX_B : QPU_MUX_A;
    int wa = qa_is_ra(dst) ? dst - QR_RA_BASE : -1;
    int wb = qa_is_rb(dst) ? dst - QR_RB_BASE : -1;
    if (op == SL_FMUL) {
        i.ws = wa >= 0;
        i.cond_mul = QPU_COND_ALWAYS;
        i.op_mul = QPU_OP_MUL_FMUL;
        i.waddr_mul = wa >= 0 ? wa : wb;
        i.mux_mul_a = lhs;
        i.mux_mul_b = rhs;
    } else {
        i.ws = wb >= 0;
        i.cond_add = QPU_COND_ALWAYS;
        i.op_add = op == SL_FADD ? QPU_OP_ADD_FADD : QPU_OP_ADD_FSUB;
        i.waddr_add = wa >= 0 ? wa : wb;
        i.mux_add_a = lhs;
        i.mux_add_b = rhs;
    }
    qa_raw(a, v3d_qpu_msf(&i), wa, wb, false);
}

static bool expression(qpu_asm_t *a, const sl_prog_t *p, const value_t *v,
                       const sl_ins_t *s, int dst)
{
    static const u8 ops[] = {
        [SL_FADD] = QPU_OP_ADD_FADD, [SL_FSUB] = QPU_OP_ADD_FSUB,
        [SL_FMIN] = QPU_OP_ADD_FMIN, [SL_FMAX] = QPU_OP_ADD_FMAX,
        [SL_MAXABS] = QPU_OP_ADD_FMAXABS, [SL_FTOI] = QPU_OP_ADD_FTOI,
        [SL_ITOF] = QPU_OP_ADD_ITOF, [SL_IADD] = QPU_OP_ADD_ADD,
        [SL_AND] = QPU_OP_ADD_AND, [SL_OR] = QPU_OP_ADD_OR, [SL_XOR] = QPU_OP_ADD_XOR
    };
    static const int sfu[] = { QR_SFU_RCP, QR_SFU_RSQ, QX_SFU_EXP, QX_SFU_LOG };
    i32 src[3];
    int n = sl_reads(s, src);
    for (int i = 0; i < n; i++) {
        if (src[i] < 0) {
            QX_LDU(QR_R0+i, p->k[~src[i]]);
            src[i] = QR_R0+i;
        } else {
            src[i] = v[src[i]].reg;
            if (!src[i]) return false;
        }
    }
    int x = src[0], y = n == 1 ? x : src[1];
    if ((x == QX_USRC && qa_is_ra(y)) || (y == QX_USRC && qa_is_ra(x))) {
        uniform_b(a, dst, x, y, s->op);
    } else if (s->op == SL_MOV) {
        QX_MOV(dst, x);
    } else if (s->op >= SL_FADD && s->op <= SL_XOR) {
        qx_alu(a, false, ops[s->op], QPU_COND_ALWAYS, false, dst, x, y);
    } else if (s->op == SL_USUB || s->op == SL_USHL || s->op == SL_USHR) {
        unsigned op = s->op == SL_USUB ? QPU_OP_ADD_SUB :
                      s->op == SL_USHL ? QPU_OP_ADD_SHL : QPU_OP_ADD_SHR;
        qx_alu(a, false, op, QPU_COND_ALWAYS, false, dst, x, y);
    } else if (s->op == SL_UDIV) {
        QX_MOV(QR_R0, x);
        QX_MOV(QR_R2, y);
        qpu_divide(a, dst);
    } else if (s->op == SL_UMUL) {
        qx_alu(a, true, QPU_OP_MUL_MUL24, QPU_COND_ALWAYS, false, dst, x, y);
    } else if (s->op == SL_FMUL) {
        QX_MUL(dst, x, y);
    } else if (s->op >= SL_RCP && s->op <= SL_LOG2) {
        QX_MOV(sfu[s->op - SL_RCP], x);
        QX_MOV(dst, QR_R4);
    } else if (s->op == SL_SEL && s->cc >= SL_ZS && s->cc <= SL_NC) {
        QX_FLAGS(OR, x, x);
        QX_MOV(dst, src[2]);
        qx_mov(a, s->cc, dst, y);
    } else {
        return false;
    }
    return true;
}

/* Like v3d_vs_emit_screen, with the viewport scales calculated on the
 * QPU from two float dimensions. The viewport packet supplies its centre. */
/* Pixel layers share the fixed layer's nearest 12.4 grid. FTOI alone
 * truncates toward zero, shifting edges by one subpixel after an MVP. */
static void grid_round(qpu_asm_t *a, int r)
{
    QX_FLAGS(OR, r, r);
    QX_AC(NS, FSUB, r, r, QX_SIMM(QPU_SIMM_0_5));
    QX_AC(NC, FADD, r, r, QX_SIMM(QPU_SIMM_0_5));
}

static void screen(qpu_asm_t *a, bool grid)
{
    QX_MUL(QR_R0, QRB(4), QR_R4);
    QX_MUL(QR_R0, QR_R0, QX_USRC);
    QX_MUL(QR_R0, QR_R0, QX_SIMM(QPU_SIMM_8_0));
    if (grid) grid_round(a, QR_R0);
    QX_A(FTOI, QR_R0, QR_R0, QR_R0);
    QX_A(AND, QR_R0, QR_R0, QRA(5));
    QX_MUL(QR_R1, QRB(5), QR_R4);
    QX_MUL(QR_R1, QR_R1, QX_USRC);
    QX_MUL(QR_R1, QR_R1, QX_SIMM(QPU_SIMM_8_0));
    QX_A(FSUB, QR_R1, QX_SIMM(0), QR_R1);
    if (grid) grid_round(a, QR_R1);
    QX_A(FTOI, QR_R1, QR_R1, QR_R1);
    QX_A(SHL, QR_R1, QR_R1, QX_SIMM(16));
    QX_A(OR, QR_VPM_WR, QR_R0, QR_R1);
    QX_MUL(QR_R2, QRB(6), QR_R4);
    QX_MUL(QR_R2, QR_R2, QX_SIMM(QPU_SIMM_0_5));
    QX_A(FADD, QR_VPM_WR, QR_R2, QX_SIMM(QPU_SIMM_0_5));
    QX_MOV(QR_VPM_WR, QR_R4);
}

/* The producer already evaluated the vertex expressions. Keep division,
 * viewport conversion and clipping on the same path as ordinary draws.
 * The binner only needs the first four rows of each input record. */
bool sl_native_prevertex(sl_native_t *out, bool pixel_grid)
{
    if (!out || out->sprites || out->vary > VARYINGS) return false;
    out->instance_mask = 0;
    out->attribute_words = 4 + out->vary;
    for (int stage = 0; stage < 2; ++stage) {
        bool coord = stage == 0;
        sl_native_code_t *code = coord ? &out->cs : &out->vs;
        qpu_asm_t buf = { code->code, 0, SL_NATIVE_WORDS, -1, -1, 0 };
        qpu_asm_t *a = &buf;
        QX_LDU(QR_VR_SETUP, v3d_vpm_setup(coord ? 4 : out->attribute_words, 0));
        QX_LDU(QR_VW_SETUP, v3d_vpm_setup(0, 0));
        QX_LDU(QRA(5), 0xffffu);
        for (int k = 0; k < 3; ++k) QX_MOV(QRB(4+k), QR_VPM_RD);
        QX_MOV(QR_R2, QR_VPM_RD);
        QX_MOV(QR_SFU_RCP, QR_R2);
        if (coord) {
            for (int k = 0; k < 3; ++k) QX_MOV(QR_VPM_WR, QRB(4+k));
            QX_MOV(QR_VPM_WR, QR_R2);
        } else {
            for (u32 k = 0; k < out->vary; ++k) QX_MOV(QRA(16+k), QR_VPM_RD);
        }
        code->count = 2;
        code->input[0] = SL_NATIVE_WIDTH;
        code->input[1] = SL_NATIVE_HEIGHT;
        screen(a, pixel_grid);
        if (!coord)
            for (u32 k = 0; k < out->vary; ++k) QX_MOV(QR_VPM_WR, QRA(16+k));
        v3d_vs_emit_end(a);
        if (a->n > a->cap) return false;
        code->words = a->n;
    }
    return true;
}

/* The VPM read setup encodes 1..16 rows. A second request may
 * follow only after the first FIFO has been drained. */
static int input_reg(unsigned row)
{
    return row < 16 ? QRA(16+row) : QRB(row);
}

static bool build(const sl_prog_t *p, const sl_stage_t *s, value_t *v,
                  sl_native_code_t *out, bool coord, bool sprites, const u8 rows[32], int inputs)
{
    out->words = out->count = 0;
    memset(v, 0, p->nv * sizeof(*v));
    bool feedback = !rows;
    unsigned fifo_limit = SL_NATIVE_INPUTS - (sprites || feedback ? 4u : 2u);
    if ((sprites || feedback) && !mark(p, v, s->point_size, p->nraw + 1)) return false;
    u32 outputs = 4 + (coord ? 0 : s->vary_slots);
    for (u32 k = 0; k < outputs; k++) {
        i32 id = k < 4 ? s->position[k] : s->outputs[k-4];
        if (!mark(p, v, id, p->nraw + 1)) return false;
    }
    unsigned picks = 0;
    if (p->uniforms > SL_MAX_UNIFORMS) {
        for (u32 i = 0; i < p->nraw; i++) {
            const sl_ins_t *op = &p->raw[i];
            if (op->op == SL_COLOR || op->op == SL_ALPHA || op->op == SL_NOP) continue;
            if ((u32)op->d >= p->nv || v[op->d].def) return false;
            v[op->d].def = i + 1;
        }
    }
    for (u32 i = p->nraw; i > 0; i--) {
        const sl_ins_t *ins = &p->raw[i-1];
        if (ins->op == SL_ALPHA || ins->op == SL_COLOR || ins->op == SL_NOP) continue;
        if ((ins->op >= SL_LOOP && ins->op <= SL_ENDSKIP) || (u32)ins->d >= p->nv) return false;
        if (!v[ins->d].last) continue;
        if (p->uniforms > SL_MAX_UNIFORMS && ins->op == SL_SEL &&
            picks < SL_NATIVE_PICKS && indexed(p, v, ins, &out->pick[picks], &v[ins->d].gather)) {
            if (v[ins->d].gather && !mark(p, v, v[ins->d].gather - 1, i)) return false;
            v[ins->d].pick = ++picks;
            continue;
        }
        i32 src[3];
        for (int j = 0, n = sl_reads(ins, src); j < n; j++)
            if (!mark(p, v, src[j], i)) return false;
    }

    qpu_asm_t asm_buf = { out->code, 0, SL_NATIVE_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &asm_buf;
    /* Sprite corner offsets occupy the final two rows. Ordinary triangles
     * need only the interface's actual attribute slots, even for padded VBOs. */
    if (feedback) v3d_tf_load(a, inputs);
    u16 until[64] = {0}, owner[64] = {0};
    for (int base = 0; base < inputs; base += 16) {
        int n = CZ_MIN(16, inputs-base);
        QX_LDU(QR_VR_SETUP, v3d_vpm_setup(n, base));
        if (!base) {
            QX_LDU(QR_VW_SETUP, v3d_vpm_setup(0, 0));
            QX_LDU(QRA(5), 0xffffu);
        } else {
            qa_nop(a, QPU_SIG_NONE);
            qa_nop(a, QPU_SIG_NONE);
        }
        for (int j = base; j < base+n; ++j) {
            int r = input_reg(j);
            until[r - QR_RA_BASE] = 0xffff;
            QX_MOV(r, QR_VPM_RD);
        }
    }
    for (u32 i = 0; i < p->nraw; i++) {
        const sl_ins_t *ins = &p->raw[i];
        if (ins->op == SL_ALPHA || ins->op == SL_COLOR || ins->op == SL_NOP) continue;
        value_t *result = &v[ins->d];
        if (!result->last) continue;
        if (result->reg || a->n >= a->cap) return false;
        /* Uniform declarations precede all arithmetic. Keeping three mat4s
         * live here exhausts both banks before the first multiply. Pull each
         * scalar at its first consumer, in FIFO order. Keep direct
         * outputs eager since the epilogue reads them outside the IR. */
        if (ins->op == SL_UNIF && result->last <= p->nraw && (!feedback || p->uniforms > 32)) {
            if ((u32)ins->a >= p->uniforms) return false;
            result->def = i + 1;
            continue;
        }
        i32 src[3];
        int n = 0;
        if (!feedback || p->uniforms > 32) {
            int direct = -1;
            if (result->gather) src[n++] = result->gather - 1;
            else if (!result->pick) n = sl_reads(ins, src);
            for (int j = 0; j < n; ++j) {
                if (src[j] < 0 || v[src[j]].reg) continue;
                const sl_ins_t *def = definition(p, v, src[j]);
                if (!def || def->op != SL_UNIF || v[src[j]].def > i ||
                    out->count >= fifo_limit) return false;
                /* Emit at most one FIFO read in an instruction. If the other
                 * operand also needs loading, its MOV consumes a token first. */
                if (!feedback && direct < 0 && v[src[j]].last == i + 1 &&
                    (ins->op == SL_FMUL || ins->op == SL_FADD || ins->op == SL_FSUB)) {
                    direct = def->a;
                    v[src[j]].reg = QX_USRC;
                    continue;
                }
                int r = alloc_value(until, i + 1, v[src[j]].last, owner, v, src, n);
                if (r < 0) return false;
                owner[r - QR_RA_BASE] = src[j] + 1;
                out->input[out->count++] = def->a;
                QX_MOV(r, QX_USRC);
                v[src[j]].reg = r;
            }
            if (direct >= 0) {
                if (out->count >= fifo_limit) return false;
                out->input[out->count++] = direct;
            }
        }
        if (ins->op == SL_VARY) {
            if (ins->a < 4 || (u32)ins->a - 4 >= s->attr_slots) return false;
            if (feedback || rows[ins->a - 4] < 32) {
                result->reg = input_reg(feedback ? ins->a - 4 : rows[ins->a - 4]);
                continue;
            }
        }
        int reg = alloc_value(until, i + 1, result->last, owner, v, src, n);
        if (reg < 0) return false;
        if (ins->op == SL_VARY) {
            if (out->count >= fifo_limit) return false;
            out->input[out->count++] = SL_NATIVE_INSTANCE + ins->a - 4;
            QX_MOV(reg, QX_USRC);
        } else if (ins->op == SL_UNIF || result->pick) {
            if (out->count >= fifo_limit) return false;
            if (!result->pick && (u32)ins->a >= p->uniforms) return false;
            if (result->gather) {
                if (feedback) return false; /* no TMU bus tokens in a feedback job */
                int selector = v[result->gather - 1].reg;
                if (!selector) return false;
                out->input[out->count++] = SL_NATIVE_GATHER + result->pick - 1;
                gather_word(a, &out->pick[result->pick - 1], selector, reg);
            } else {
                out->input[out->count++] = result->pick ? SL_NATIVE_INDEXED + result->pick - 1 : ins->a;
                QX_MOV(reg, QX_USRC);
            }
        } else if (!expression(a, p, v, ins, reg)) {
            return false;
        }
        result->reg = reg;
    }
    for (u32 k = 0; k < outputs; k++) {
        i32 id = k < 4 ? s->position[k] : s->outputs[k-4];
        if (id >= 0 && !v[id].reg) return false;
    }
    if (feedback) {
        /* Capture clip coordinates before division and preserve lane
         * order, including points outside the viewport and duplicate IDs. */
        for (int k = 0; k < 4; ++k) move_value(a, p, v, QR_VPM_WR, s->position[k]);
        move_value(a, p, v, QR_VPM_WR, s->point_size);
        for (u32 k = 0; k < s->vary_slots; ++k)
            move_value(a, p, v, QR_VPM_WR, s->outputs[k]);
        v3d_tf_store(a, 5 + s->vary_slots);
        v3d_vs_emit_end(a);
        if (a->n > a->cap) return false;
        out->words = a->n;
        return true;
    }
    for (int k = 0; k < 4; k++) move_value(a, p, v, QRB(4+k), s->position[k]);
    if (sprites) {
        /* The final two attributes are signed corner offsets. Expand in clip
         * space so clipping preserves the point's original UV rectangle. */
        move_value(a, p, v, QR_R2, s->point_size);
        QX_A(FMAX, QR_R2, QR_R2, QX_SIMM(QPU_SIMM_1_0));
        QX_LDU(QR_R1, 0x42800000u); /* 64 px */
        QX_A(FMIN, QR_R2, QR_R2, QR_R1);
        QX_A(FMAXABS, QR_R0, QRB(4), QRB(5));
        QX_FLAGS(FSUB, QRB(7), QR_R0);
        qx_mov(a, QPU_COND_NS, QR_R2, QX_SIMM(0)); /* centre outside */
        QX_MUL(QR_R2, QR_R2, QRB(7));
        out->input[out->count++] = SL_NATIVE_INV_W;
        out->input[out->count++] = SL_NATIVE_INV_H;
        for (int j = 0; j < 2; ++j) {
            QX_MUL(QR_R1, QR_R2, input_reg(inputs-2+j));
            QX_MUL(QR_R1, QR_R1, QX_USRC);
            QX_A(FADD, QRB(4+j), QRB(4+j), QR_R1);
        }
    }
    QX_MOV(QR_SFU_RCP, QRB(7));
    if (coord)
        for (int k = 0; k < 4; k++) QX_MOV(QR_VPM_WR, QRB(4+k));
    out->input[out->count++] = SL_NATIVE_WIDTH;
    out->input[out->count++] = SL_NATIVE_HEIGHT;
    screen(a, s->pixel_grid);
    if (!coord)
        for (u32 k = 0; k < s->vary_slots; k++) move_value(a, p, v, QR_VPM_WR, s->outputs[k]);
    if (!coord && sprites) {
        QX_A(FADD, QR_R0, input_reg(inputs-2), QX_SIMM(QPU_SIMM_1_0));
        QX_MUL(QR_VPM_WR, QR_R0, QX_SIMM(QPU_SIMM_0_5));
        QX_A(FSUB, QR_R0, QX_SIMM(QPU_SIMM_1_0), input_reg(inputs-1));
        QX_MUL(QR_VPM_WR, QR_R0, QX_SIMM(QPU_SIMM_0_5));
    }
    v3d_vs_emit_end(a);
    if (a->n > a->cap) return false;
    out->words = a->n;
    return true;
}

/* The common scheduler preserves the VPM and uniform FIFOs and the
 * SFU latencies. Pack into scratch space to keep the shorter of the
 * original program and the scheduled result. */
static void pack_vertex(sl_native_code_t *out, u64 *scratch)
{
    /* Direct TMU_S consumes a uniform in the address instruction itself.
     * The texture scheduler expects paired T,S writes. */
    for (u32 i = 0; i < out->count; ++i)
        if (out->input[i] >= SL_NATIVE_GATHER && out->input[i] < SL_NATIVE_HDR) return;
    memcpy(scratch, out->code, out->words * sizeof(*scratch));
    u32 packed = cz_v3d_pack(scratch, out->words);
    if (packed && packed < out->words) {
        memcpy(out->code, scratch, packed * sizeof(*scratch));
        out->words = packed;
    }
}

bool sl_native_feedback(const sl_prog_t *p, const sl_stage_t *s, sl_native_code_t *out)
{
    if (!p || !s || !out || !s->vertex || p->uniforms > SL_VERTEX_UNIFORMS ||
        s->attr_slots > 32 || s->vary_slots > 32) return false;
    sl_prog_t lowered;
    if (s->integer_ops) {
        if (!sl_uint_lower(p, &lowered)) return false;
        p = &lowered;
    }
    bool ok = false;
    if (p->nv <= MAX_VALUES && p->nraw <= MAX_VALUES) {
        value_t *v = cz_malloc(CZ_MAX(1u, p->nv) * sizeof(*v));
        if (v) {
            ok = build(p, s, v, out, false, false, NULL, CZ_MAX(1u, s->attr_slots));
            cz_free(v);
        }
    }
    if (s->integer_ops) sl_uint_done(&lowered);
    return ok;
}

static bool vertex_ir(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out, bool sprites, bool full)
{
    if (!p || !s || !out || !s->vertex || p->uniforms > SL_VERTEX_UNIFORMS || s->attr_slots > 32 || s->nattr > 8 ||
        s->vary_slots > VARYINGS || p->nv > MAX_VALUES || p->nraw > MAX_VALUES) return false;
    if (sprites && s->vary_slots > VARYINGS-2) return false;
    /* Prefer an eight-row VPM record. Move whole matrix attributes,
     * then trailing fields, into the CS/VS FIFOs as needed. The draw
     * path verifies the actual divisor of each column before submission. */
    u8 rows[32];
    unsigned limit = (full ? 32 : ATTRS) - (sprites ? 2 : 0), left = s->attr_slots;
    if (full && left > limit) return false;
    u32 mask = 0;
    for (int pass = 0; pass < 2 && left > limit; ++pass) {
        for (u32 i = s->nattr; i && left > limit; --i) {
            const sl_field_t *f = &s->attr[i-1];
            bool matrix = f->type >= 0x8b5a && f->type <= 0x8b5c;
            if (matrix != (pass == 0)) continue;
            unsigned end = i == s->nattr ? s->attr_slots : s->attr[i].offset;
            if (end > s->attr_slots || f->offset >= end) return false;
            for (unsigned j = f->offset; j < end; ++j) mask |= 1u << j;
            left -= end - f->offset;
        }
    }
    unsigned packed = 0;
    for (unsigned j = 0; j < s->attr_slots; ++j)
        rows[j] = mask & (1u << j) ? 255 : packed++;
    if (packed > limit) return false;
    out->instance_mask = mask;
    out->attribute_words = sprites ? CZ_MAX((unsigned)ATTRS, packed+2) : (packed ? packed : 1);
    _Static_assert((unsigned)SL_VERTEX_UNIFORMS == SL_NATIVE_VERTEX_WORDS, "VS uniform layout");
    value_t *v = cz_malloc(CZ_MAX(1u, p->nv) * sizeof(*v));
    if (!v) return false;
    bool ok = build(p, s, v, &out->cs, true, sprites, rows, out->attribute_words) &&
              build(p, s, v, &out->vs, false, sprites, rows, out->attribute_words);
    cz_free(v);
    out->sprites = sprites;
    if (ok) {
        out->vary = s->vary_slots + (sprites ? 2 : 0);
        _Static_assert(SL_NATIVE_WORDS <= V3D_QS_MAX_WORDS, "vertex scratch capacity");
        u64 *scratch = cz_malloc(V3D_QS_MAX_WORDS * sizeof(*scratch));
        if (scratch) {
            pack_vertex(&out->cs, scratch);
            pack_vertex(&out->vs, scratch);
            cz_free(scratch);
        }
    }
    return ok;
}

static bool vertex(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out, bool sprites, bool full)
{
    if (!p || !s || !s->integer_ops) return vertex_ir(p, s, out, sprites, full);
    sl_prog_t lowered;
    if (!sl_uint_lower(p, &lowered)) return false;
    bool ok = vertex_ir(&lowered, s, out, sprites, full);
    sl_uint_done(&lowered);
    return ok;
}

bool sl_native_vertex(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out)
{
    return vertex(p, s, out, false, false) ||
           (s && s->attr_slots > ATTRS && vertex(p, s, out, false, true));
}

bool sl_native_sprite(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out)
{
    return vertex(p, s, out, true, false) ||
           (s && s->attr_slots > ATTRS-2 && vertex(p, s, out, true, true));
}

bool sl_native_vertex_vpm(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out, bool sprites)
{
    return vertex(p, s, out, sprites, true);
}
