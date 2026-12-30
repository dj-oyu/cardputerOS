/* Recognize clip.xy = attribute.xy * constant/uniform, clip.w = 1
 * from linked IR, independent of names. Reject reassigned operands,
 * control flow and perspective. Native records are already validated.
 * Extrema commute with a per-axis scale (up to swapping min/max). */
static const sl_ins_t *damage_def(const sl_prog_t *p, int id)
{
    const sl_ins_t *found = NULL;
    if (id < 0) return NULL;
    for (unsigned i = 0; i < p->nraw; ++i) {
        const sl_ins_t *s = p->raw + i;
        if (s->op == SL_LOOP || s->op == SL_SKIP) return NULL;
        if (s->d != id) continue;
        if (found) return NULL;
        found = s;
    }
    return found;
}

static int damage_axis(const sg_binary *b, int id, float *scale)
{
    const sl_prog_t *p = b->vs.stage->program;
    const sl_ins_t *s = damage_def(p, id);
    *scale = 1;
    if (s && s->op == SL_FMUL) {
        int factor = s->b;
        const sl_ins_t *v = damage_def(p, s->a);
        if (!v || v->op == SL_UNIF) {
            factor = s->a;
            v = damage_def(p, s->b);
        }
        if (factor < 0) {
            if ((unsigned)~factor >= p->nk) return -1;
            memcpy(scale, p->k + ~factor, sizeof(float));
        } else {
            const sl_ins_t *u = damage_def(p, factor);
            if (!u || u->op != SL_UNIF || (unsigned)u->a >= SL_MAX_UNIFORMS) return -1;
            memcpy(scale, &b->values[0][u->a], sizeof(float));
        }
        s = v;
    }
    if (s && s->op == SL_FSUB && s->a < 0 && (unsigned)~s->a < p->nk && !p->k[~s->a]) {
        *scale = -*scale;
        s = damage_def(p, s->b);
    }
    return s && s->op == SL_VARY && s->a >= 4 ? s->a - 4 : -1;
}

/* Prove a two-column affine position from the actual linked operations:
 * each output is bias + (mx * x + my * y). Only read current uniforms.
 * A rotated, perspective or otherwise unknown matrix keeps the full path. */
static bool layer_pixel_matrix(cz_gl_ctx_t *c, const sg_binary *b)
{
    const sl_prog_t *p = b->vs.stage->program;
    const sl_stage_t *vs = &b->vs.stage->layout;
    if (!c->layer || !p || p->nraw > 128 || p->uniforms != 16 || vs->attr_slots < 2) return false;
    /* Snapping input xy is only equivalent when no interpolant uses xy. */
    for (unsigned j = 0; j < vs->vary_slots; ++j) {
        int id = vs->outputs[j];
        if (id < 0) continue;
        const sl_ins_t *v = damage_def(p, id);
        if (!v || v->op != SL_VARY || v->a < 6) return false;
    }
    float m[3][4];
    for (int j = 0; j < 4; ++j) {
        const sl_ins_t *out = damage_def(p, vs->position[j]);
        if (!out || out->op != SL_FADD) return false;
        const sl_ins_t *sum = damage_def(p, out->b);
        if (!sum || sum->op != SL_FADD) return false;
        for (int i = 0; i < 3; ++i) {
            int id = out->a;
            if (i != 2) {
                const sl_ins_t *mul = damage_def(p, i ? sum->b : sum->a);
                if (!mul || mul->op != SL_FMUL) return false;
                const sl_ins_t *v = damage_def(p, mul->b);
                if (!v || v->op != SL_VARY || v->a != i + 4) return false;
                id = mul->a;
            }
            const sl_ins_t *u = damage_def(p, id);
            if (!u || u->op != SL_UNIF || u->a != (i == 2 ? 12 : 4*i) + j) return false;
            memcpy(&m[i][j], b->values[0] + u->a, sizeof(float));
        }
    }
    float origin = (m[2][1] - 1.f) * (.5f*c->h);
    if (!(origin >= -32768 && origin <= 32767)) return false;
    int top = (int)roundf(origin);
    const float expected[3][4] = {
        {2.f/c->w,0,0,0}, {0,-2.f/c->h,0,0}, {-1,(float)(2*top+c->h)/c->h,0,1}
    };
    if (memcmp(m, expected, sizeof(m))) return false;
    c->layer_top = top;
    c->layer_center[0] = c->w*8.f;
    c->layer_center[1] = (c->h+2*top)*8.f;
    return true;
}

