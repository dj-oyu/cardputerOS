/* Lower graphics-stage unsigned operations before native allocation.
 * Keep the interpreter's IR immutable. Only products of two 16-bit
 * limbs reach the hardware MUL24 instruction. */
#include <string.h>

typedef struct {
    sl_prog_t *dst;
    u32 end, kend;
    bool failed;
} uint_ir_t;

static i32 ui_const(uint_ir_t *u, u32 bits)
{
    sl_prog_t *p = u->dst;
    if (p->nk == u->kend) { u->failed = true; return -1; }
    p->k[p->nk] = bits;
    return ~(i32)p->nk++;
}

static i32 ui_op(uint_ir_t *u, u8 op, i32 a, i32 b)
{
    sl_prog_t *p = u->dst;
    if (p->nraw == u->end) { u->failed = true; return 0; }
    i32 d = p->nv++;
    p->raw[p->nraw++] = (sl_ins_t){.op=op,.a=a,.b=b,.d=d};
    return d;
}

static i32 ui_reg(uint_ir_t *u, i32 x)
{
    return x < 0 ? ui_op(u, SL_MOV, x, 0) : x;
}

/* The middle column of the long product must retain its carry.
 * Adding the two full cross terms together would overflow. */
static i32 ui_product(uint_ir_t *u, i32 x, i32 y, bool high)
{
    i32 mask = ui_reg(u, ui_const(u, 65535));
    i32 bits = ui_reg(u, ui_const(u, 16));
    i32 xl = ui_op(u, SL_AND, x, mask);
    i32 xh = ui_op(u, SL_USHR, x, bits);
    i32 yl = ui_op(u, SL_AND, y, mask);
    i32 yh = ui_op(u, SL_USHR, y, bits);
    i32 ll = ui_op(u, SL_UMUL, xl, yl);
    i32 hl = ui_op(u, SL_UMUL, xh, yl);
    i32 lh = ui_op(u, SL_UMUL, xl, yh);
    if (!high) {
        i32 mid = ui_op(u, SL_IADD, hl, lh);
        return ui_op(u, SL_IADD, ll, ui_op(u, SL_USHL, mid, bits));
    }
    i32 a = ui_op(u, SL_IADD, hl, ui_op(u, SL_USHR, ll, bits));
    i32 b = ui_op(u, SL_IADD, lh, ui_op(u, SL_AND, a, mask));
    i32 hi = ui_op(u, SL_UMUL, xh, yh);
    hi = ui_op(u, SL_IADD, hi, ui_op(u, SL_USHR, a, bits));
    return ui_op(u, SL_IADD, hi, ui_op(u, SL_USHR, b, bits));
}

/* Round 2^(32+k)/d up. When the rounding error exceeds 2^k,
 * take one extra bit of precision. Fold its 33rd bit into a
 * non-overflowing average before the final shift. */
static i32 ui_div(uint_ir_t *u, i32 x, u32 d, bool mod)
{
    if (!d) return ui_const(u, 0);
    unsigned k = 31u - __builtin_clz(d);
    if (!(d & (d-1)))
        return mod ? ui_op(u, SL_AND, x, ui_const(u, d-1)) :
                     ui_op(u, SL_USHR, x, ui_const(u, k));
    u64 scale = 1ull << (32 + k);
    u32 m = scale / d, rem = scale % d;
    bool extra = d - rem >= (1u << k);
    if (extra) m = 2*m + ((u64)rem * 2 >= d);
    i32 mul = ui_reg(u, ui_const(u, m + 1));
    i32 q = ui_product(u, x, mul, true);
    if (extra) {
        i32 diff = ui_op(u, SL_USUB, x, q);
        q = ui_op(u, SL_IADD, q, ui_op(u, SL_USHR, diff, ui_const(u, 1)));
    }
    q = ui_op(u, SL_USHR, q, ui_const(u, k));
    if (!mod) return q;
    i32 prod = ui_product(u, q, ui_reg(u, ui_const(u, d)), false);
    return ui_op(u, SL_USUB, x, prod);
}

static void sl_uint_done(sl_prog_t *p)
{
    if (p->ins) cz_free(p->ins);
}

static bool sl_uint_lower(const sl_prog_t *p, sl_prog_t *dst)
{
    *dst = *p;
    dst->ins = NULL;
    u32 extra = 0;
    bool flow = false;
    for (u32 i=0; i<p->nraw; ++i) {
        const sl_ins_t *s = &p->raw[i];
        if (s->op >= SL_LOOP && s->op <= SL_ENDSKIP) flow = true;
        if (s->op == SL_UMUL || (s->op >= SL_ULT && s->op <= SL_UMAX)) extra += 16;
        if (s->op == SL_UDIV || s->op == SL_UMOD) {
            if (s->b >= 0) return false;
            extra += 40;
        }
        if (extra > 4096) return false;
    }
    if (!extra) return true;
    /* No relocation of branch targets in this straight-line pass. */
    if (flow || p->nraw > 4096 || p->nk > 4096) return false;
    uint_ir_t u = {.dst=dst,.end=p->nraw+extra,.kend=p->nk+extra};
    dst->ins = cz_malloc(u.end*sizeof(sl_ins_t) + u.kend*sizeof(u32));
    if (!dst->ins) return false;
    dst->raw = dst->ins;
    dst->k = (u32 *)(dst->raw + u.end);
    if (p->nk) memcpy(dst->k, p->k, p->nk*sizeof(u32));
    dst->nraw = 0;
    for (u32 i=0; i<p->nraw; ++i) {
        sl_ins_t s = p->raw[i];
        if (s.op == SL_UMUL || s.op == SL_UDIV || s.op == SL_UMOD ||
            (s.op >= SL_ULT && s.op <= SL_UMAX)) {
            i32 x = ui_reg(&u, s.a), r;
            if (s.op == SL_UDIV || s.op == SL_UMOD) {
                r = ui_div(&u, x, p->k[~s.b], s.op == SL_UMOD);
            } else {
                i32 y = ui_reg(&u, s.b);
                if (s.op == SL_UMUL) r = ui_product(&u, x, y, false);
                else {
                    /* Borrow = msb(x ^ ((x ^ y) | ((x-y) ^ y))). */
                    i32 xy = ui_op(&u, SL_XOR, x, y);
                    i32 t = ui_op(&u, SL_USUB, x, y);
                    t = ui_op(&u, SL_XOR, t, y);
                    t = ui_op(&u, SL_OR, xy, t);
                    t = ui_op(&u, SL_XOR, x, t);
                    t = ui_op(&u, SL_USHR, t, ui_const(&u, 31));
                    r = ui_op(&u, SL_USUB, ui_const(&u, 0), t);
                    if (s.op != SL_ULT)
                        r = ui_op(&u, SL_XOR, s.op == SL_UMIN ? y : x,
                                  ui_op(&u, SL_AND, xy, r));
                }
            }
            s = (sl_ins_t){.op=SL_MOV,.d=s.d,.a=r};
        }
        if (u.failed || dst->nraw >= u.end) { sl_uint_done(dst); return false; }
        dst->raw[dst->nraw++] = s;
    }
    return true;
}
