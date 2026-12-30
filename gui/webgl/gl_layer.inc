/* Direct immediate-mode triangles for a screen-space RGB565 layer.
 * Keep the general clipper for arbitrary transforms or fragment state.
 * The caller never supplies packed records or quantized coordinates. */
enum { LAYER_CAPACITY = 6144, LAYER_WORDS = 5 };

static bool layer_ortho(cz_gl_ctx_t *c)
{
    if (es_draw_none(c) || c->arrays.discard) return false;
    if (c->layer_ready) return true;
    if ((c->w & 7) || c->w > CZ_LCD_WIDTH || c->h > CZ_LCD_HEIGHT) return false;
    if (c->shader.current || c->texture.framebuffer || c->texture.enabled ||
        c->depth_test || c->cull_back || c->lighting || c->fog || c->scissor ||
        c->stencil || c->blend || c->offset || c->msaa4 || c->shade != GL_SMOOTH ||
        !c->mask[0] || !c->mask[1] || !c->mask[2] || c->viewport[0] || c->viewport[1] ||
        c->viewport[2] != c->w || c->viewport[3] != c->h)
        return false;
    const float *mv = c->stack[0][c->sp[0]], *pr = c->stack[1][c->sp[1]];
    float origin = (pr[13] - 1.f) * (.5f*c->h);
    if (!(origin >= -32768 && origin <= 32767)) return false;
    int top = (int)roundf(origin);
    const float ortho[16] = {
        [0] = 2.f/c->w, [5] = -2.f/c->h, [10] = -1.f, [12] = -1.f, [13] = (float)(2*top + c->h)/c->h, [15] = 1.f
    };
    for (int i = 0; i < 16; ++i)
        if (mv[i] != (i % 5 == 0 ? 1.f : 0.f) || pr[i] != ortho[i])
            return false;
    c->layer_top = top;
    c->layer_origin = (float)top;
    c->layer_center[0] = c->w * 8.f;
    c->layer_center[1] = (c->h + 2*top) * 8.f;
    c->layer_ready = true;
    return true;
}

static void layer_flush(cz_gl_ctx_t *c)
{
    /* glEnd discards any trailing incomplete primitive. */
    unsigned n = c->layer_count - c->layer_count % 3;
    c->layer_count = 0;
    if (!n || c->failure) return;
    bool resume = c->in_begin;
    c->in_begin = false;
    if (!layer_submit(c, c->layer_stream, n) && !c->failure) {
        c->failure = -CZ_EIO;
        gl_error(GL_INVALID_OPERATION);
    }
    c->in_begin = resume;
}

/* Reject only a common outside plane or a collapsed triangle. Avoid
 * reading positions back from the write-only hardware stream. */
static inline bool layer_reject(const cz_gl_ctx_t *c, float x, float y)
{
    const float *a = c->layer_xy[0], *b = c->layer_xy[1];
    if ((x < 0 && a[0] < 0 && b[0] < 0) ||
        (y < 0 && a[1] < 0 && b[1] < 0) ||
        (x >= c->w && a[0] >= c->w && b[0] >= c->w) ||
        (y >= c->h && a[1] >= c->h && b[1] >= c->h))
        return true;
    return ((double)b[0] - a[0]) * ((double)y - a[1]) ==
           ((double)b[1] - a[1]) * ((double)x - a[0]);
}

/* VC4 truncates centred positions toward zero. Aim a quarter subpixel
 * inside the desired interval. Convert two points together and share the
 * centre with the third. The input coordinates are already in sixteenths. */
#if defined(__aarch64__) && defined(__ARM_NEON)
static inline void layer_pack(float *dst, float32x4_t ab, float32x2_t d,
                              float32x2_t centre, const float *ca, const float *cb, const float *cd)
{
    ab = vsubq_f32(ab, vcombine_f32(centre, centre));
    d = vsub_f32(d, centre);
    ab = vaddq_f32(ab, vbslq_f32(vcltzq_f32(ab), vdupq_n_f32(-.25f), vdupq_n_f32(.25f)));
    d = vadd_f32(d, vbsl_f32(vcltz_f32(d), vdup_n_f32(-.25f), vdup_n_f32(.25f)));
    vst1q_f32(dst, vcombine_f32(vget_low_f32(ab), vld1_f32(ca)));
    dst[4] = ca[2];
    vst1q_f32(dst+5, vcombine_f32(vget_high_f32(ab), vld1_f32(cb)));
    dst[9] = cb[2];
    vst1q_f32(dst+10, vcombine_f32(d, vld1_f32(cd)));
    dst[14] = cd[2];
}
#else
static inline void layer_pack_one(float *dst, float x, float y, const float *color)
{
    dst[0] = x + (x < 0 ? -.25f : .25f);
    dst[1] = y + (y < 0 ? -.25f : .25f);
    __builtin_memcpy(dst+2, color, 3*sizeof(float));
}
#endif

