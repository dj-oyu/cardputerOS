/* Assemble before clipping so a rejected vertex never joins two primitives. */
static float side(const clip_vertex *v, int plane)
{
    return v->p[3] + (plane & 1 ? -1 : 1) * v->p[plane / 2];
}
static clip_vertex cut(clip_vertex a, clip_vertex b, float da, float db)
{
    float t = da / (da - db);
    for (int j = 0; j < 4; j++) {
        a.p[j] += t * (b.p[j] - a.p[j]);
        a.rgba[j] += t * (b.rgba[j] - a.rgba[j]);
        if (j < 2)
            a.uv[j] += t * (b.uv[j] - a.uv[j]);
    }
    for (unsigned j = 0; j < 32; j++) a.vary[j] += t * (b.vary[j] - a.vary[j]);
    return a;
}
static i16 fixed12(float x)
{
    return !(x >= -32768) ? -32768 : x >= 32767 ? 32767 : (i16)(x + (x < 0 ? -.5f : .5f));
}
static screen_vertex window(clip_vertex a)
{
    cz_gl_ctx_t *c = g_ctx;
    int *b = c->viewport;
    float r = a.p[3] > 1e-20f ? 1 / a.p[3] : 0;
    screen_vertex o = {.alpha = a.rgba[3], .u = a.uv[0], .t = a.uv[1]};
    o.v.xs = fixed12((b[0] + .5f * (1 + a.p[0] * r) * b[2]) * 16);
    o.v.ys = fixed12((c->target_h - (float)b[1] - .5f * (1 + a.p[1] * r) * b[3]) * 16);
    o.v.zs = sat(c->range[0] + (c->range[1] - c->range[0]) * .5f * (1 + a.p[2] * r));
    o.v.rhw = r;
    o.v.r = sat(a.rgba[0]);
    o.v.g = sat(a.rgba[1]);
    o.v.b = sat(a.rgba[2]);
    return o;
}
static void enqueue(screen_vertex a, screen_vertex b, screen_vertex d, bool polygon,
                    const float *va, const float *vb, const float *vd)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!a.v.rhw || !b.v.rhw || !d.v.rhw || c->failure)
        return;
    screen_vertex tri[3] = {a, b, d};
    bool front = true;
    if (polygon) {
        float area = (float)(b.v.xs - a.v.xs) * (d.v.ys - a.v.ys) -
                     (float)(b.v.ys - a.v.ys) * (d.v.xs - a.v.xs);
        front = (area < 0) == (c->front == GL_CCW);
        if (c->cull_back &&
            (c->cull == GL_FRONT_AND_BACK || (front ? GL_FRONT : GL_BACK) == c->cull))
            return;
        gradients g;
        if (c->offset && slopes(tri, &g)) {
            float x = 0, y = 0;
            for (int j = 0; j < 3; j++) {
                x += tri[j].v.zs * g.dx[j];
                y += tri[j].v.zs * g.dy[j];
            }
            float bias =
                c->factor * (fabsf(x) > fabsf(y) ? fabsf(x) : fabsf(y)) + c->units / 16777215.f;
            for (int j = 0; j < 3; j++)
                tri[j].v.zs = sat(tri[j].v.zs + bias);
        }
    }
    if (c->bounded && !c->texture.framebuffer) {
        for (int i = 0; i < 3; ++i)
            damage_point(c, tri[i].v.xs / 16, tri[i].v.ys / 16);
    }
    if (c->nverts + 3 > c->vert_max && !gl_sync())
        return;
    if (shader_bound()) {
        if (!c->vary_queue) c->vary_queue = cz_calloc(c->vert_max, sizeof(*c->vary_queue));
        if (!c->vary_queue) {
            c->failure = -CZ_ENOMEM;
            return gl_error(GL_OUT_OF_MEMORY);
        }
        const float *src[] = {va, vb, vd};
        for (int j = 0; j < 3; j++)
            memcpy(c->vary_queue[c->nverts + j], src[j], sizeof(c->vary));
    }
    c->back_faces[c->nverts / 3] = !front;
    memcpy(c->queue + c->nverts, tri, sizeof tri);
    c->nverts += 3;
}
static void triangle(clip_vertex a, clip_vertex b, clip_vertex d)
{
    clip_vertex v[2][12];
    clip_vertex *p = v[0], *q = v[1];
    if (g_ctx->shade == GL_FLAT && !shader_bound()) {
        memcpy(a.rgba, d.rgba, sizeof d.rgba);
        memcpy(b.rgba, d.rgba, sizeof d.rgba);
    }
    p[0] = a;
    p[1] = b;
    p[2] = d;
    int n = 3;
    for (int plane = 0; plane < 6; plane++) {
        int count = 0;
        clip_vertex prev = p[n - 1];
        float da = side(&prev, plane);
        for (int i = 0; i < n; i++) {
            float db = side(&p[i], plane);
            if ((da < 0 && db > 0) || (db < 0 && da > 0))
                q[count++] = cut(prev, p[i], da, db);
            if (db >= 0)
                q[count++] = p[i];
            prev = p[i];
            da = db;
        }
        if (count < 3)
            return;
        n = count;
        clip_vertex *tmp = p;
        p = q;
        q = tmp;
    }
    for (int i = 2; i < n; i++)
        enqueue(window(p[0]), window(p[i - 1]), window(p[i]), true,
                p[0].vary, p[i-1].vary, p[i].vary);
}
static screen_vertex shift(screen_vertex a, float x, float y)
{
    a.v.xs = fixed12(a.v.xs + x);
    a.v.ys = fixed12(a.v.ys + y);
    return a;
}
static void stroke(clip_vertex a, clip_vertex b, bool point, float size)
{
    if (g_ctx->shade == GL_FLAT && !shader_bound())
        memcpy(a.rgba, b.rgba, sizeof a.rgba);
    for (int i = 0; i < 6; i++) {
        float x = side(&a, i), y = side(&b, i);
        if (x < 0 && y < 0)
            return;
        if (x < 0)
            a = cut(a, b, x, y);
        else if (y < 0)
            b = cut(a, b, x, y);
    }
    screen_vertex p = window(a), q = window(b);
    float dx = q.v.xs - p.v.xs, dy = q.v.ys - p.v.ys, l = sqrtf(dx * dx + dy * dy);
    float r = 8 * (point ? size : g_ctx->width), x = 0, y = r;
    if (!l) {
        q = shift(p, r, 0);
        p = shift(p, -r, 0);
    } else {
        x = -dy / l * r;
        y = dx / l * r;
    }
    screen_vertex u = shift(p, x, y), v = shift(p, -x, -y), w = shift(q, -x, -y),
                  t = shift(q, x, y);
    if (point && shader_bound()) {
        /* The fixed-function UV slots are free for programmable sprites. */
        u.u = v.u = v.t = w.t = 0;
        w.u = t.u = u.t = t.t = 1;
    }
    enqueue(u, v, w, false, a.vary, a.vary, b.vary);
    enqueue(u, w, t, false, a.vary, b.vary, b.vary);
}
#include "gl_layer.inc"

