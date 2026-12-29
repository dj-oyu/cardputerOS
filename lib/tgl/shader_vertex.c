/* Lower linked vertex IR to a VC4 coordinate program for the binner
 * and a vertex program for the renderer. Both use identical clip math.
 * The coordinate program drops the varying expressions and their uniforms. */
#include "shader_native.h"
#include "../../drivers/vc/v3d_vs_shader.h"
#include <cz/mem.h>
#include <cz/v3d.h>
#include <string.h>

enum { ATTRS = 8, VARYINGS = 8, MAX_VALUES = 4096 };

typedef struct {
    u16 last;                 /* one-based final use, 0 when not needed */
    u8 reg;
} value_t;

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
    if (s->op == SL_MOV) {
        QX_MOV(dst, x);
    } else if (s->op >= SL_FADD && s->op <= SL_XOR) {
        qx_alu(a, false, ops[s->op], QPU_COND_ALWAYS, false, dst, x, y);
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
static void screen(qpu_asm_t *a)
{
    QX_MUL(QR_R0, QRB(4), QR_R4);
    QX_MUL(QR_R0, QR_R0, QX_USRC);
    QX_MUL(QR_R0, QR_R0, QX_SIMM(QPU_SIMM_8_0));
    QX_A(FTOI, QR_R0, QR_R0, QR_R0);
    QX_A(AND, QR_R0, QR_R0, QRA(5));
    QX_MUL(QR_R1, QRB(5), QR_R4);
    QX_MUL(QR_R1, QR_R1, QX_USRC);
    QX_MUL(QR_R1, QR_R1, QX_SIMM(QPU_SIMM_8_0));
    QX_A(FSUB, QR_R1, QX_SIMM(0), QR_R1);
    QX_A(FTOI, QR_R1, QR_R1, QR_R1);
    QX_A(SHL, QR_R1, QR_R1, QX_SIMM(16));
    QX_A(OR, QR_VPM_WR, QR_R0, QR_R1);
    QX_MUL(QR_R2, QRB(6), QR_R4);
    QX_MUL(QR_R2, QR_R2, QX_SIMM(QPU_SIMM_0_5));
    QX_A(FADD, QR_VPM_WR, QR_R2, QX_SIMM(QPU_SIMM_0_5));
    QX_MOV(QR_VPM_WR, QR_R4);
}

static bool build(const sl_prog_t *p, const sl_stage_t *s, value_t *v,
                  sl_native_code_t *out, bool coord, bool sprites)
{
    out->words = out->count = 0;
    memset(v, 0, p->nv * sizeof(*v));
    if (sprites && !mark(p, v, s->point_size, p->nraw + 1)) return false;
    u32 outputs = 4 + (coord ? 0 : s->vary_slots);
    for (u32 k = 0; k < outputs; k++) {
        i32 id = k < 4 ? s->position[k] : s->outputs[k-4];
        if (!mark(p, v, id, p->nraw + 1)) return false;
    }
    for (u32 i = p->nraw; i > 0; i--) {
        const sl_ins_t *ins = &p->raw[i-1];
        if (ins->op == SL_ALPHA || ins->op == SL_COLOR || ins->op == SL_NOP) continue;
        if (ins->op >= SL_LOOP || (u32)ins->d >= p->nv) return false;
        if (!v[ins->d].last) continue;
        i32 src[3];
        for (int j = 0, n = sl_reads(ins, src); j < n; j++)
            if (!mark(p, v, src[j], i)) return false;
    }

    qpu_asm_t asm_buf = { out->code, 0, SL_NATIVE_WORDS, -1, -1, 0 };
    qpu_asm_t *a = &asm_buf;
    /* Sprite corner offsets occupy the final two rows. Ordinary triangles
     * need only the interface's actual attribute slots, even for padded VBOs. */
    int inputs = sprites ? ATTRS : (s->attr_slots ? (int)s->attr_slots : 1);
    QX_LDU(QR_VR_SETUP, v3d_vpm_setup(inputs, 0));
    QX_LDU(QR_VW_SETUP, v3d_vpm_setup(0, 0));
    QX_LDU(QRA(5), 0xffffu);
    for (int j = 0; j < inputs; j++) QX_MOV(QRA(16+j), QR_VPM_RD);
    u16 until[64] = {0};
    for (u32 i = 0; i < p->nraw; i++) {
        const sl_ins_t *ins = &p->raw[i];
        if (ins->op == SL_ALPHA || ins->op == SL_COLOR || ins->op == SL_NOP) continue;
        value_t *result = &v[ins->d];
        if (!result->last) continue;
        if (result->reg || a->n >= a->cap) return false;
        if (ins->op == SL_VARY) {
            if (ins->a < 4 || (u32)ins->a - 4 >= s->attr_slots) return false;
            result->reg = QRA(16 + ins->a - 4);
            continue;
        }
        int reg = alloc_reg(until, i + 1, result->last);
        if (reg < 0) return false;
        if (ins->op == SL_UNIF) {
            if (out->count >= SL_NATIVE_INPUTS-(sprites ? 4u : 2u) || (u32)ins->a >= SL_MAX_UNIFORMS) return false;
            out->input[out->count++] = ins->a;
            QX_MOV(reg, QX_USRC);
        } else if (!expression(a, p, v, ins, reg)) {
            return false;
        }
        result->reg = reg;
    }
    for (u32 k = 0; k < outputs; k++) {
        i32 id = k < 4 ? s->position[k] : s->outputs[k-4];
        if (id >= 0 && !v[id].reg) return false;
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
            QX_MUL(QR_R1, QR_R2, QRA(22+j));
            QX_MUL(QR_R1, QR_R1, QX_USRC);
            QX_A(FADD, QRB(4+j), QRB(4+j), QR_R1);
        }
    }
    QX_MOV(QR_SFU_RCP, QRB(7));
    if (coord)
        for (int k = 0; k < 4; k++) QX_MOV(QR_VPM_WR, QRB(4+k));
    out->input[out->count++] = SL_NATIVE_WIDTH;
    out->input[out->count++] = SL_NATIVE_HEIGHT;
    screen(a);
    if (!coord)
        for (u32 k = 0; k < s->vary_slots; k++) move_value(a, p, v, QR_VPM_WR, s->outputs[k]);
    if (!coord && sprites) {
        QX_A(FADD, QR_R0, QRA(22), QX_SIMM(QPU_SIMM_1_0));
        QX_MUL(QR_VPM_WR, QR_R0, QX_SIMM(QPU_SIMM_0_5));
        QX_A(FSUB, QR_R0, QX_SIMM(QPU_SIMM_1_0), QRA(23));
        QX_MUL(QR_VPM_WR, QR_R0, QX_SIMM(QPU_SIMM_0_5));
    }
    v3d_vs_emit_end(a);
    if (a->n > a->cap) return false;
    out->words = a->n;
    return true;
}

