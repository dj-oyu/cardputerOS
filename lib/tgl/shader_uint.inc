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

/* ITOF is signed. Convert at most 24 significant bits and add the
 * scale to the binary32 exponent. Explicit nearest-even rounding also
 * handles 0xffffffff rounding up to 2^32. The exponent of x >> 8 is
 * exact because the shifted value is always representable. */
static i32 ui_float(uint_ir_t *u, i32 x)
{
    i32 hi = ui_op(u, SL_USHR, x, ui_const(u, 8));
    i32 exp = ui_op(u, SL_USHR, ui_op(u, SL_ITOF, hi, 0), ui_const(u, 23));
    i32 n = ui_op(u, SL_USUB, exp, ui_const(u, 127 + 23 - 8));
    /* Clamp negative shifts to zero using the sign bit. */
    i32 neg = ui_op(u, SL_USHR, n, ui_const(u, 31));
    i32 shift = ui_op(u, SL_AND, n, ui_op(u, SL_USUB, neg, ui_const(u, 1)));
    i32 one = ui_reg(u, ui_const(u, 1));
    i32 unit = ui_op(u, SL_USHL, one, shift);
    i32 half = ui_op(u, SL_USHR, unit, one);
    i32 mant = ui_op(u, SL_USHR, x, shift);
    i32 lo = ui_op(u, SL_AND, x, ui_op(u, SL_USUB, unit, one));
    i32 odd = ui_op(u, SL_AND, mant, one);
    i32 bias = ui_op(u, SL_IADD, ui_op(u, SL_USUB, half, one), odd);
    i32 carry = ui_op(u, SL_USHR, ui_op(u, SL_IADD, lo, bias), shift);
    /* When shift is zero the mantissa is exact and bias may underflow. */
    carry = ui_op(u, SL_AND, carry, ui_op(u, SL_USUB, unit, one));
    i32 rounded = ui_op(u, SL_IADD, mant, carry);
    i32 scale = ui_op(u, SL_USHL, shift, ui_const(u, 23));
    return ui_op(u, SL_IADD, ui_op(u, SL_ITOF, rounded, 0), scale);
}

static void sl_uint_done(sl_prog_t *p)
{
    if (p->ins) cz_free(p->ins);
}

/* Expansion changes instruction indices but not the nesting of control
 * regions. Pair the endpoints again for live-range analysis, and charge
 * the unrolled divider against the existing per-invocation loop budget. */
static bool ui_relocate(sl_prog_t *p)
{
    u32 open[64], depth = 0;
    u64 trips = 1, divide_cost = 0, outer[64];
    for (u32 i=0; i<p->nraw; ++i) {
        sl_ins_t *s = p->raw + i;
        if (s->op == SL_LOOP || s->op == SL_SKIP) {
            if (depth == 64) return false;
            open[depth] = i;
            outer[depth++] = trips;
            if (s->op == SL_LOOP) trips = CZ_MIN(trips * (u64)s->c, 1u << 24);
        } else if (s->op == SL_ENDLOOP || s->op == SL_ENDSKIP) {
            if (!depth) return false;
            s->b = open[--depth];
            p->raw[s->b].b = i;
            trips = outer[depth];
        } else if (s->op == SL_UDIV) {
            divide_cost += 280 * trips;
        }
    }
    return !depth && divide_cost + sl_cost(p->raw, p->nraw) <= SL_MAX_COST;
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
        if (s->op == SL_UTOF) extra += 26;
        if (s->op == SL_UMUL || (s->op >= SL_ULT && s->op <= SL_UMAX)) extra += 16;
        if (s->op == SL_UDIV || s->op == SL_UMOD) {
            extra += 40;
        }
        if (extra > 4096) return false;
    }
    if (!extra) return true;
    if (p->nraw > 4096 || p->nk > 4096) return false;
    uint_ir_t u = {.dst=dst,.end=p->nraw+extra,.kend=p->nk+extra};
    dst->ins = cz_malloc(u.end*sizeof(sl_ins_t) + u.kend*sizeof(u32));
    if (!dst->ins) return false;
    dst->raw = dst->ins;
    dst->k = (u32 *)(dst->raw + u.end);
    if (p->nk) memcpy(dst->k, p->k, p->nk*sizeof(u32));
    dst->nraw = 0;
    i32 dividend = 0, divisor = 0, quotient = -1;
    for (u32 i=0; i<p->nraw; ++i) {
        sl_ins_t s = p->raw[i];
        /* A branch can skip a prior division. Loop-carried values can
         * also redefine either operand without changing its IR number. */
        if ((s.op >= SL_LOOP && s.op <= SL_ENDSKIP) ||
            (s.d >= 0 && (s.d == dividend || s.d == divisor))) quotient = -1;
        if (s.op == SL_UTOF) {
            i32 result = ui_float(&u, ui_reg(&u, s.a));
            s = (sl_ins_t){.op=SL_MOV,.d=s.d,.a=result};
        } else if (s.op == SL_UMUL || s.op == SL_UDIV || s.op == SL_UMOD ||
            (s.op >= SL_ULT && s.op <= SL_UMAX)) {
            i32 x = ui_reg(&u, s.a), r;
            if (s.op == SL_UDIV || s.op == SL_UMOD) {
                if (s.b < 0) r = ui_div(&u, x, p->k[~s.b], s.op == SL_UMOD);
                else {
                    /* Use one restoring division for a quotient/remainder
                     * pair. Retain SSA IDs, not physical registers. */
                    if (quotient < 0 || dividend != s.a || divisor != s.b) {
                        dividend = s.a;
                        divisor = s.b;
                        quotient = ui_op(&u, SL_UDIV, x, divisor);
                    }
                    r = quotient;
                    if (s.op == SL_UMOD) {
                        i32 prod = ui_product(&u, quotient, divisor, false);
                        i32 rem = ui_op(&u, SL_USUB, x, prod);
                        if (dst->nraw >= u.end) { sl_uint_done(dst); return false; }
                        r = dst->nv++;
                        dst->raw[dst->nraw++] = (sl_ins_t){.op=SL_SEL,.cc=SL_ZC,.d=r,
                            .a=divisor,.b=rem,.c=ui_const(&u,0)};
                    }
                }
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
    if (flow && !ui_relocate(dst)) { sl_uint_done(dst); return false; }
    return true;
}