void glBegin(int mode)
{
    if (classic_bound()) return CLASSIC(glBegin)(mode);
    /* An intervening array binding only changes the source of future
     * vertices. Keep completed screen triangles in order until a real
     * state change, a different primitive, or an explicit drain. */
    if (!outside_arrays()) return;
    cz_gl_ctx_t *c = g_ctx;
    if (c->layer_count && (mode != GL_TRIANGLES || !layer_ortho(c)))
        layer_flush(c);
    if (!gl_valid_mode(mode))
        return gl_error(GL_INVALID_ENUM);
    int w;
    if (!texture_target(c, &w, &c->target_h))
        return gl_error(GL_INVALID_FRAMEBUFFER_OPERATION);
    if (shader_bound() && !shader_graphics()) return gl_error(GL_INVALID_OPERATION);
    if (texture_feedback(c)) return gl_error(GL_INVALID_OPERATION);
    c->mode = mode;
    c->count = 0;
    c->layer_active = c->layer && mode == GL_TRIANGLES && layer_ortho(c);
    if (c->layer_active) {
        /* Preserve submission order when mixing fixed-function modes. */
        if (c->nverts && !gl_sync()) {
            c->layer_active = false;
            return;
        }
        if (!c->layer_stream) c->layer_stream = layer_map(c);
        if (!c->layer_stream) {
            c->layer_active = false;
            return gl_error(GL_OUT_OF_MEMORY);
        }
    }
    c->in_begin = true;
}
void glEnd(void)
{
    if (classic_bound()) return CLASSIC(glEnd)();
    if (!gl_inside())
        return gl_error(GL_INVALID_OPERATION);
    cz_gl_ctx_t *c = g_ctx;
    if (c->mode == GL_LINE_LOOP && c->count > 1)
        stroke(c->assembly[1], c->assembly[0], false, 0);
    c->in_begin = false;
    if (c->layer_active) {
        c->layer_active = false;
        /* glEnd drops a partial primitive, not the complete ones.
         * Client vertices have already been copied into private storage. */
        c->layer_count -= c->count;
        c->count = 0;
    }
}
static void gl_emit_clip(const float clip[4], const float rgba[4], const float uv[2], float size)
{
    if (!gl_inside())
        return gl_error(GL_INVALID_OPERATION);
    cz_gl_ctx_t *c = g_ctx;
    if (c->arrays.discard) return;
    clip_vertex *p = c->assembly, a;
    memcpy(a.vary, c->vary, sizeof a.vary);
    memcpy(a.p, clip, sizeof a.p);
    memcpy(a.rgba, rgba, sizeof a.rgba);
    memcpy(a.uv, uv, sizeof a.uv);
    u32 i = c->count++;
    switch (c->mode) {
    case GL_POINTS:
        stroke(a, a, true, size);
        break;
    case GL_LINES:
        if (i & 1)
            stroke(p[0], a, false, 0);
        else
            p[0] = a;
        break;
    case GL_LINE_LOOP:
    case GL_LINE_STRIP:
        if (i)
            stroke(p[1], a, false, 0);
        else
            p[0] = a;
        p[1] = a;
        break;
    case GL_TRIANGLES:
        if (i % 3 == 2)
            triangle(p[0], p[1], a);
        else
            p[i % 3] = a;
        break;
    case GL_TRIANGLE_STRIP:
        if (i >= 2)
            triangle(p[0], p[1], a);
        p[i & 1] = a;
        break;
    case GL_TRIANGLE_FAN:
        if (i >= 2)
            triangle(p[0], p[1], a);
        if (!i)
            p[0] = a;
        p[1] = a;
        break;
    case GL_QUADS:
        if (i % 4 == 3) {
            if (c->shade == GL_FLAT && !shader_bound())
                memcpy(p[2].rgba, a.rgba, sizeof a.rgba);
            triangle(p[0], p[1], p[2]);
            triangle(p[0], p[2], a);
        } else
            p[i % 4] = a;
        break;
    }
}
static float dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static void unit3(float *v)
{
    float n = sqrtf(dot3(v, v));
    if (n > 0)
        for (int i = 0; i < 3; i++)
            v[i] /= n;
}
static void lighting(cz_gl_ctx_t *c, const float *m, float *rgba)
{
    /* Cofactor columns divided by determinant give inverse transpose. */
    float n[3] = {0}, l[3], det = 0;
    for (int i = 0; i < 3; i++) {
        const float *a = m + 4 * ((i + 1) % 3), *b = m + 4 * ((i + 2) % 3);
        for (int j = 0; j < 3; j++) {
            int u = (j + 1) % 3, v = (j + 2) % 3;
            float co = a[u] * b[v] - a[v] * b[u];
            if (!i)
                det += m[j] * co;
            n[j] += c->cur_normal[i] * co;
        }
    }
    for (int i = 0; i < 3; i++) {
        n[i] = det ? n[i] / det : 0;
        l[i] = -c->light_dir[i];
    }
    if (c->normalize)
        unit3(n);
    unit3(l);
    float diffuse = sat(dot3(n, l)), halfway[] = {l[0], l[1], l[2] + 1};
    unit3(halfway);
    float spec = diffuse > 0 ? powf(sat(dot3(n, halfway)), c->shininess) : 0;
    int mode = c->color_material ? c->material_mode : 0;
    for (int i = 0; i < 3; i++) {
        float a = mode == GL_AMBIENT || mode == GL_AMBIENT_AND_DIFFUSE ? rgba[i] : c->ambient[i];
        float d = mode == GL_DIFFUSE || mode == GL_AMBIENT_AND_DIFFUSE ? rgba[i] : c->diffuse[i];
        float s = mode == GL_SPECULAR ? rgba[i] : c->specular[i];
        float e = mode == GL_EMISSION ? rgba[i] : c->emission[i];
        rgba[i] = sat(e + a * c->light_amb[i] +
                      (c->light0 ? c->light_diff[i] * (d * diffuse + s * spec) : 0));
    }
    if (mode != GL_DIFFUSE && mode != GL_AMBIENT_AND_DIFFUSE)
        rgba[3] = c->diffuse[3];
}
void glVertex4f(float x, float y, float z, float w)
{
    if (!gl_inside())
        return gl_error(GL_INVALID_OPERATION);
    cz_gl_ctx_t *c = g_ctx;
    if (c->layer_active) {
        if (w == 1 && z == 0) return layer_vertex(c, x, y);
        /* Submit complete primitives and continue the current one in
         * clip space. Its first two colours are already in assembly. */
        unsigned tail = c->layer_count % 3;
        c->layer_active = false;
        layer_flush(c);
        for (unsigned i = 0; i < tail; ++i) {
            float v[] = {c->layer_xy[i][0], c->layer_xy[i][1] + c->layer_top, 0, 1};
            m_apply(c->stack[1][c->sp[1]], v, c->assembly[i].p);
            memset(c->assembly[i].uv, 0, sizeof c->assembly[i].uv);
            memset(c->assembly[i].vary, 0, sizeof c->assembly[i].vary);
        }
        c->count = tail;
    }
    float v[4] = {x, y, z, w}, eye[4], clip[4], rgba[4];
    const float *m = c->stack[0][c->sp[0]];
    m_apply(m, v, eye);
    m_apply(c->stack[1][c->sp[1]], eye, clip);
    memcpy(rgba, c->cur_color, sizeof rgba);
    if (c->lighting)
        lighting(c, m, rgba);
    if (c->fog) {
        float dist = fabsf(eye[2]), f = dist * c->density;
        f = c->fog_mode == GL_LINEAR
                ? (c->end != c->start ? sat((c->end - dist) / (c->end - c->start)) : 0)
                : expf(c->fog_mode == GL_EXP ? -f : -f * f);
        for (int i = 0; i < 3; i++)
            rgba[i] = f * rgba[i] + (1 - f) * c->fog_color[i];
    }
    float q = c->texture.uv[3];
    float uv[2] = {q ? c->texture.uv[0] / q : 0, q ? c->texture.uv[1] / q : 0};
    gl_emit_clip(clip, rgba, uv, g_ctx->size);
}
static __attribute__((noinline)) void vertex2_general(float x, float y)
{
    cz_gl_ctx_t *c = cz__gl_bound();
    if (c && c->in_begin && c->layer_active) return layer_vertex(c, x, y);
    if (c && c->classic) return CLASSIC(glVertex2f)(x, y);
    glVertex4f(x, y, 0, 1);
}
void glVertex2f(float x, float y)
{
    cz_gl_ctx_t *c = gl_hot_context();
    if (c && c->in_begin && c->layer_active && c->layer_count < c->layer_capacity)
        return layer_vertex_room(c, x, y);
    vertex2_general(x, y);
}

