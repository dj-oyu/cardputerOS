/* WebGL fragment stage adapter. The QPU consumes interpolants in vertex
 * output order and writes TMU coordinates in (R), T, S order. */
#include "shader_native.h"
#include <cz/mem.h>
#include "shader_uint.inc"

static bool fs_inputs(const sl_prog_t *p, const sl_stage_t *s, const u8 *from,
                      sl_ins_t *ins, sl_native_t *out)
{
    sl_native_code_t *fs = &out->fs;
    const u32 vary = out->vary;
    unsigned layers = 0;
    i32 coord[4] = {-1, -1, -1, -1};
    /* SL_VARY with no destination still consumes a scalar from the FIFO.
     * This covers VS outputs not referenced by the paired fragment shader. */
    for (u32 j = 0; j < vary; j++)
        ins[j] = (sl_ins_t){.op = SL_VARY, .a = (i32)j, .d = -1};
    for (u32 i = 0; i < p->nraw; i++) {
        sl_ins_t op = p->raw[i];
        /* Only admit integer operations with an exact QPU encoding. */
        if (op.op >= SL_UTOF && op.op <= SL_UMAX &&
            op.op != SL_UMUL && op.op != SL_USUB && op.op != SL_USHL && op.op != SL_USHR) return false;
        if (op.op == SL_LOD) return false;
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
        } else if (op.op == SL_TEX || op.op == SL_CUBE) {
            if (op.cc >= s->nsampler) return false;
            const unsigned bit = 1u << op.cc;
            if ((s->volume_mask | s->array_mask) & bit) {
                /* Each TMU descriptor names one slice. A varying Z, or two
                 * distinct selections on one sampler, needs scalar sampling. */
                if (op.op != SL_CUBE) return false;
                unsigned selector = 0, bits = 0;
                if (op.c < 0) {
                    if ((u32)~op.c >= p->nk) return false;
                    bits = p->k[~op.c];
                } else {
                    for (u32 k = 0; k < i; ++k) {
                        const sl_ins_t *z = p->raw + k;
                        if (z->d != op.c) continue;
                        if (z->op != SL_UNIF || (u32)z->a >= SL_MAX_UNIFORMS || selector) return false;
                        selector = z->a + 1;
                    }
                    if (!selector) return false;
                }
                if ((layers & bit) && (out->layer_selector[op.cc] != selector ||
                                      out->layer_bits[op.cc] != bits)) return false;
                out->layer_selector[op.cc] = selector;
                out->layer_bits[op.cc] = bits;
                layers |= bit;
                op.op = SL_TEX;
                op.c = 0;
            }
            bool cube = op.op == SL_CUBE;
            if (cube != !!(s->cube_mask & (1u << op.cc)) ||
                fs->count + 2u + cube > SL_NATIVE_INPUTS) return false;
            fs->input[fs->count++] = SL_NATIVE_TEX0 + 2 * op.cc;
            fs->input[fs->count++] = SL_NATIVE_TEX1 + 2 * op.cc;
            if (cube) fs->input[fs->count++] = SL_NATIVE_CUBE_STRIDE;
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
    return layers == (s->volume_mask | s->array_mask);
}

static bool fs_lowered(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out)
{
    sl_native_code_t *fs = &out->fs;
    fs->words = fs->count = 0;
    if (s->vertex || out->vary > 8 || s->vary_slots > out->vary || s->nsampler > SL_NATIVE_TEXTURES ||
        p->nraw < 2 || p->nraw > SL_NATIVE_WORDS + 16 ||
        p->raw[p->nraw - 2].op != SL_ALPHA || p->raw[p->nraw - 1].op != SL_COLOR) return false;

    u32 n = out->vary + p->nraw;
    unsigned cubes = 0;
    for (u32 i = 0; i < p->nraw; ++i) {
        if (p->raw[i].op != SL_CUBE) continue;
        if (p->raw[i].cc >= s->nsampler) return false;
        cubes += !!(s->cube_mask & (1u << p->raw[i].cc));
    }
    if (cubes > SL_MAX_LOOKUPS) return false;
    sl_ins_t *ins = cz_malloc((n + 9 * cubes + 1) * sizeof(*ins));
    if (!ins) return false;
    if (fs_inputs(p, s, from, ins, out)) {
        u32 nv = p->nv;
        /* AG100-R p44. Divide by max(abs(direction)), not its length.
         * Texture reads are outside all control regions, so each branch
         * and its destination move together. Materialize literals before
         * MAXABS as only one source can use the scratch accumulator. */
        u32 extra = 9 * cubes;
        n += extra;
        for (u32 i = n - extra; extra && i; ) {
            sl_ins_t op = ins[--i];
            if (op.op >= SL_LOOP && op.op <= SL_ENDSKIP) op.b += extra;
            if (op.op == SL_CUBE) {
                extra -= 9;
                sl_ins_t *v = ins + i + extra;
                i32 r = nv;
                nv += 9;
                v[0] = (sl_ins_t){.op=SL_MOV, .d=r, .a=op.a};
                v[1] = (sl_ins_t){.op=SL_MOV, .d=r+1, .a=op.b};
                v[2] = (sl_ins_t){.op=SL_MOV, .d=r+2, .a=op.c};
                v[3] = (sl_ins_t){.op=SL_MAXABS, .d=r+3, .a=r, .b=r+1};
                v[4] = (sl_ins_t){.op=SL_MAXABS, .d=r+4, .a=r+3, .b=r+2};
                v[5] = (sl_ins_t){.op=SL_RCP, .d=r+5, .a=r+4};
                for (int j = 0; j < 3; ++j)
                    v[6+j] = (sl_ins_t){.op=SL_FMUL, .d=r+6+j, .a=r+j, .b=r+5};
                op.a = r+6;
                op.b = r+7;
                op.c = r+8;
                v[9] = op;
            } else ins[i + extra] = op;
        }
        const bool conditional = s->discard >= 0 || p->k[~s->discard] != 0;
        if (conditional) {
            /* Keep discard live through register allocation. The emitter
             * predicates both TLB writes on a zero value. */
            ins[n] = ins[n - 1];
            ins[n - 1] = ins[n - 2];
            ins[n - 2] = (sl_ins_t){.op = SL_ALPHA, .d = -1, .a = s->discard};
            n++;
        }
        fs->words = sl_qpu_fragment(ins, n, nv, p->k, conditional, fs->code, SL_NATIVE_WORDS);
    }
    cz_free(ins);
    if (!fs->words) fs->count = 0;
    return fs->words != 0;
}

bool sl_native_fragment(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out)
{
    sl_prog_t lowered;
    if (!sl_uint_lower(p, &lowered)) {
        out->fs.words = out->fs.count = 0;
        return false;
    }
    bool ok = fs_lowered(&lowered, s, from, out);
    sl_uint_done(&lowered);
    return ok;
}
