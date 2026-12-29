/* Direct immediate-mode triangles for a screen-space RGB565 layer.
 * Keep the general clipper for arbitrary transforms or fragment state.
 * The caller never supplies packed records or quantized coordinates. */
enum { LAYER_CAPACITY = 6144, LAYER_WORDS = 5 };

static bool layer_ortho(cz_gl_ctx_t *c)
{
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

static inline void layer_vertex(cz_gl_ctx_t *c, float x, float y)
{
    if (c->layer_count == LAYER_CAPACITY) layer_flush(c);
    if (c->failure) return;
    y -= c->layer_top;
    unsigned i = c->layer_count, k = i % 3;
    if (k < 2) {
        c->layer_xy[k][0] = x;
        c->layer_xy[k][1] = y;
        /* A later homogeneous vertex may need the general clipper. */
        memcpy(c->assembly[k].rgba, c->cur_color, sizeof c->cur_color);
    } else if (layer_reject(c, x, y)) {
        c->layer_count -= 2;
        return;
    }
    /* VC4 truncates centred screen positions toward zero. Aim a quarter
     * subpixel inside the chosen interval to absorb reciprocal error. */
    float *dst = c->layer_stream + i * LAYER_WORDS;
#if defined(__aarch64__) && defined(__ARM_NEON)
    float32x2_t xy = {x, y};
    xy = vrnda_f32(vmul_n_f32(xy, 16.f));
    xy = vsub_f32(xy, (float32x2_t){c->w * 8.f, c->h * 8.f});
    float32x2_t bias = vbsl_f32(vclt_f32(xy, vdup_n_f32(0)),
                                vdup_n_f32(-.25f), vdup_n_f32(.25f));
    vst1q_f32(dst, vcombine_f32(vadd_f32(xy, bias), vld1_f32(c->cur_color)));
#else
    float u = roundf(x * 16.f) - c->w * 8.f, v = roundf(y * 16.f) - c->h * 8.f;
    dst[0] = u + (u < 0 ? -.25f : .25f);
    dst[1] = v + (v < 0 ? -.25f : .25f);
    dst[2] = c->cur_color[0];
    dst[3] = c->cur_color[1];
#endif
    dst[4] = c->cur_color[2];
    c->layer_count = i + 1;
}

/* Consume client arrays immediately. Only surviving triangles occupy stream
 * space. Small memcpy loads allow byte-aligned indices and vertex data. */
static void layer_indexed(cz_gl_ctx_t *c, const void *base, const void *indices)
{
    i32 p[3][2];
    for (int i = 0; i < 3; ++i) {
        u16 index;
        __builtin_memcpy(&index, (const u8 *)indices + i*2, 2);
        __builtin_memcpy(p[i], (const u8 *)base + (size_t)index*8, 8);
    }
    int top = c->layer_top, bottom = top + c->h;
    if ((p[0][0] < 0 && p[1][0] < 0 && p[2][0] < 0) ||
        (p[0][0] >= c->w && p[1][0] >= c->w && p[2][0] >= c->w) ||
        (p[0][1] < top && p[1][1] < top && p[2][1] < top) ||
        (p[0][1] >= bottom && p[1][1] >= bottom && p[2][1] >= bottom)) return;
    i64 dx = (i64)p[1][0] - p[0][0], dy = (i64)p[1][1] - p[0][1];
    if ((u64)dx * ((i64)p[2][1]-p[0][1]) == (u64)dy * ((i64)p[2][0]-p[0][0])) return;
    if (c->layer_count == LAYER_CAPACITY) layer_flush(c);
    if (c->failure) return;
    float *dst = c->layer_stream + c->layer_count * LAYER_WORDS;
    for (int i = 0; i < 3; ++i, dst += LAYER_WORDS) {
#if defined(__aarch64__) && defined(__ARM_NEON)
        float32x2_t xy = vcvt_f32_s32(vld1_s32(p[i]));
        xy = vsub_f32(vmul_n_f32(xy, 16.f), (float32x2_t){c->w * 8.f, (c->h+2*top) * 8.f});
        float32x2_t bias = vbsl_f32(vclt_f32(xy, vdup_n_f32(0)),
                                    vdup_n_f32(-.25f), vdup_n_f32(.25f));
        vst1q_f32(dst, vcombine_f32(vadd_f32(xy, bias), vld1_f32(c->cur_color)));
#else
        float x = p[i][0]*16.f - c->w*8.f, y = p[i][1]*16.f - (c->h+2*top)*8.f;
        dst[0] = x + (x < 0 ? -.25f : .25f);
        dst[1] = y + (y < 0 ? -.25f : .25f);
        dst[2] = c->cur_color[0];
        dst[3] = c->cur_color[1];
#endif
        dst[4] = c->cur_color[2];
    }
    c->layer_count += 3;
}