void glVertex3f(float x, float y, float z) {
    if (classic_bound()) return CLASSIC(glVertex3f)(x, y, z);
    glVertex4f(x, y, z, 1); }
void glVertex3fv(const float *v)
{
    if (v)
        glVertex3f(v[0], v[1], v[2]);
    else
        gl_error(GL_INVALID_VALUE);
}
void glColor4f(float r, float g, float b, float a)
{
    if (g_ctx) {
        float v[4] = {r, g, b, a};
        memcpy(g_ctx->cur_color, v, sizeof v);
    }
}
/* Fold each division at compile time. Multiplying by a rounded 1/255
 * instead changes some colours by one float ULP before RGB565 packing. */
#define UNORM4(i) (i)/255.f, ((i)+1)/255.f, ((i)+2)/255.f, ((i)+3)/255.f
#define UNORM16(i) UNORM4(i), UNORM4((i)+4), UNORM4((i)+8), UNORM4((i)+12)
static const float color_byte[256] = {
    UNORM16(0),   UNORM16(16),  UNORM16(32),  UNORM16(48),
    UNORM16(64),  UNORM16(80),  UNORM16(96),  UNORM16(112),
    UNORM16(128), UNORM16(144), UNORM16(160), UNORM16(176),
    UNORM16(192), UNORM16(208), UNORM16(224), UNORM16(240),
};
#undef UNORM16
#undef UNORM4