static void damage_stream(cz_gl_ctx_t *c, sg_binary *b, const float *stream,
                          unsigned count, unsigned stride)
{
    if (!c->bounded) return;
    /* Large layers favour a full blit over a second walk of the stream. */
    if (count > 8192) return damage_full(c);
    const sl_prog_t *p = b->vs.stage->program;
    const sl_stage_t *vs = &b->vs.stage->layout;
    int w = vs->position[3];
    if (!p || p->nraw > 128) return damage_full(c);
    float sx, sy;
    int x, y;
    if (w >= 0) {
        if (!c->batch_pixels || stream != c->layer_stream) return damage_full(c);
        x = 0; y = 1;
        sx = 1.f/(8*c->w); sy = -1.f/(8*c->h);
    } else {
        if ((unsigned)~w >= p->nk || p->k[~w] != 0x3f800000) return damage_full(c);
        x = damage_axis(b, vs->position[0], &sx);
        y = damage_axis(b, vs->position[1], &sy);
    }
    if (x < 0 || y != x + 1 || (unsigned)y >= vs->attr_slots || stride < (unsigned)(y+1)*4)
        return damage_full(c);
    const u8 *v = (const u8 *)stream + 4*x;
    float lo[2] = {__FLT_MAX__, __FLT_MAX__}, hi[2] = {-__FLT_MAX__, -__FLT_MAX__};
#if defined(__aarch64__) && defined(__ARM_NEON)
    /* Read only xy, including the final record. FMIN/FMAX propagate NaN
     * into the conservative fallback below. The two lanes are independent. */
    float32x2_t mn = vld1_f32(lo), mx = vld1_f32(hi);
    /* Separate reduction chains hide the dependency between successive
     * min/max operations. A prefix covering the target already proves
     * that a smaller conservative rectangle cannot save any work. */
    float32x2_t mn2 = mn, mx2 = mx;
    unsigned i = 0;
    for (; i + 1 < count; i += 2) {
        float32x2_t a, bxy;
        __builtin_memcpy(&a, v + (size_t)i*stride, sizeof(a));
        __builtin_memcpy(&bxy, v + (size_t)(i+1)*stride, sizeof(bxy));
        mn = vmin_f32(mn, a);
        mx = vmax_f32(mx, a);
        mn2 = vmin_f32(mn2, bxy);
        mx2 = vmax_f32(mx2, bxy);
        if ((i & 255) == 254) {
            float32x2_t scale = {fabsf(sx), fabsf(sy)};
            float32x2_t low = vmul_f32(vmin_f32(mn,mn2), scale);
            float32x2_t high = vmul_f32(vmax_f32(mx,mx2), scale);
            if (low[0] <= -1 && low[1] <= -1 && high[0] >= 1 && high[1] >= 1)
                return damage_full(c);
        }
    }
    mn = vmin_f32(mn, mn2);
    mx = vmax_f32(mx, mx2);
    if (i < count) {
        float32x2_t xy;
        __builtin_memcpy(&xy, v + (size_t)i*stride, sizeof(xy));
        mn = vmin_f32(mn, xy);
        mx = vmax_f32(mx, xy);
    }
    vst1_f32(lo, mn);
    vst1_f32(hi, mx);
#else
    for (unsigned i = 0; i < count; ++i) {
        float xy[2];
        memcpy(xy, v + (size_t)i*stride, sizeof(xy));
        for (int j = 0; j < 2; ++j) {
            if (!__builtin_isfinite(xy[j])) return damage_full(c);
            lo[j] = CZ_MIN(lo[j], xy[j]);
            hi[j] = CZ_MAX(hi[j], xy[j]);
        }
    }
#endif
    float a[2] = {lo[0]*sx, hi[0]*sx}, d[2] = {lo[1]*sy, hi[1]*sy};
    for (int i = 0; i < 2; ++i) {
        if (!(fabsf(a[i]) <= 16 && fabsf(d[i]) <= 16)) return damage_full(c);
        damage_point(c, (int)((1+a[i])*(0.5f*c->w)), (int)((1-d[i])*(0.5f*c->h)));
    }
    if (c->left <= 1 && c->top <= 1 && c->right >= c->w - 2 && c->bottom >= c->h - 2)
        damage_full(c);
}
