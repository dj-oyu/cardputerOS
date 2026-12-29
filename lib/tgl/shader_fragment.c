/* WebGL fragment stage adapter. The QPU consumes interpolants in vertex
 * output order and consumes the two TMU parameters on writes of T and S. */
#include "shader_native.h"
#include <cz/mem.h>

static bool fs_inputs(const sl_prog_t *p, const sl_stage_t *s, const u8 *from,
                      sl_ins_t *ins, sl_native_t *out)
{
    sl_native_code_t *fs = &out->fs;
    const u32 vary = out->vary;
    i32 coord[4] = {-1, -1, -1, -1};
    /* SL_VARY with no destination still consumes a scalar from the FIFO.
     * This covers VS outputs not referenced by the paired fragment shader. */
    for (u32 j = 0; j < vary; j++)
        ins[j] = (sl_ins_t){.op = SL_VARY, .a = (i32)j, .d = -1};
    for (u32 i = 0; i < p->nraw; i++) {
        sl_ins_t op = p->raw[i];
        if (op.op == SL_VARY) {
            if ((u32)op.a < 4) coord[op.a] = op.d;
            else if (op.a == SL_POINT_COORD || op.a == SL_POINT_COORD + 1) {
                if (!out->sprites || vary < 2) return false;
                ins[vary - 2 + op.a - SL_POINT_COORD].d = op.d;
            } else {
                u32 id = (u32)op.a - 4;
                if (id >= s->vary_slots || !from || from[id] >= vary) return false;
                sl_ins_t *v = &ins[from[id]];
                if (v->d >= 0) return false;
                v->d = op.d;
            }
            op = (sl_ins_t){.op = SL_NOP, .d = -1};
        } else if (op.op == SL_UNIF) {
            if ((u32)op.a >= SL_MAX_UNIFORMS || fs->count >= SL_NATIVE_INPUTS) return false;
            fs->input[fs->count++] = (u16)op.a;
        } else if (op.op == SL_TEX) {
            if (op.cc >= s->nsampler || fs->count + 2 > SL_NATIVE_INPUTS) return false;
            fs->input[fs->count++] = SL_NATIVE_TEX0 + 2 * op.cc;
            fs->input[fs->count++] = SL_NATIVE_TEX1 + 2 * op.cc;
        } else if (op.op >= SL_LOOP && op.op <= SL_ENDSKIP) {
            op.b += (i32)vary;
        }
        /* gl_FragCoord is retained by the generic sweeper even if unused.
         * It is not a varying and cannot be supplied from the VS. */
        i32 operand[3];
        for (int k = 0, n = sl_reads(&op, operand); k < n; k++)
            for (int j = 0; j < 4; j++)
                if (coord[j] >= 0 && operand[k] == coord[j]) return false;
        ins[vary + i] = op;
    }
    for (int j = 0; j < 4; j++)
        if (coord[j] >= 0 && s->discard == coord[j]) return false;
    return true;
}

bool sl_native_fragment(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out)
{
    sl_native_code_t *fs = &out->fs;
    fs->words = fs->count = 0;
    if (s->vertex || s->cube_mask || out->vary > 8 || s->vary_slots > out->vary || s->nsampler > SL_NATIVE_TEXTURES ||
        p->nraw < 2 || p->nraw > SL_NATIVE_WORDS + 16 ||
        p->raw[p->nraw - 2].op != SL_ALPHA || p->raw[p->nraw - 1].op != SL_COLOR) return false;

    u32 n = out->vary + p->nraw;
    sl_ins_t *ins = cz_malloc((n + 1) * sizeof(*ins));
    if (!ins) return false;
    if (fs_inputs(p, s, from, ins, out)) {
        const bool conditional = s->discard >= 0 || p->k[~s->discard] != 0;
        if (conditional) {
            /* Keep discard live through register allocation. The emitter
             * predicates both TLB writes on a zero value. */
            ins[n] = ins[n - 1];
            ins[n - 1] = ins[n - 2];
            ins[n - 2] = (sl_ins_t){.op = SL_ALPHA, .d = -1, .a = s->discard};
            n++;
        }
        fs->words = sl_qpu_fragment(ins, n, p->nv, p->k, conditional, fs->code, SL_NATIVE_WORDS);
    }
    cz_free(ins);
    if (!fs->words) fs->count = 0;
    return fs->words != 0;
}