void glColor4ub(u8 r, u8 g, u8 b, u8 a)
{
    glColor4f(color_byte[r], color_byte[g], color_byte[b], color_byte[a]);
}
static inline void set_rgb(cz_gl_ctx_t *c, u8 r, u8 g, u8 b)
{
    c->cur_color[0] = color_byte[r];
    c->cur_color[1] = color_byte[g];
    c->cur_color[2] = color_byte[b];
    c->cur_color[3] = 1.f;
}
static __attribute__((noinline)) void color3_general(u8 r, u8 g, u8 b)
{
    cz_gl_ctx_t *c = cz__gl_bound();
    if (!c) return;
    if (c->classic) return CLASSIC(glColor3ub)(r, g, b);
    set_rgb(c, r, g, b);
}

void glColor3ub(u8 r, u8 g, u8 b)
{
    cz_gl_ctx_t *c = gl_hot_context();
    if (c && !c->classic) return set_rgb(c, r, g, b);
    color3_general(r, g, b);
}

void glColor3f(float r, float g, float b) {
    if (classic_bound()) return CLASSIC(glColor3f)(r, g, b);
    glColor4f(r, g, b, 1); }
void glColor3fv(const float *v)
{
    if (v)
        glColor3f(v[0], v[1], v[2]);
    else
        gl_error(GL_INVALID_VALUE);
}
void glNormal3f(float x, float y, float z)
{
    if (classic_bound()) return CLASSIC(glNormal3f)(x, y, z);
    if (g_ctx) {
        float v[3] = {x, y, z};
        memcpy(g_ctx->cur_normal, v, sizeof v);
    }
}
