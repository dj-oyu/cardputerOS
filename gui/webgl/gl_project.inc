/* Position transform for quantised orthographic layers. Check the actual
 * scalar IR: moving a truncation across an addition can change which
 * triangles collapse. Callers replacing vertex shading must separately
 * verify the varying outputs and the rasterisation convention. */
typedef struct {
    i32 co, sn, ox, oy, sx, sy, zoom;
    i32 cx, cy;
} layer_projection;

static bool layer_projection_match(const cz_gl_ctx_t *c, const sg_binary *b)
{
    const sl_prog_t *p = b->vs.stage->program;
    const sl_stage_t *s = &b->vs.stage->layout;
    if (!c->layer || ((c->w | c->h) & 1) || !p || !p->raw || p->uniforms != 7 ||
        s->attr_slots != 6 || s->nblock || s->position[0] != 41 || s->position[1] != 42 ||
        s->position[2] != -1 || s->position[3] != -2 || p->nk != 6) return false;
    /* Clip z=0, w=1. Height is split into two oblique displacements.
     * The first factor is biased upwards so trunc(z*k) == z/6 for i16. */
    const float k[] = {0, 1, .1666667f, .5f, 2.f/c->w, 2.f/c->h};
    if (memcmp(p->k, k, sizeof k)) return false;
    static const struct { u8 op; signed char a, b; } expr[] = {
        /* 13: translate, rotate. */
        {SL_FADD,3,7}, {SL_FADD,4,8},
        {SL_FMUL,0,13}, {SL_FMUL,1,14}, {SL_FSUB,15,16},
        {SL_FMUL,1,13}, {SL_FMUL,0,14}, {SL_FADD,18,19},
        /* 21: truncate height and rotated coordinates independently. */
        {SL_FMUL,9,-3}, {SL_FMUL,9,-4},
        {SL_FTOI,21,0}, {SL_ITOF,23,0}, {SL_FTOI,22,0}, {SL_ITOF,25,0},
        {SL_FTOI,17,0}, {SL_ITOF,27,0}, {SL_FTOI,20,0}, {SL_ITOF,29,0},
        /* 31: add height, subtract origin, scale and truncate to pixels. */
        {SL_FADD,24,28}, {SL_FADD,26,30}, {SL_FSUB,31,5}, {SL_FSUB,32,6},
        {SL_FMUL,2,33}, {SL_FMUL,2,34},
        {SL_FTOI,35,0}, {SL_ITOF,37,0}, {SL_FTOI,36,0}, {SL_ITOF,39,0},
        {SL_FMUL,38,-5}, {SL_FMUL,40,-6}
    };
    if (p->nraw != 13 + CZ_ARRAY_SIZE(expr) + 2 ||
        p->raw[43].op != SL_ALPHA || p->raw[44].op != SL_COLOR) return false;
    for (int i = 0; i < 43; ++i) {
        const sl_ins_t *v = &p->raw[i];
        if (v->d != i) return false;
        if (i < 7) {
            if (v->op != SL_UNIF || v->a != i) return false;
        } else if (i < 13) {
            if (v->op != SL_VARY || v->a != i - 3) return false;
        } else if (v->op != expr[i-13].op || v->a != expr[i-13].a ||
                   v->b != expr[i-13].b) return false;
    }
    return true;
}

/* A new uniform range may leave the representable domain. Only use
 * integer translations, Q14 rotation and binary zoom factors. */
static bool layer_projection_set(layer_projection *p, const sg_binary *b)
{
    /* A supported zoom is an exact binary32 power of two from 1 to
     * 1/4096. Reject sign, fraction and out-of-range exponents together. */
    u32 bits = b->values[0][2];
    unsigned zoom = 127u - (bits >> 23);
    if ((bits & 0x7fffffu) || zoom > 12) return false;
#if defined(__aarch64__) && defined(__ARM_NEON)
    /* A uniform update changes all four offsets together. Check them
     * in parallel, including the round-trip test for fractional values.
     * The unsigned interval test accepts exactly [-32768,32767]. */
    float32x4_t offsets = vreinterpretq_f32_u32(vld1q_u32(b->values[0] + 3));
    int32x4_t whole = vcvtq_s32_f32(offsets);
    uint32x4_t same = vceqq_f32(offsets, vcvtq_f32_s32(whole));
    uint32x4_t biased = vaddq_u32(vreinterpretq_u32_s32(whole), vdupq_n_u32(32768));
    float32x2_t rot = vmul_n_f32(vreinterpret_f32_u32(vld1_u32(b->values[0])), 16384.f);
    int32x2_t q14 = vcvt_s32_f32(rot);
    uint32x2_t exact = vceq_f32(rot, vcvt_f32_s32(q14));
    /* The L1 bound implies the signed-short range for each component.
     * Check the float magnitude before using the converted values. */
    if (!vminvq_u32(same) || vmaxvq_u32(biased) > 65535 || !vminv_u32(exact) ||
        !(vpadds_f32(vabs_f32(rot)) <= 24576.f)) return false;
    i32 co = vget_lane_s32(q14, 0), sn = vget_lane_s32(q14, 1);
    if ((!co || !sn) && co + sn != 16384 && co + sn != -16384) return false;
    p->co = co; p->sn = sn;
    p->ox = vgetq_lane_s32(whole, 0); p->oy = vgetq_lane_s32(whole, 1);
    p->sx = vgetq_lane_s32(whole, 2); p->sy = vgetq_lane_s32(whole, 3);
#else
    float u[7];
    __builtin_memcpy(u, b->values[0], sizeof u);
    u[0] *= 16384.f;
    u[1] *= 16384.f;
    for (unsigned i = 0; i < 7; ++i) {
        if (i == 2) continue;
        if (!(u[i] >= -32768 && u[i] <= 32767) || (i32)u[i] != u[i]) return false;
    }
    if (fabsf(u[0]) + fabsf(u[1]) > 24576.f) return false;
    if ((!u[0] || !u[1]) && fabsf(u[0] + u[1]) != 16384.f) return false;
    p->co = (i32)u[0]; p->sn = (i32)u[1];
    p->ox = (i32)u[3]; p->oy = (i32)u[4];
    p->sx = (i32)u[5]; p->sy = (i32)u[6];
#endif
    p->zoom = zoom;
    return true;
}