/* The caller has reserved space for a complete primitive. */
static inline void layer_vertex_room(cz_gl_ctx_t *c, float x, float y)
{
    if (c->failure) return;
    y -= c->layer_origin;
    unsigned i = c->layer_count, k = c->count;
    if (k < 2) {
        c->layer_xy[k][0] = x;
        c->layer_xy[k][1] = y;
        /* A later homogeneous vertex may need the general clipper. */
        __builtin_memcpy(c->assembly[k].rgba, c->cur_color, sizeof c->cur_color);
        c->count = k + 1;
        c->layer_count = i + 1;
        return;
    }
    c->count = 0;
    if (layer_reject(c, x, y)) {
        c->layer_count = i - 2;
        return;
    }
    float *dst = c->layer_stream + (i - 2) * LAYER_WORDS;
#if defined(__aarch64__) && defined(__ARM_NEON)
    float32x4_t ab;
    __builtin_memcpy(&ab, c->layer_xy, sizeof ab);
    layer_pack(dst, vrndaq_f32(vmulq_n_f32(ab, 16.f)),
               vrnda_f32(vmul_n_f32((float32x2_t){x,y}, 16.f)),
               (float32x2_t){c->w*8.f, c->h*8.f},
               c->assembly[0].rgba, c->assembly[1].rgba, c->cur_color);
#else
    for (int j = 0; j < 2; ++j)
        layer_pack_one(dst+j*LAYER_WORDS, roundf(c->layer_xy[j][0]*16.f) - c->w*8.f,
                       roundf(c->layer_xy[j][1]*16.f) - c->h*8.f, c->assembly[j].rgba);
    layer_pack_one(dst+2*LAYER_WORDS, roundf(x*16.f) - c->w*8.f, roundf(y*16.f) - c->h*8.f,
                   c->cur_color);
#endif
    c->layer_count = i + 1;
}

static void layer_vertex(cz_gl_ctx_t *c, float x, float y)
{
    if (c->layer_count == c->layer_capacity) layer_make_room(c);
    layer_vertex_room(c, x, y);
}

/* Each pair and index can start on any byte. Keep three independent loads
 * so the compiler can use registers instead of materialising a local array. */
typedef struct { i32 x, y; } layer_point;
static inline layer_point layer_load(const void *base, const u8 *at)
{
    u16 index;
    layer_point p;
    __builtin_memcpy(&index, at, sizeof index);
    __builtin_memcpy(&p, (const u8 *)base + (size_t)index*sizeof p, sizeof p);
    return p;
}

static inline void layer_indexed(cz_gl_ctx_t *c, const void *base, const void *indices)
{
    layer_point a = layer_load(base, indices);
    layer_point b = layer_load(base, (const u8 *)indices + 2);
    layer_point d = layer_load(base, (const u8 *)indices + 4);
    /* Unsigned products preserve equality even for full-range GL_INT input. */
    i64 dx = (i64)b.x - a.x, dy = (i64)b.y - a.y;
    if ((u64)dx * ((i64)d.y-a.y) == (u64)dy * ((i64)d.x-a.x)) return;
    int top = c->layer_top, bottom = top + c->h;
    if ((a.x < 0 && b.x < 0 && d.x < 0) ||
        (a.x >= c->w && b.x >= c->w && d.x >= c->w) ||
        (a.y < top && b.y < top && d.y < top) ||
        (a.y >= bottom && b.y >= bottom && d.y >= bottom)) return;
    if (c->failure) return;
    float *dst = c->layer_stream + c->layer_count * LAYER_WORDS;
#if defined(__aarch64__) && defined(__ARM_NEON)
    int32x2_t va, vb, vd;
    __builtin_memcpy(&va, &a, 8);
    __builtin_memcpy(&vb, &b, 8);
    __builtin_memcpy(&vd, &d, 8);
    layer_pack(dst, vmulq_n_f32(vcvtq_f32_s32(vcombine_s32(va, vb)), 16.f),
               vmul_n_f32(vcvt_f32_s32(vd), 16.f),
               vld1_f32(c->layer_center),
               c->cur_color, c->cur_color, c->cur_color);
#else
    float cx = c->layer_center[0], cy = c->layer_center[1];
    layer_pack_one(dst, a.x*16.f - cx, a.y*16.f - cy, c->cur_color);
    layer_pack_one(dst+LAYER_WORDS, b.x*16.f - cx, b.y*16.f - cy, c->cur_color);
    layer_pack_one(dst+2*LAYER_WORDS, d.x*16.f - cx, d.y*16.f - cy, c->cur_color);
#endif
    c->layer_count += 3;
}
