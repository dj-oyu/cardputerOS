/* Private CPU and VC4 comparison kernels. Arithmetic probes use finite,
 * binary-exact floats. Logical probes compare all 32 bits, including NaNs. */
#pragma once
#include <cz/types.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include <cz/vc_vadd.h>

static inline const char *vc_vec_name(vc_vec_op op)
{
    static const char *const names[] = {"add", "sub", "mul", "min", "max", "and", "or", "xor"};
    return (unsigned)op < VC_VEC_COUNT ? names[op] : "invalid";
}

static inline float vc_vec_ref(vc_vec_op op, float a, float b)
{
    switch (op) {
    case VC_VEC_ADD: return a + b;
    case VC_VEC_SUB: return a - b;
    case VC_VEC_MUL: return a * b;
    case VC_VEC_MIN: return a < b ? a : b;
    case VC_VEC_MAX: return a > b ? a : b;
    case VC_VEC_AND:
    case VC_VEC_OR:
    case VC_VEC_XOR: {
        u32 x, y;
        __builtin_memcpy(&x, &a, sizeof(x));
        __builtin_memcpy(&y, &b, sizeof(y));
        u32 bits = op == VC_VEC_AND ? x & y : op == VC_VEC_OR ? x | y : x ^ y;
        __builtin_memcpy(&a, &bits, sizeof(a));
        return a;
    }
    default: return 0.0f;
    }
}

/* Select once per array. Exact aliasing with either input is supported. */
static inline void vc_vec_neon(vc_vec_op op, float *out, const float *a,
                               const float *b, unsigned n)
{
    if ((unsigned)op >= VC_VEC_COUNT) return;
    unsigned i = 0;
#ifdef __ARM_NEON
#define VC_VEC_LOOP(which, expr) \
    case which: \
        for (; i < (n & ~3u); i += 4) { \
            float32x4_t x = vld1q_f32(a + i), y = vld1q_f32(b + i); \
            vst1q_f32(out + i, (expr)); \
        } \
        break
#define VC_VEC_BITS(fn) vreinterpretq_f32_u32(fn(vreinterpretq_u32_f32(x), vreinterpretq_u32_f32(y)))
    switch (op) {
    VC_VEC_LOOP(VC_VEC_ADD, vaddq_f32(x, y));
    VC_VEC_LOOP(VC_VEC_SUB, vsubq_f32(x, y));
    VC_VEC_LOOP(VC_VEC_MUL, vmulq_f32(x, y));
    VC_VEC_LOOP(VC_VEC_MIN, vminq_f32(x, y));
    VC_VEC_LOOP(VC_VEC_MAX, vmaxq_f32(x, y));
    VC_VEC_LOOP(VC_VEC_AND, VC_VEC_BITS(vandq_u32));
    VC_VEC_LOOP(VC_VEC_OR,  VC_VEC_BITS(vorrq_u32));
    VC_VEC_LOOP(VC_VEC_XOR, VC_VEC_BITS(veorq_u32));
    default: return;
    }
#undef VC_VEC_BITS
#undef VC_VEC_LOOP
#endif
    for (; i < n; ++i) out[i] = vc_vec_ref(op, a[i], b[i]);
}