static inline layer_point layer_project_pixel(const layer_projection *p, i32 rx, i32 ry, i16 z)
{
    i32 dx = rx + z / 6 - p->sx, dy = ry + z / 2 - p->sy;
    /* Rotation and signed-short offsets keep both deltas below 2^18
     * in magnitude. Shift magnitudes to truncate toward zero. Both must
     * fit in 11 bits, so one test covers all four clipping limits. */
    i32 ax = __builtin_abs(dx) >> p->zoom, ay = __builtin_abs(dy) >> p->zoom;
    if ((ax | ay) > 2047)
        return (layer_point){-2147483647-1, -2147483647-1};
    return (layer_point){p->cx + (dx < 0 ? -ax : ax), p->cy - (dy < 0 ? -ay : ay)};
}

/* Reproduce the two FMUL results and then the FADD/FSUB in binary32.
 * Q14 products fit in i32. Converting each product separately gives
 * the shader's rounding without allowing fused multiply-add. Moving
 * the power-of-two scale past the sum is exact for this input range. */
static inline layer_point layer_project_exact(const layer_projection *p, i16 x, i16 y, i16 z)
{
    i32 a = x + p->ox, b = y + p->oy;
#if defined(__aarch64__) && defined(__ARM_NEON)
    /* Rotate two coordinates at once. Scaling each integer product by
     * 2^-14 during conversion preserves its binary32 rounding. Neither
     * the products nor the sum can approach underflow or overflow. */
    int32x2_t axis = {p->co, p->sn};
    float32x2_t ax = vcvt_n_f32_s32(vmul_n_s32(axis, a), 14);
    float32x2_t by = vcvt_n_f32_s32(vmul_n_s32(vrev64_s32(axis), b), 14);
    /* Negate the rounded first lane, matching the shader's FSUB. */
    uint32x2_t sign = {0x80000000u, 0};
    by = vreinterpret_f32_u32(veor_u32(vreinterpret_u32_f32(by), sign));
    int32x2_t xy = vcvt_s32_f32(vadd_f32(ax, by));
    return layer_project_pixel(p, vget_lane_s32(xy, 0), vget_lane_s32(xy, 1), z);
#else
    float rx = (float)(a * p->co) - (float)(b * p->sn);
    float ry = (float)(a * p->sn) + (float)(b * p->co);
    return layer_project_pixel(p, (i32)(rx / 16384.f), (i32)(ry / 16384.f), z);
#endif
}

static inline layer_point layer_project(const layer_projection *p, i16 x, i16 y, i16 z)
{
    const layer_point unknown = { -2147483647-1, -2147483647-1 };
    i32 a = x + p->ox, b = y + p->oy;
    /* |a|,|b| <= 65536 and |co|+|sn| <= 24576, hence no i32 overflow. */
    i32 rx = a*p->co - b*p->sn, ry = a*p->sn + b*p->co;
    /* Cardinal rotations are exact. Otherwise each product and the sum
     * can lose at most 128 units in Q14. Retain triangles near a truncation
     * boundary unless all intermediate results are exact in binary32. */
    if (((p->co | p->sn) & 16383) && (((u32)rx + 384u) % 16384u <= 768u ||
                           ((u32)ry + 384u) % 16384u <= 768u)) {
        i32 aa = a < 0 ? -a : a, ab = b < 0 ? -b : b;
        i32 ac = p->co < 0 ? -p->co : p->co, as = p->sn < 0 ? -p->sn : p->sn;
        if (aa*ac + ab*as > 16777216 || aa*as + ab*ac > 16777216) return unknown;
    }
    return layer_project_pixel(p, rx / 16384, ry / 16384, z);
}
