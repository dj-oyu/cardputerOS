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
    /* SL_VARY with no destination still consumes a scalar from the FIFO.
     * This covers VS outputs not referenced by the paired fragment shader. */
    for (u32 j = 0; j < vary; j++)
        ins[j] = (sl_ins_t){.op = SL_VARY, .a = (i32)j, .d = -1};
    for (u32 i = 0; i < p->nraw; i++) {
        sl_ins_t op = p->raw[i];
        /* Only admit integer operations with an exact QPU encoding. */
        if (op.op >= SL_UTOF && op.op <= SL_UMAX &&
            op.op != SL_UMUL && op.op != SL_UDIV && op.op != SL_USUB && op.op != SL_USHL && op.op != SL_USHR) return false;
        if (op.op == SL_LOD) return false;
        if (op.op == SL_VARY) {
            if ((u32)op.a < 4) {
                /* Read window coordinates only if live. Y needs one uniform
                 * in program order, even when the viewport is offset. */
                bool used = op.d >= 0 && s->discard == op.d;
                for (u32 t = i + 1; !used && t < p->nraw; ++t) {
                    i32 arg[3];
                    for (int k = 0, n = sl_reads(&p->raw[t], arg); k < n; k++)
                        if (arg[k] == op.d && op.d >= 0) used = true;
                }
                if (used) {
                    if (op.a == 1) {
                        if (fs->count >= SL_NATIVE_INPUTS) return false;
                        fs->input[fs->count++] = SL_NATIVE_HEIGHT;
                    }
                    op.cc = 0xfe;
                    ins[vary + i] = op;
                    continue;
                }
            } else if (op.a == SL_POINT_COORD || op.a == SL_POINT_COORD + 1) {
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
            if (op.cc == 0xff && op.op == SL_TEX) {
                if ((u32)op.c >= 4u*SL_NATIVE_TEXTURES || fs->count >= SL_NATIVE_INPUTS ||
                    !out->direct[op.c/4].w) return false;
                layers |= (s->array_mask | s->volume_mask) & (1u << (op.c/4));
                fs->input[fs->count++] = SL_NATIVE_HDR + op.c;
            } else {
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
            }
        } else if (op.op >= SL_LOOP && op.op <= SL_ENDSKIP) {
            op.b += (i32)vary;
        }
        ins[vary + i] = op;
    }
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

/* Direct TMU reads for tightly packed RGBA8 and RGBA32F levels.
 * The coordinate arithmetic runs on all sixteen lanes, including helper
 * fragments. Apply the final integer bounds independently of FP behaviour. */
typedef struct { i32 lo, hi, f; } axis_t;

static i32 real_const(uint_ir_t *u, float value)
{
    union { float f; u32 bits; } k = {.f=value};
    return ui_const(u,k.bits);
}

static i32 select_negative(uint_ir_t *u, i32 test, i32 yes, i32 no)
{
    i32 d = ui_op(u,SL_SEL,test,yes);
    if (!u->failed) {
        sl_ins_t *op = &u->dst->raw[u->dst->nraw-1];
        op->cc = SL_NS;
        op->c = no;
    }
    return d;
}

static i32 direct_bound(uint_ir_t *u, i32 a, unsigned n, unsigned wrap)
{
    i32 zero = ui_const(u,0), last = ui_const(u,n-1);
    i32 x = select_negative(u,a,wrap == SL_AXIS_REPEAT ? last : zero,a);
    i32 test = ui_op(u,SL_USUB,x,ui_const(u,n));
    return select_negative(u,test,x,wrap == SL_AXIS_REPEAT ? zero : last);
}

static axis_t direct_axis(uint_ir_t *u, i32 coord, unsigned n, unsigned wrap, bool linear, bool array)
{
    i32 x = ui_reg(u,coord);
    if (!array && wrap != SL_AXIS_CLAMP) {
        /* Above 2^24 all binary32 values are already even integers. */
        if (wrap == SL_AXIS_MIRROR) x = ui_op(u,SL_FMUL,x,real_const(u,.5f));
        x = ui_op(u,SL_FMIN,x,real_const(u,16777216.f));
        x = ui_op(u,SL_FMAX,x,real_const(u,-16777216.f));
        i32 whole = ui_op(u,SL_FTOI,x,0);
        i32 frac = ui_op(u,SL_FSUB,x,ui_op(u,SL_ITOF,whole,0));
        x = select_negative(u,frac,ui_op(u,SL_FADD,frac,real_const(u,1.f)),frac);
        if (wrap == SL_AXIS_MIRROR) {
            x = ui_op(u,SL_FADD,x,x);
            x = ui_op(u,SL_FMIN,x,ui_op(u,SL_FSUB,real_const(u,2.f),x));
        }
    }
    x = ui_op(u,SL_FMAX,x,ui_const(u,0));
    if (!array) x = ui_op(u,SL_FMUL,x,real_const(u,(float)n));
    x = ui_op(u,SL_FMIN,x,real_const(u,(float)(array ? n-1 : n)));
    if (linear || array) x = ui_op(u,SL_FADD,x,real_const(u,.5f));
    i32 right = ui_op(u,SL_FTOI,x,0);
    axis_t a = {0};
    if (linear) {
        a.f = ui_op(u,SL_FSUB,x,ui_op(u,SL_ITOF,right,0));
        a.lo = direct_bound(u,ui_op(u,SL_USUB,right,ui_const(u,1)),n,wrap);
        a.hi = direct_bound(u,right,n,wrap);
    } else {
        a.lo = direct_bound(u,right,n,wrap);
    }
    return a;
}

static i32 direct_stride(uint_ir_t *u, i32 x, unsigned size)
{
    if (size == 1) return x;
    if (!(size & (size-1))) return ui_op(u,SL_USHL,x,ui_const(u,__builtin_ctz(size)));
    /* RGB16F/RGB32F strides can multiply large linear indices.
     * Avoid truncating their high bits in MUL24. Row coordinates and
     * dimensions on the other hand are limited to 22 and 12 bits. */
    if (size == 6 || size == 12) {
        i32 three = ui_op(u,SL_IADD,x,ui_op(u,SL_IADD,x,x));
        return ui_op(u,SL_USHL,three,ui_const(u,size == 6 ? 1 : 2));
    }
    return ui_op(u,SL_UMUL,x,ui_const(u,size));
}

static i32 direct_mix(uint_ir_t *u, i32 a, i32 b, i32 f)
{
    i32 delta = ui_op(u,SL_FSUB,b,a);
    return ui_op(u,SL_FADD,a,ui_op(u,SL_FMUL,delta,f));
}

/* A half has 10 fraction bits and an exponent bias of 15. Its sign
 * can be applied after constructing a nonnegative binary32 value. */
static i32 direct_half(uint_ir_t *u, i32 word, unsigned high)
{
    i32 bits = high ? ui_op(u,SL_USHR,word,ui_const(u,16)) : word;
    i32 sign = ui_op(u,SL_AND,bits,ui_const(u,0x8000u));
    sign = ui_op(u,SL_USHL,sign,ui_const(u,16));
    i32 mag = ui_op(u,SL_AND,bits,ui_const(u,0x7fffu));
    i32 field = ui_op(u,SL_USHL,mag,ui_const(u,13));
    i32 normal = ui_op(u,SL_IADD,field,ui_const(u,112u<<23));
    i32 special = ui_op(u,SL_IADD,normal,ui_const(u,112u<<23));
    i32 exp = ui_op(u,SL_USUB,mag,ui_const(u,0x7c00));
    normal = select_negative(u,exp,normal,special);
    i32 denorm = ui_op(u,SL_ITOF,mag,0);
    denorm = ui_op(u,SL_FMUL,denorm,real_const(u,0x1p-24f));
    i32 test = ui_op(u,SL_USUB,mag,ui_const(u,1024));
    return ui_op(u,SL_OR,sign,select_negative(u,test,denorm,normal));
}

static i32 direct_word(uint_ir_t *u, unsigned sampler, unsigned part, i32 address)
{
    i32 raw = ui_op(u,SL_TEX,address,address);
    if (!u->failed) {
        sl_ins_t *load = &u->dst->raw[u->dst->nraw-1];
        load->cc = 0xff;
        load->c = 4*sampler + part;
    }
    return raw;
}

/* Subword reads are aligned down, then shifted to extract the selected
 * texel. The GL texture allocator zero-pads the last word. */
static i32 direct_small(uint_ir_t *u, unsigned sampler, i32 address)
{
    i32 aligned = ui_op(u,SL_AND,address,ui_const(u,~3u));
    i32 lane = ui_op(u,SL_AND,address,ui_const(u,3));
    i32 shift = ui_op(u,SL_USHL,lane,ui_const(u,3));
    i32 raw = direct_word(u,sampler,0,aligned);
    return ui_op(u,SL_USHR,raw,shift);
}

static i32 direct_normalized(uint_ir_t *u, i32 word, unsigned ch, bool rgb565)
{
    unsigned shift = rgb565 ? (ch == 0 ? 11 : ch == 1 ? 5 : 0) : 8*ch;
    if (shift) word = ui_op(u,SL_USHR,word,ui_const(u,shift));
    if (rgb565) {
        unsigned width = ch == 1 ? 6 : 5;
        word = ui_op(u,SL_AND,word,ui_const(u,(1u<<width)-1));
        i32 high = ui_op(u,SL_USHL,word,ui_const(u,8-width));
        i32 low = ui_op(u,SL_USHR,word,ui_const(u,2*width-8));
        word = ui_op(u,SL_OR,high,low);
    } else word = ui_op(u,SL_AND,word,ui_const(u,255));
    return ui_op(u,SL_FMUL,ui_op(u,SL_ITOF,word,0),real_const(u,1.f/255.f));
}

static bool direct_lookup(uint_ir_t *u, const sl_native_image_t *im, const sl_ins_t *op,
                          const sl_ins_t *channels, unsigned count, i32 result[4])
{
    bool level3 = op->op == SL_CUBE;
    /* One-texel axes have identical taps even for repeat and mirror.
     * Keep active axes contiguous so the mix tree never reads a dummy tap. */
    unsigned samples = 1;
    unsigned dx = im->linear && im->w > 1 ? samples : 0;
    samples += dx;
    unsigned dy = im->linear && im->h > 1 ? samples : 0;
    samples += dy;
    unsigned dz = im->linear && level3 && !im->array && im->depth > 1 ? samples : 0;
    samples += dz;
    axis_t x = direct_axis(u,op->a,im->w,im->wrap[0],dx != 0,false);
    axis_t y = direct_axis(u,op->b,im->h,im->wrap[1],dy != 0,false);
    axis_t z = {0};
    if (level3) z = direct_axis(u,op->c,im->depth,im->wrap[2],dz != 0,im->array);
    i32 values[4][8] = {{0}};
    bool packed = !im->fp;
    for (unsigned i=0; i<samples; ++i) {
        i32 row = i & dy ? y.hi : y.lo;
        if (level3) {
            i32 layer = direct_stride(u,i & dz ? z.hi : z.lo,im->h);
            row = ui_op(u,SL_IADD,layer,row);
        }
        i32 col = i & dx ? x.hi : x.lo;
        i32 pixel = ui_op(u,SL_IADD,direct_stride(u,row,im->w),col);
        i32 offset = direct_stride(u,pixel,im->word_bytes);
        i32 raw = -1;
        int prev = -1;
        for (unsigned k=0; k<count; ++k) {
            unsigned ch = channels[k].cc;
            if (ch > 3) return false;
            unsigned out = ch;
            if (im->channels == SL_CHANNELS_ALPHA) ch = out == 3 ? 0 : 4;
            if (im->channels == SL_CHANNELS_LUMINANCE) ch = out == 3 ? 1 : 0;
            if (ch >= im->components) {
                values[k][i] = ui_reg(u,real_const(u,out == 3 ? 1.f : 0.f));
                continue;
            }
            if (packed && im->word_bytes < 4) {
                if (prev < 0) {
                    raw = direct_small(u,op->cc,offset);
                    prev = 0;
                }
                values[k][i] = direct_normalized(u,raw,ch,im->channels == SL_CHANNELS_565);
                continue;
            }
            if (im->fp == 2 && (im->word_bytes & 3)) {
                i32 address = ch ? ui_op(u,SL_IADD,offset,ui_const(u,2*ch)) : offset;
                values[k][i] = direct_half(u,direct_small(u,op->cc,address),0);
                continue;
            }
            int part = packed ? 0 : im->fp == 2 ? ch/2 : ch;
            if (prev != part) {
                prev = part;
                raw = direct_word(u,op->cc,part,offset);
            }
            values[k][i] = ui_op(u,packed ? SL_BYTE : SL_MOV,raw,0);
            if (u->failed) return false;
            if (packed) u->dst->raw[u->dst->nraw-1].cc = ch;
            if (im->fp == 2) values[k][i] = direct_half(u,values[k][i],ch & 1);
        }
    }
    for (unsigned k=0; k<count; ++k) {
        i32 *v = values[k];
        for (unsigned i=1; i<samples; ++i) {
            /* Finish each subtree before beginning the next layer. */
            for (unsigned step=1; (i & step); step*=2) {
                unsigned first = i+1-2*step;
                i32 f = step == dx ? x.f : step == dy ? y.f : z.f;
                v[first] = direct_mix(u,v[first],v[first+step],f);
            }
        }
        if (u->failed) return false;
        result[k] = v[0];
    }
    return true;
}

static bool direct_lowered(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out,
                      const sl_native_image_t *images)
{
    if (!s->nsampler || s->nsampler > SL_NATIVE_TEXTURES || s->cube_mask ||
        p->nraw > SL_NATIVE_WORDS || p->nk > 4096) return false;
    unsigned descriptors = s->nsampler;
    u32 extra = 0;
    for (unsigned i=0; i<p->nraw; ++i) {
        const sl_ins_t *op = p->raw+i;
        if (op->op != SL_TEX && op->op != SL_CUBE) continue;
        if (op->cc >= s->nsampler) return false;
        const sl_native_image_t *im = images + op->cc;
        if (!im->w || !im->h || !im->depth || im->w > 2048 || im->h > 2048 ||
            im->depth > 2048 || !im->components || im->components > 4 ||
            !im->word_bytes || im->word_bytes > 16 ||
            (im->fp ? (im->fp != 2 && im->fp != 4) || im->fp*im->components != im->word_bytes :
                      im->word_bytes != 4 && im->word_bytes != 2 && im->word_bytes != 1) ||
            (u64)im->w*im->h*im->depth*im->word_bytes > 0x7fffffffu) return false;
        if (im->next_mip) {
            if (im->next_mip <= s->nsampler || im->next_mip > SL_NATIVE_TEXTURES ||
                !(im->fraction > 0 && im->fraction < 1)) return false;
            const sl_native_image_t *next = images + im->next_mip - 1;
            if (next->w != (im->w > 1 ? im->w/2 : 1) || next->h != (im->h > 1 ? im->h/2 : 1) ||
                next->depth != (im->array || im->depth == 1 ? im->depth : im->depth/2) ||
                next->word_bytes != im->word_bytes || next->components != im->components ||
                next->fp != im->fp || next->channels != im->channels || next->array != im->array)
                return false;
            if (descriptors < im->next_mip) descriptors = im->next_mip;
        }
        extra += (im->next_mip ? 2 : 1) * (im->linear ? (im->fp == 2 ? 1024 : 512) : (im->fp == 2 ? 224 : 128));
    }
    if (!extra) return false;
    if (extra > SL_NATIVE_WORDS + 16) extra = SL_NATIVE_WORDS + 16;
    sl_prog_t tmp = *p;
    uint_ir_t u = {.dst=&tmp,.end=p->nraw+extra,.kend=p->nk+extra};
    tmp.raw = cz_malloc(u.end*sizeof(sl_ins_t) + u.kend*sizeof(u32));
    if (!tmp.raw) return false;
    tmp.k = (u32 *)(tmp.raw + u.end);
    if (p->nk) memcpy(tmp.k,p->k,p->nk*sizeof(u32));
    tmp.nraw = 0;
    bool ok = false;
    for (u32 i=0; i<p->nraw; ++i) {
        const sl_ins_t *op = p->raw+i;
        if (op->op == SL_LOD) {
            if (tmp.nraw >= u.end) goto done;
            tmp.raw[tmp.nraw++] = (sl_ins_t){.op=SL_MOV,.d=op->d,.a=op->a};
            continue;
        }
        if (op->op == SL_TEX || op->op == SL_CUBE) {
            unsigned count = 0;
            while (i+count+1 < p->nraw && p->raw[i+count+1].op == SL_BYTE &&
                   p->raw[i+count+1].a == op->d) count++;
            const sl_native_image_t *im = images+op->cc;
            i32 lo[4], hi[4];
            if (count > 4 || !count || !direct_lookup(&u,im,op,op+1,count,lo)) goto done;
            if (im->next_mip) {
                sl_ins_t second = *op;
                second.cc = im->next_mip - 1;
                if (!direct_lookup(&u,images+second.cc,&second,op+1,count,hi)) goto done;
                i32 f = real_const(&u,im->fraction);
                for (unsigned k=0; k<count; ++k) lo[k] = direct_mix(&u,lo[k],hi[k],f);
            }
            for (unsigned k=0; k<count; ++k) {
                if (u.failed || tmp.nraw >= u.end) goto done;
                tmp.raw[tmp.nraw++] = (sl_ins_t){.op=SL_MOV,.d=op[1+k].d,.a=lo[k]};
            }
            i += count;
        } else {
            if (op->op == SL_BYTE || tmp.nraw >= u.end) goto done;
            tmp.raw[tmp.nraw++] = *op;
        }
    }
    memset(out->direct,0,sizeof(out->direct));
    memcpy(out->direct,images,sizeof(*images)*descriptors);
    if (ui_relocate(&tmp)) ok = fs_lowered(&tmp,s,from,out);
done:
    cz_free(tmp.raw);
    return ok;
}

bool sl_native_direct(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out,
                      const sl_native_image_t *images)
{
    sl_prog_t lowered;
    if (!sl_uint_lower(p,&lowered)) return false;
    bool ok = direct_lowered(&lowered,s,from,out,images);
    sl_uint_done(&lowered);
    return ok;
}

/* Recover implicit derivatives when each texture coordinate is constant
 * across the draw or an unmodified fragment X/Y. Record the axis, not
 * its size, as the same program can sample different texture shapes. */
static u8 direct_gradient(const sl_prog_t *p, unsigned index)
{
    const sl_ins_t *t = p->raw+index;
    unsigned mask = 0;
    for (unsigned k=0; k<(t->op == SL_TEX ? 2u : 3u); ++k) {
        i32 id = k == 0 ? t->a : k == 1 ? t->b : t->c;
        if (id < 0) continue;
        int axis = -1;
        for (unsigned i=0; i<index; ++i) {
            const sl_ins_t *d = p->raw+i;
            if (d->d != id) continue;
            if (d->op == SL_UNIF) axis = 0;
            if (d->op == SL_VARY && (unsigned)d->a < 2) axis = d->a+1;
        }
        if (axis < 0) return 255;
        mask |= (unsigned)axis << (2*k);
    }
    return mask;
}

static void direct_lods(const sl_prog_t *p, sl_native_t *out)
{
    out->implicit_mask = out->lod_mask = 0;
    for (u32 i=0; i<p->nraw; ++i) {
        const sl_ins_t *t = p->raw+i;
        if ((t->op != SL_TEX && t->op != SL_CUBE) || t->cc >= SL_NATIVE_TEXTURES) continue;
        unsigned j = t->cc, bit = 1u << j;
        u8 selector = 0;
        u32 bits = 0;
        bool explicit_lod = i && t[-1].op == SL_LOD;
        if (explicit_lod) {
            i32 id = t[-1].b;
            selector = 255;
            if (id < 0 && (u32)~id < p->nk) {
                bits = p->k[~id];
                selector = 0;
            } else for (u32 k=0; k<i; ++k) {
                const sl_ins_t *d = p->raw+k;
                if (d->d == id && d->op == SL_UNIF && (u32)d->a < SL_MAX_UNIFORMS)
                    selector = d->a+1;
            }
        }
        if (explicit_lod) {
            if ((out->lod_mask & bit) && (selector != out->lod_selector[j] ||
                bits != out->lod_bits[j])) selector = 255;
            out->lod_selector[j] = selector;
            out->lod_bits[j] = bits;
            out->lod_mask |= bit;
        } else {
            u8 axis = direct_gradient(p,i);
            if ((out->implicit_mask & bit) && axis != out->gradient[j]) axis = 255;
            out->gradient[j] = axis;
            out->implicit_mask |= bit;
        }
    }
}

bool sl_native_fragment(const sl_prog_t *p, const sl_stage_t *s, const u8 *from, sl_native_t *out)
{
    sl_prog_t lowered;
    direct_lods(p,out);
    if (!sl_uint_lower(p, &lowered)) {
        out->fs.words = out->fs.count = 0;
        return false;
    }
    bool ok = fs_lowered(&lowered, s, from, out);
    sl_uint_done(&lowered);
    return ok;
}