/* The common scheduler preserves the VPM and uniform FIFOs and the
 * SFU latencies. It may expand a stream to V3D_QS_MAX_WORDS, larger than
 * the linked shader record. Never schedule into the record directly. */
static void pack_vertex(sl_native_code_t *out, u64 *scratch)
{
    memcpy(scratch, out->code, out->words * sizeof(*scratch));
    u32 packed = cz_v3d_pack(scratch, out->words);
    if (packed && packed < out->words) {
        memcpy(out->code, scratch, packed * sizeof(*scratch));
        out->words = packed;
    }
}

static bool vertex(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out, bool sprites)
{
    if (!p || !s || !out || !s->vertex || s->integer_ops || p->uniforms > SL_MAX_UNIFORMS || s->attr_slots > ATTRS ||
        s->vary_slots > VARYINGS || p->nv > MAX_VALUES || p->nraw > MAX_VALUES) return false;
    if (sprites && (s->attr_slots > ATTRS-2 || s->vary_slots > VARYINGS-2)) return false;
    value_t *v = cz_malloc(CZ_MAX(1u, p->nv) * sizeof(*v));
    if (!v) return false;
    bool ok = build(p, s, v, &out->cs, true, sprites) && build(p, s, v, &out->vs, false, sprites);
    cz_free(v);
    out->sprites = sprites;
    out->attribute_words = sprites ? ATTRS : (s->attr_slots ? s->attr_slots : 1);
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

bool sl_native_vertex(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out)
{
    return vertex(p, s, out, false);
}

bool sl_native_sprite(const sl_prog_t *p, const sl_stage_t *s, sl_native_t *out)
{
    return vertex(p, s, out, true);
}
