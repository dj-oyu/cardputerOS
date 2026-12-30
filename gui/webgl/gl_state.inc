/* State affecting the resolve must drain the old batch before changing. */
static bool *cap_ptr(int cap)
{
    cz_gl_ctx_t *c = g_ctx;
    switch (cap) {
    case GL_SAMPLE_COVERAGE: return &c->sample_coverage;
    case GL_SAMPLE_ALPHA_TO_COVERAGE: return &c->alpha_coverage;
    case GL_MULTISAMPLE: return &c->msaa4;
    case GL_DEPTH_TEST:
        return &c->depth_test;
    case GL_CULL_FACE:
        return &c->cull_back;
    case GL_LIGHTING:
        return &c->lighting;
    case GL_LIGHT0:
        return &c->light0;
    case GL_NORMALIZE:
        return &c->normalize;
    case GL_COLOR_MATERIAL:
        return &c->color_material;
    case GL_FOG:
        return &c->fog;
    case GL_SCISSOR_TEST:
        return &c->scissor;
    case GL_RASTERIZER_DISCARD: return &c->arrays.discard;
    case GL_BLEND:
        return &c->blend;
    case GL_POLYGON_OFFSET_FILL:
        return &c->offset;
    case GL_STENCIL_TEST:
        return &c->stencil;
    case GL_TEXTURE_2D:
        return &c->texture.enabled;
    default:
        return NULL;
    }
}
#ifndef CZ_USER_LIB
/* A resolved tile cannot supply the individual samples to a later pass.
 * Only defer opaque VBO triangles that can start from clears. Depth may
 * become discardable at presentation, after the last draw is recorded. */
static bool resolve_candidate(const cz_gl_ctx_t *c)
{
    return c->buffers_only && c->solid && !c->blend && !c->stencil &&
           !c->texture.framebuffer && !sample_active(c) &&
           (!c->depth_test || c->fresh_z);
}

/* Reserve enough records for a screen of small VBO draws. Do this once
 * before the first draw; other renderers keep the smaller queue. Never
 * resize while parallel scratch arrays could still refer to the old size. */
static void reserve_resolve_queue(cz_gl_ctx_t *c)
{
    if (!c->buffers_only || c->vert_max >= 6144 || c->emulated || c->saved ||
        c->vary_queue || c->batch_indices || c->nverts || c->batch_count) return;
    u32 max = 0;
    if (!cz_v3d_vertex_buffer(&max) || max < 6144) return;
    screen_vertex *queue = (cz_calloc)(1, 6144 * sizeof(*queue) + 6144 / 3);
    if (!queue) return;
    (cz_free)(c->queue);
    c->queue = queue;
    c->vert_max = 6144;
    c->back_faces = (u8 *)(queue + c->vert_max);
}
#endif
static void set_cap(int cap, bool b)
{
    if (!outside())
        return;
    /* Retained coverage planes store RGB565 only. Never reinterpret
     * the RGBA default surface as a sample plane. */
    if (b && g_ctx->rgba_default &&
        ((cap == GL_MULTISAMPLE && (!g_ctx->buffers_only || g_ctx->emulated ||
                                    g_ctx->sample_coverage || g_ctx->alpha_coverage)) ||
         (g_ctx->msaa4 && (cap == GL_SAMPLE_COVERAGE || cap == GL_SAMPLE_ALPHA_TO_COVERAGE))))
        return gl_error(GL_INVALID_OPERATION);
    bool *p = cap_ptr(cap);
    if (!p)
        return gl_error(GL_INVALID_ENUM);
    if (*p != b && gl_sync()) {
        if (cap == GL_MULTISAMPLE && !b) sample_release(g_ctx);
#ifndef CZ_USER_LIB
        if (cap == GL_MULTISAMPLE && b) reserve_resolve_queue(g_ctx);
#endif
        *p = b;
    }
}
void glEnable(int cap) {
    if (classic_bound()) return CLASSIC(glEnable)(cap);
    set_cap(cap, true); }
void glDisable(int cap) {
    if (classic_bound()) return CLASSIC(glDisable)(cap);
    set_cap(cap, false); }
bool glIsEnabled(int cap)
{
    if (!outside())
        return false;
    bool *p = cap_ptr(cap);
    if (!p && arrays_fixed(cap))
        return arrays_fixed(cap)->enabled;
    if (!p)
        gl_error(GL_INVALID_ENUM);
    return p && *p;
}
int glGetError(void)
{
    if (!g_ctx || (!g_ctx->lost && !outside()))
        return GL_NO_ERROR;
    int e = g_ctx->error;
    g_ctx->error = 0;
    return e;
}
const u8 *glGetString(int name)
{
    if (!outside())
        return NULL;
    switch (name) {
    case GL_VENDOR:
        return (const u8 *)"CardputerOS";
    case GL_RENDERER:
        return (const u8 *)(g_ctx->emulated ? "TinyGL CPU reference" : "VideoCore IV V3D");
    case GL_VERSION:
        return (const u8 *)"TinyGL (partial desktop and ES profiles)";
    case GL_EXTENSIONS:
        return (const u8 *)"GL_OES_standard_derivatives GL_OES_texture_float "
                           "GL_OES_texture_half_float GL_OES_texture_float_linear "
                           "GL_OES_texture_half_float_linear";
    default:
        gl_error(GL_INVALID_ENUM);
        return NULL;
    }
}
static int query(int p, int *out)
{
    cz_gl_ctx_t *c = g_ctx;
    bool *cap = cap_ptr(p);
    if (cap) {
        *out = *cap;
        return 1;
    }
    switch (p) {
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: *out = 0; return 1;
    case GL_GENERATE_MIPMAP_HINT: *out = c->mipmap_hint ? c->mipmap_hint : GL_DONT_CARE; return 1;
    case GL_SAMPLE_COVERAGE_INVERT: *out = c->sample_invert; return 1;
    case GL_SAMPLES:
        *out = sample_active(c) || (c->msaa4 && !c->emulated && !c->texture.framebuffer) ? 4 : 0;
        return 1;
    case GL_SAMPLE_BUFFERS:
        *out = sample_active(c) || (c->msaa4 && !c->emulated && !c->texture.framebuffer) ? 1 : 0;
        return 1;
    case GL_DEPTH_BITS:
        *out = texture_depth_bits(c);
        return 1;
    case GL_STENCIL_BITS:
        *out = texture_stencil_slot(c) < 0 ? 0 : 8;
        return 1;
    case GL_MATRIX_MODE:
        *out = c->matrix == 2 ? GL_TEXTURE : c->matrix ? GL_PROJECTION : GL_MODELVIEW;
        return 1;
    case GL_MODELVIEW_STACK_DEPTH:
        *out = 1 + c->sp[0];
        return 1;
    case GL_PROJECTION_STACK_DEPTH:
        *out = 1 + c->sp[1];
        return 1;
    case GL_DEPTH_FUNC:
        *out = c->depth_func;
        return 1;
    case GL_DEPTH_WRITEMASK:
        *out = c->depth_write;
        return 1;
    case GL_CULL_FACE_MODE:
        *out = c->cull;
        return 1;
    case GL_FRONT_FACE:
        *out = c->front;
        return 1;
    case GL_BLEND_SRC_ALPHA: *out = c->src_alpha; return 1;
    case GL_BLEND_DST_ALPHA: *out = c->dst_alpha; return 1;
    case GL_BLEND_EQUATION_ALPHA: *out = c->eq_alpha; return 1;
    case GL_STENCIL_BACK_FUNC: *out = c->back_func; return 1;
    case GL_STENCIL_BACK_REF: *out = c->back_ref; return 1;
    case GL_STENCIL_BACK_VALUE_MASK: *out = c->back_mask; return 1;
    case GL_STENCIL_BACK_WRITEMASK: *out = c->back_write; return 1;
    case GL_STENCIL_BACK_FAIL: *out = c->back_ops[0]; return 1;
    case GL_STENCIL_BACK_PASS_DEPTH_FAIL: *out = c->back_ops[1]; return 1;
    case GL_STENCIL_BACK_PASS_DEPTH_PASS: *out = c->back_ops[2]; return 1;
    case GL_BLEND_SRC_RGB:
    case GL_BLEND_SRC:
        *out = c->src;
        return 1;
    case GL_BLEND_DST_RGB:
    case GL_BLEND_DST:
        *out = c->dst;
        return 1;
    case GL_BLEND_EQUATION:
        *out = c->equation;
        return 1;
    case GL_SHADE_MODEL:
        *out = c->shade;
        return 1;
    case GL_FOG_MODE:
        *out = c->fog_mode;
        return 1;
    case GL_STENCIL_FUNC:
        *out = c->sfunc;
        return 1;
    case GL_STENCIL_CLEAR_VALUE:
        *out = c->sclear;
        return 1;
    case GL_STENCIL_REF:
        *out = c->sref;
        return 1;
    case GL_STENCIL_VALUE_MASK:
        *out = c->smask;
        return 1;
    case GL_STENCIL_WRITEMASK:
        *out = c->swrite;
        return 1;
    case GL_STENCIL_FAIL:
        *out = c->sops[0];
        return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL:
        *out = c->sops[1];
        return 1;
    case GL_STENCIL_PASS_DEPTH_PASS:
        *out = c->sops[2];
        return 1;
    case GL_COLOR_WRITEMASK:
        for (int i = 0; i < 4; i++)
            out[i] = c->mask[i];
        return 4;
    case GL_VIEWPORT:
    case GL_SCISSOR_BOX:
        memcpy(out, p == GL_VIEWPORT ? c->viewport : c->box, 4 * sizeof(int));
        return 4;
    default:
        return (arrays_get(p, out) || texture_get(p, out) || shader_get(p, out)) ? 1 : 0;
    }
}
static int query_float(int p, float *out)
{
    cz_gl_ctx_t *c = g_ctx;
    switch (p) {
    case GL_SAMPLE_COVERAGE_VALUE: *out = c->sample_value; return 1;
    case GL_BLEND_COLOR:
        memcpy(out, c->blend_color, 4 * sizeof(float));
        return 4;
    case GL_CURRENT_COLOR:
        memcpy(out, c->cur_color, 4 * sizeof(float));
        return 4;
    case GL_CURRENT_NORMAL:
        memcpy(out, c->cur_normal, 3 * sizeof(float));
        return 3;
    case GL_COLOR_CLEAR_VALUE:
        memcpy(out, c->clear, 4 * sizeof(float));
        return 4;
    case GL_DEPTH_RANGE:
        memcpy(out, c->range, 2 * sizeof(float));
        return 2;
    case GL_FOG_COLOR:
        memcpy(out, c->fog_color, 4 * sizeof(float));
        return 4;
    case GL_MODELVIEW_MATRIX:
        memcpy(out, c->stack[0][c->sp[0]], 16 * sizeof(float));
        return 16;
    case GL_PROJECTION_MATRIX:
        memcpy(out, c->stack[1][c->sp[1]], 16 * sizeof(float));
        return 16;
    case GL_ALIASED_POINT_SIZE_RANGE:
        out[0] = 1;
        out[1] = 64;
        return 2;
    case GL_POINT_SIZE:
        *out = c->size;
        return 1;
    case GL_LINE_WIDTH:
        *out = c->width;
        return 1;
    case GL_DEPTH_CLEAR_VALUE:
        *out = c->depth_clear;
        return 1;
    case GL_POLYGON_OFFSET_FACTOR:
        *out = c->factor;
        return 1;
    case GL_POLYGON_OFFSET_UNITS:
        *out = c->units;
        return 1;
    case GL_FOG_DENSITY:
        *out = c->density;
        return 1;
    case GL_FOG_START:
        *out = c->start;
        return 1;
    case GL_FOG_END:
        *out = c->end;
        return 1;
    default:
        return 0;
    }
}
void glGetIntegerv(int p, int *out)
{
    if (!outside())
        return;
    if (!out)
        return gl_error(GL_INVALID_VALUE);
    if (p == GL_COMPRESSED_TEXTURE_FORMATS) return;
    if (query(p, out))
        return;
    float f[16];
    int n = query_float(p, f);
    if (!n)
        return gl_error(GL_INVALID_ENUM);
    for (int i = 0; i < n; i++) {
        float x = f[i];
        out[i] = !(x == x)            ? 0
                 : x >= 2147483648.f  ? 2147483647
                 : x <= -2147483648.f ? (-2147483647 - 1)
                                      : (int)(x + (x < 0 ? -.5f : .5f));
    }
}
void glGetFloatv(int p, float *out)
{
    if (!outside())
        return;
    if (!out)
        return gl_error(GL_INVALID_VALUE);
    if (p == GL_COMPRESSED_TEXTURE_FORMATS) return;
    if (query_float(p, out))
        return;
    int v[16];
    int n = query(p, v);
    if (!n)
        return gl_error(GL_INVALID_ENUM);
    for (int i = 0; i < n; i++)
        out[i] = (float)v[i];
}
static bool comparison(int f) { return f >= GL_NEVER && f <= GL_ALWAYS; }
static bool face_ok(int f) { return f == GL_FRONT || f == GL_BACK || f == GL_FRONT_AND_BACK; }
static bool blend_ok(int f)
{
    return (f >= GL_CONSTANT_COLOR && f <= GL_ONE_MINUS_CONSTANT_ALPHA) || f == GL_ZERO || f == GL_ONE || (f >= GL_SRC_COLOR && f <= GL_ONE_MINUS_DST_COLOR);
}
static bool op_ok(int op)
{
    return op == GL_KEEP || op == GL_ZERO || op == GL_REPLACE || op == GL_INCR || op == GL_DECR ||
           op == GL_INVERT || op == GL_INCR_WRAP || op == GL_DECR_WRAP;
}
void glDepthFunc(int f)
{
    if (!outside())
        return;
    if (!comparison(f))
        return gl_error(GL_INVALID_ENUM);
    if (!gl_sync())
        return;
    g_ctx->depth_func = f;
}
void glDepthMask(bool flag)
{
    if (!outside())
        return;
    if (!gl_sync())
        return;
    g_ctx->depth_write = flag;
}
void glFrontFace(int m)
{
    if (!outside())
        return;
    if (m != GL_CW && m != GL_CCW)
        return gl_error(GL_INVALID_ENUM);
    if (!gl_sync())
        return;
    g_ctx->front = m;
}
void glCullFace(int m)
{
    if (!outside())
        return;
    if (!face_ok(m))
        return gl_error(GL_INVALID_ENUM);
    if (!gl_sync())
        return;
    g_ctx->cull = m;
}
void glBlendFuncSeparate(int s, int d, int sa, int da)
{
    if (!outside()) return;
    if ((!blend_ok(s) && s != GL_SRC_ALPHA_SATURATE) || !blend_ok(d) ||
        (!blend_ok(sa) && sa != GL_SRC_ALPHA_SATURATE) || !blend_ok(da))
        return gl_error(GL_INVALID_ENUM);
    if (!gl_sync()) return;
    g_ctx->src = s;
    g_ctx->dst = d;
    g_ctx->src_alpha = sa;
    g_ctx->dst_alpha = da;
}
void glBlendFunc(int s, int d) { glBlendFuncSeparate(s, d, s, d); }
static bool equation_ok(int m)
{
    return m == GL_FUNC_ADD || m == GL_FUNC_SUBTRACT || m == GL_FUNC_REVERSE_SUBTRACT ||
           m == GL_MIN || m == GL_MAX;
}
void glBlendEquationSeparate(int rgb, int alpha)
{
    if (!outside()) return;
    if (!equation_ok(rgb) || !equation_ok(alpha)) return gl_error(GL_INVALID_ENUM);
    if (!gl_sync()) return;
    g_ctx->equation = rgb;
    g_ctx->eq_alpha = alpha;
}
void glBlendEquation(int m) { glBlendEquationSeparate(m, m); }
void glBlendColor(float r, float g, float b, float a)
{
    if (outside() && gl_sync())
        memcpy(g_ctx->blend_color, (float[]){sat(r), sat(g), sat(b), sat(a)}, 4 * sizeof(float));
}
void glStencilMaskSeparate(int face, unsigned mask)
{
    if (!outside()) return;
    if (!face_ok(face)) return gl_error(GL_INVALID_ENUM);
    if (!gl_sync()) return;
    if (face != GL_BACK) g_ctx->swrite = (u8)mask;
    if (face != GL_FRONT) g_ctx->back_write = (u8)mask;
}
void glStencilMask(unsigned mask) { glStencilMaskSeparate(GL_FRONT_AND_BACK, mask); }
void glStencilFuncSeparate(int face, int f, int ref, unsigned mask)
{
    if (!outside()) return;
    if (!face_ok(face) || !comparison(f)) return gl_error(GL_INVALID_ENUM);
    if (!gl_sync()) return;
    u8 value = ref < 0 ? 0 : ref > 255 ? 255 : ref;
    if (face != GL_BACK) {
        g_ctx->sfunc = f;
        g_ctx->sref = value;
        g_ctx->smask = (u8)mask;
    }
    if (face != GL_FRONT) {
        g_ctx->back_func = f;
        g_ctx->back_ref = value;
        g_ctx->back_mask = (u8)mask;
    }
}
void glStencilFunc(int f, int ref, unsigned mask)
{
    glStencilFuncSeparate(GL_FRONT_AND_BACK, f, ref, mask);
}
void glStencilOpSeparate(int face, int a, int b, int d)
{
    if (!outside()) return;
    if (!face_ok(face) || !op_ok(a) || !op_ok(b) || !op_ok(d)) return gl_error(GL_INVALID_ENUM);
    if (!gl_sync()) return;
    int ops[] = {a, b, d};
    if (face != GL_BACK) memcpy(g_ctx->sops, ops, sizeof(ops));
    if (face != GL_FRONT) memcpy(g_ctx->back_ops, ops, sizeof(ops));
}
void glStencilOp(int a, int b, int d) { glStencilOpSeparate(GL_FRONT_AND_BACK, a, b, d); }
void glScissor(int x, int y, int w, int h)
{
    if (!outside())
        return;
    if (w < 0 || h < 0)
        return gl_error(GL_INVALID_VALUE);
    if (!gl_sync())
        return;
    g_ctx->box[0] = x;
    g_ctx->box[1] = y;
    g_ctx->box[2] = w;
    g_ctx->box[3] = h;
}
void glColorMask(bool r, bool g, bool b, bool a)
{
    if (!outside())
        return;
    if (!gl_sync())
        return;
    g_ctx->mask[0] = r;
    g_ctx->mask[1] = g;
    g_ctx->mask[2] = b;
    g_ctx->mask[3] = a;
}
void glShadeModel(int m)
{
    if (!outside())
        return;
    if (m != GL_FLAT && m != GL_SMOOTH)
        return gl_error(GL_INVALID_ENUM);
    g_ctx->shade = m;
}
void glPointSize(float v)
{
    if (!outside())
        return;
    if (!(v > 0) || !isfinite(v))
        return gl_error(GL_INVALID_VALUE);
    g_ctx->size = v;
}
void glLineWidth(float v)
{
    if (!outside())
        return;
    if (!(v > 0) || !isfinite(v))
        return gl_error(GL_INVALID_VALUE);
    g_ctx->width = v;
}
void glClearStencil(int v)
{
    if (outside())
        g_ctx->sclear = (u8)v;
}
void glClearDepthf(float z)
{
    if (outside())
        g_ctx->depth_clear = sat(z);
}
void glClearDepth(double z) { glClearDepthf((float)z); }
void glDepthRangef(float a, float b)
{
    if (outside()) {
        g_ctx->range[0] = sat(a);
        g_ctx->range[1] = sat(b);
    }
}
void glDepthRange(double a, double b) { glDepthRangef((float)a, (float)b); }
void glPolygonOffset(float f, float u)
{
    if (outside()) {
        g_ctx->factor = f;
        g_ctx->units = u;
    }
}
void glClearColor(float r, float g, float b, float a)
{
    if (classic_bound()) return CLASSIC(glClearColor)(r, g, b, a);
    if (outside()) {
        float v[4] = {sat(r), sat(g), sat(b), sat(a)};
        memcpy(g_ctx->clear, v, sizeof v);
    }
}
void glLightfv(int light, int p, const float *v)
{
    if (classic_bound()) return CLASSIC(glLightfv)(light, p, v);
    if (!outside())
        return;
    if (!v)
        return gl_error(GL_INVALID_VALUE);
    if (light != GL_LIGHT0)
        return gl_error(GL_INVALID_ENUM);
    if (p == GL_POSITION) {
        float d[4];
        m_apply(g_ctx->stack[0][g_ctx->sp[0]], v, d);
        memcpy(g_ctx->light_dir, d, 3 * sizeof(float));
    } else if (p == GL_AMBIENT || p == GL_DIFFUSE)
        memcpy(p == GL_AMBIENT ? g_ctx->light_amb : g_ctx->light_diff, v, 3 * sizeof(float));
    else
        gl_error(GL_INVALID_ENUM);
}
void glColorMaterial(int face, int m)
{
    if (!outside())
        return;
    if (!face_ok(face) || (m != GL_AMBIENT && m != GL_DIFFUSE && m != GL_AMBIENT_AND_DIFFUSE &&
                           m != GL_EMISSION && m != GL_SPECULAR))
        return gl_error(GL_INVALID_ENUM);
    g_ctx->material_mode = m;
}
void glMaterialfv(int face, int p, const float *v)
{
    if (!g_ctx)
        return;
    if (!face_ok(face))
        return gl_error(GL_INVALID_ENUM);
    if (!v)
        return gl_error(GL_INVALID_VALUE);
    switch (p) {
    case GL_SHININESS:
        if (*v < 0 || *v > 128)
            return gl_error(GL_INVALID_VALUE);
        g_ctx->shininess = *v;
        break;
    case GL_AMBIENT_AND_DIFFUSE:
    case GL_AMBIENT:
    case GL_DIFFUSE:
        if (p != GL_DIFFUSE)
            memcpy(g_ctx->ambient, v, 4 * sizeof(float));
        if (p != GL_AMBIENT)
            memcpy(g_ctx->diffuse, v, 4 * sizeof(float));
        break;
    case GL_EMISSION:
    case GL_SPECULAR:
        memcpy(p == GL_EMISSION ? g_ctx->emission : g_ctx->specular, v, 4 * sizeof(float));
        break;
    default:
        gl_error(GL_INVALID_ENUM);
    }
}
void glFogf(int p, float v)
{
    if (!outside())
        return;
    switch (p) {
    case GL_FOG_MODE:
        if (v != GL_LINEAR && v != GL_EXP && v != GL_EXP2)
            return gl_error(GL_INVALID_ENUM);
        g_ctx->fog_mode = (int)v;
        break;
    case GL_FOG_DENSITY:
        if (!(v >= 0))
            return gl_error(GL_INVALID_VALUE);
        g_ctx->density = v;
        break;
    case GL_FOG_START:
        g_ctx->start = v;
        break;
    case GL_FOG_END:
        g_ctx->end = v;
        break;
    default:
        gl_error(GL_INVALID_ENUM);
    }
}
void glFogfv(int p, const float *v)
{
    if (!outside())
        return;
    if (!v)
        return gl_error(GL_INVALID_VALUE);
    if (p == GL_FOG_COLOR)
        memcpy(g_ctx->fog_color, v, 4 * sizeof(float));
    else
        glFogf(p, *v);
}
