/* Shader Lab renderer: custom vertex and span shaders of ShapoGFX 3D.
 *
 * A span shader gets a run of pixels of one triangle and writes them.  Here
 * the vertex shader stores the world-space normal in the vertex color; the
 * span shader finds the world position from the screen position and depth.
 * Both are computed exactly every KNOT pixels and are linear in between.
 *
 * Reflections and refractions look into environment(), the same formula that
 * draws the background, so no shader reads pixels that are already drawn and
 * the bands of a frame can be rendered on different cores in any order.     */
#include "lab.h"

#include <new>

#include "shapoco/gfx3d/gfx3d.hpp"
#include "shapoco/gfx3d/shader.hpp"

namespace g2 = shapoco::gfx2d;
namespace g3 = shapoco::gfx3d;
using g3::vec3f;

namespace {

constexpr float PI = 3.14159265f;
constexpr float FOV_Y = 0.70f, Z_NEAR = 1.0f, Z_FAR = 20.0f;
constexpr float FLOOR_Y = -1.15f;
constexpr int   KNOT = 8;
constexpr int   NOISE = 16;             /* lattice points per axis, power of two */
constexpr size_t ARENA = 288 * 1024;
const vec3f EYE = {0.0f, 0.65f, 4.1f};

struct Frame {                          /* what the shaders read, constant during a frame */
    vec3f right, up, forward;           /* the camera's axes */
    float projA, projB, invX, invY;     /* depth -> view z, screen -> view x and y */
    vec3f toLight;
    vec3f mx, my, mz;                   /* the model's axes in the world */
    float time;
    uint8_t noise[NOISE * NOISE * NOISE];
};

/* ---- small math ----------------------------------------------------------- */
inline float clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
inline float maxf(float a, float b) { return a > b ? a : b; }
inline int   ifloor(float x) { return (int)__builtin_floorf(x); }
inline float fract(float x) { return x - __builtin_floorf(x); }
inline vec3f mul(const vec3f &a, const vec3f &b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
/* sin(2 pi x) to about 0.1%: cheap enough for every pixel */
inline float wave(float x)
{
    x = x - __builtin_floorf(x + 0.5f);
    const float y = x * (8.0f - 16.0f * __builtin_fabsf(x));
    return y * (0.775f + 0.225f * __builtin_fabsf(y));
}

/* Smooth noise 0..1 that repeats after NOISE units */
float noise3(const Frame &f, const vec3f &p)
{
    const int ix = ifloor(p.x), iy = ifloor(p.y), iz = ifloor(p.z);
    float x = p.x - (float)ix, y = p.y - (float)iy, z = p.z - (float)iz;
    x = x * x * (3.0f - 2.0f * x);
    y = y * y * (3.0f - 2.0f * y);
    z = z * z * (3.0f - 2.0f * z);
    constexpr int M = NOISE - 1;
    const int x0 = ix & M, x1 = (ix + 1) & M;
    const uint8_t *a = f.noise + ((iz & M) * NOISE + (iy & M)) * NOISE;
    const uint8_t *b = f.noise + ((iz & M) * NOISE + ((iy + 1) & M)) * NOISE;
    const uint8_t *c = f.noise + (((iz + 1) & M) * NOISE + (iy & M)) * NOISE;
    const uint8_t *d = f.noise + (((iz + 1) & M) * NOISE + ((iy + 1) & M)) * NOISE;
    auto row = [&](const uint8_t *t) { return (float)t[x0] + (float)(t[x1] - t[x0]) * x; };
    const float ra = row(a), rb = row(b), rc = row(c), rd = row(d);
    const float lo = ra + (rb - ra) * y, hi = rc + (rd - rc) * y;
    return (lo + (hi - lo) * z) * (1.0f / 255.0f);
}

/* ---- the surroundings ------------------------------------------------------ */
const vec3f HORIZON = {0.78f, 0.84f, 0.92f};

inline vec3f sky(const Frame &f, const vec3f &d)
{
    const vec3f zenith = {0.10f, 0.24f, 0.58f};
    vec3f c = g3::lerp(HORIZON, zenith, clamp01(d.y * 1.6f));
    float s = maxf(0.0f, g3::dot(d, f.toLight));
    s *= s, s *= s, s *= s, s *= s, s *= s;                 /* ^32 */
    const float sun = s * 0.35f + s * s * s * s * 1.5f;
    return c + vec3f{1.0f, 0.93f, 0.75f} * sun;
}

/* The floor at (x, z), dist away from the viewer */
inline vec3f floorColor(float x, float z, float dist)
{
    const bool light = ((ifloor(x) + ifloor(z)) & 1) != 0;
    vec3f c = light ? vec3f{0.86f, 0.84f, 0.78f} : vec3f{0.13f, 0.27f, 0.33f};
    const float sx = x + 0.35f, sz = z + 0.15f;             /* below the model, away from the light */
    const float s = maxf(0.0f, 1.0f - (sx * sx + sz * sz) * 0.55f);
    c = c * (1.0f - 0.65f * s);
    const float haze = dist / (dist + 14.0f);
    return g3::lerp(c, HORIZON, haze * haze * 1.4f > 1.0f ? 1.0f : haze * haze * 1.4f);
}

/* What a ray from p in the direction d (unit length) sees, without the model */
inline vec3f environment(const Frame &f, const vec3f &p, const vec3f &d)
{
    if (d.y > -0.01f)
        return sky(f, d);
    const float t = (FLOOR_Y - p.y) / d.y;
    if (t < 0.0f)
        return vec3f{0.10f, 0.15f, 0.18f};
    return floorColor(p.x + d.x * t, p.z + d.z * t, t);
}

/* ---- pixels ------------------------------------------------------------------ */
/* Ordered dithering hides the steps of RGB565 in the smooth gradients */
const float BAYER[4][4] = {
    {0.03f, 0.53f, 0.16f, 0.66f}, {0.78f, 0.28f, 0.91f, 0.41f},
    {0.22f, 0.72f, 0.09f, 0.59f}, {0.97f, 0.47f, 0.84f, 0.34f},
};
inline uint16_t pack(const vec3f &c, float dither)
{
    const int r = (int)(clamp01(c.x) * 30.99f + dither);
    const int g = (int)(clamp01(c.y) * 62.99f + dither);
    const int b = (int)(clamp01(c.z) * 30.99f + dither);
    return (uint16_t)((r > 31 ? 31 : r) << 11 | (g > 63 ? 63 : g) << 5 | (b > 31 ? 31 : b));
}

inline vec3f rayThrough(const Frame &f, float sx, float sy)
{
    const float x = (sx * (2.0f / LAB_W) - 1.0f) * f.invX;
    const float y = (1.0f - sy * (2.0f / LAB_H)) * f.invY;
    return f.right * x + f.up * y + f.forward;              /* depth 1, not unit length */
}

struct Surface {
    vec3f p, n, v;                      /* world position, normal, direction of view */
};

/* Calls color(surface) for each pixel of the span and writes the result */
template <class F>
inline void eachPixel(const Frame &f, const g3::SpanArgs &a, F color)
{
    auto at = [&](int i) {
        const float k = (float)i;
        const float z = ((float)a.z + (float)a.dz * k) * (1.0f / 16777216.0f);
        const float depth = f.projB / (z + f.projA);
        const vec3f ray = rayThrough(f, (float)a.screenX + 0.5f + k, (float)a.screenY + 0.5f);
        constexpr float S = 1.0f / (65536.0f * 127.5f);
        const vec3f n = {((float)a.r + (float)a.dr * k) * S - 1.0f,
                         ((float)a.g + (float)a.dg * k) * S - 1.0f,
                         ((float)a.b + (float)a.db * k) * S - 1.0f};
        return Surface{EYE + ray * depth, g3::normalize(n), g3::normalize(ray)};
    };
    uint16_t *out = (uint16_t *)a.row + a.x;
    const float *dither = BAYER[a.screenY & 3];
    Surface s = at(0);
    for (int i = 0; i < a.n;) {
        const int len = a.n - i < KNOT ? a.n - i : KNOT;
        const Surface e = at(i + len);
        const float k = 1.0f / (float)len;
        const vec3f dp = (e.p - s.p) * k, dn = (e.n - s.n) * k, dv = (e.v - s.v) * k;
        for (int j = 0; j < len; j++) {
            *out++ = pack(color(s), dither[(a.screenX + i + j) & 3]);
            s.p = s.p + dp, s.n = s.n + dn, s.v = s.v + dv;
        }
        s = e;
        i += len;
    }
}

inline vec3f toModel(const Frame &f, const vec3f &p)
{
    return {g3::dot(p, f.mx), g3::dot(p, f.my), g3::dot(p, f.mz)};
}

inline float shine(const Frame &f, const Surface &s)        /* Blinn-Phong, exponent 64 */
{
    float h = maxf(0.0f, g3::dot(s.n, g3::normalize(f.toLight - s.v)));
    h *= h, h *= h, h *= h, h *= h, h *= h, h *= h;
    return h;
}

/* ---- the shaders --------------------------------------------------------------- */
/* Vertex stage of all of them: the normal, turned into the world, as a color */
void normalToColor(const g3::VertexShaderContext &ctx, const g3::VertexIn &in, uint16_t, g3::VertexOut &out)
{
    const Frame &f = *(const Frame *)ctx.user;
    const vec3f n = f.mx * in.normal.x + f.my * in.normal.y + f.mz * in.normal.z;
    out.color = n * 0.5f + vec3f{0.5f, 0.5f, 0.5f};
}

void backdropSpan(const g3::SpanShaderContext &, g3::SpanArgs &a)
{
    const Frame &f = *(const Frame *)a.user;
    uint16_t *out = (uint16_t *)a.row + a.x;
    const float *dither = BAYER[a.screenY & 3];
    vec3f ray = rayThrough(f, (float)a.screenX + 0.5f, (float)a.screenY + 0.5f);
    const vec3f step = f.right * (2.0f / LAB_W * f.invX);
    if (ray.y < -0.01f) {               /* no roll: a row of the floor has one distance */
        const float t = (FLOOR_Y - EYE.y) / ray.y;
        float x = EYE.x + ray.x * t, z = EYE.z + ray.z * t;
        for (int i = 0; i < a.n; i++) {
            out[i] = pack(floorColor(x, z, t), dither[(a.screenX + i) & 3]);
            x += step.x * t, z += step.z * t;
        }
        return;
    }
    for (int i = 0; i < a.n; i++) {
        out[i] = pack(sky(f, g3::normalize(ray)), dither[(a.screenX + i) & 3]);
        ray = ray + step;
    }
}

void toonSpan(const g3::SpanShaderContext &, g3::SpanArgs &a)
{
    const Frame &f = *(const Frame *)a.user;
    eachPixel(f, a, [&](const Surface &s) -> vec3f {
        if (-g3::dot(s.n, s.v) < 0.27f)
            return {0.05f, 0.04f, 0.10f};                   /* the outline */
        if (shine(f, s) > 0.45f)
            return {1.0f, 1.0f, 0.95f};
        const float d = g3::dot(s.n, f.toLight);
        const vec3f base = {1.0f, 0.42f, 0.30f};
        return d > 0.55f ? base : (d > 0.05f ? base * 0.74f : mul(base, {0.42f, 0.38f, 0.62f}));
    });
}

void woodSpan(const g3::SpanShaderContext &, g3::SpanArgs &a)
{
    const Frame &f = *(const Frame *)a.user;
    eachPixel(f, a, [&](const Surface &s) -> vec3f {
        const vec3f m = toModel(f, s.p);
        const float bend = noise3(f, {m.x * 1.6f, m.y * 0.7f, m.z * 1.6f});
        const float x = m.x + 0.5f, z = m.z - 0.3f;         /* the trunk's center */
        const float ring = fract(__builtin_sqrtf(x * x + z * z) * 5.0f + bend * 1.8f);
        const float grain = noise3(f, {m.x * 26.0f, m.y * 2.0f, m.z * 26.0f});
        const float dark = ring * ring * (ring > 0.92f ? (1.0f - ring) * 12.5f : 1.0f);
        const vec3f c = g3::lerp(vec3f{0.80f, 0.52f, 0.27f}, vec3f{0.42f, 0.21f, 0.09f}, clamp01(dark + grain * 0.25f));
        const float d = maxf(0.0f, g3::dot(s.n, f.toLight));
        const float gloss = shine(f, s) * 0.45f;
        return c * (0.34f + 0.86f * d) + vec3f{gloss, gloss, gloss};
    });
}

void lavaSpan(const g3::SpanShaderContext &, g3::SpanArgs &a)
{
    const Frame &f = *(const Frame *)a.user;
    const float t = f.time;
    eachPixel(f, a, [&](const Surface &s) -> vec3f {
        const vec3f m = toModel(f, s.p);
        const float n1 = noise3(f, {m.x * 2.3f, m.y * 2.3f - t * 0.25f, m.z * 2.3f});
        const float n2 = noise3(f, {m.x * 5.7f + t * 0.15f, m.y * 5.7f, m.z * 5.7f + 7.0f});
        const float vein = 1.0f - __builtin_fabsf(n1 * 0.7f + n2 * 0.3f - 0.5f) * 6.5f;
        const float heat = clamp01(vein) * (0.85f + 0.15f * wave(t * 0.4f + n1));
        const float d = 0.25f + 0.75f * maxf(0.0f, g3::dot(s.n, f.toLight));
        const vec3f crust = vec3f{0.21f, 0.16f, 0.15f} * (d * (0.5f + n2));
        return crust + vec3f{1.5f * heat, 1.1f * heat * heat, 0.6f * heat * heat * heat * heat};
    });
}

void metalSpan(const g3::SpanShaderContext &, g3::SpanArgs &a)
{
    const Frame &f = *(const Frame *)a.user;
    eachPixel(f, a, [&](const Surface &s) -> vec3f {
        const vec3f c = environment(f, s.p, g3::reflect(s.v, s.n));
        return mul(c, {1.0f, 0.80f, 0.48f});
    });
}

void waterSpan(const g3::SpanShaderContext &, g3::SpanArgs &a)
{
    const Frame &f = *(const Frame *)a.user;
    const float t = f.time;
    eachPixel(f, a, [&](const Surface &s) -> vec3f {
        const vec3f &p = s.p;
        const vec3f ripple = {wave(p.y * 1.3f + p.z * 0.7f + t * 0.45f), wave(p.x * 1.1f - p.z * 0.9f + t * 0.35f),
                              wave(p.x * 0.8f + p.y * 1.5f - t * 0.40f)};
        const vec3f n = g3::normalize(s.n + ripple * 0.045f);
        const float c = maxf(0.0f, -g3::dot(s.v, n));
        constexpr float ETA = 1.0f / 1.33f;
        const float k = 1.0f - ETA * ETA * (1.0f - c * c);
        const vec3f in = s.v * ETA + n * (ETA * c - __builtin_sqrtf(k));
        const vec3f through = mul(environment(f, p, in), {0.62f, 0.90f, 0.96f});
        float fresnel = 1.0f - c;
        fresnel = fresnel * fresnel * fresnel * fresnel * fresnel * 0.96f + 0.04f;
        const float glint = shine(f, {p, n, s.v});
        return g3::lerp(through, environment(f, p, g3::reflect(s.v, n)), fresnel) + vec3f{glint, glint, glint};
    });
}

struct Entry {
    const char *name;
    g3::SpanShader span;                /* nullptr: the library's own shading */
};
const Entry SHADERS[LAB_SHADERS] = {
    {"Standard", nullptr}, {"Toon", toonSpan}, {"Wood", woodSpan},
    {"Lava", lavaSpan}, {"Metal", metalSpan}, {"Water", waterSpan},
};
const char *const MODELS[LAB_MODELS] = {"Torus", "Sphere", "Cube"};

}  // namespace

struct lab {
    g3::Graphics3D gfx;
    Frame frame;
    /* a scene refers to these until lab_end() */
    g3::Shader backdropShader, modelShader;
    g3::Material backdrop, model;
    alignas(16) uint8_t arena[ARENA];
};

const char *lab_shader_name(int i) { return SHADERS[i].name; }
const char *lab_model_name(int i) { return MODELS[i]; }
size_t lab_size(void) { return sizeof(lab); }

lab_t *lab_init(void *mem)
{
    lab *l = new (mem) lab;
    g3::Config cfg;
    cfg.screenWidth = LAB_W;
    cfg.screenHeight = LAB_H;
    cfg.arena = l->arena;
    cfg.arenaSize = ARENA;
    cfg.spanCapacity = 256;
    cfg.renderContexts = LAB_CTXS;
    l->gfx.init(cfg);
    uint32_t x = 0x9E3779B9u;
    for (uint8_t &v : l->frame.noise) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        v = (uint8_t)(x >> 24);
    }
    return l;
}

void lab_begin(lab_t *l, const lab_scene_t *sc)
{
    Frame &f = l->frame;
    g3::Graphics3D &g = l->gfx;
    const vec3f target = {0.0f, -0.08f, 0.0f};
    const float aspect = (float)LAB_W / LAB_H;
    const g3::mat4f proj = g3::mat4f::perspective(FOV_Y, aspect, Z_NEAR, Z_FAR);
    f.forward = g3::normalize(target - EYE);
    f.right = g3::normalize(g3::cross(f.forward, {0, 1, 0}));
    f.up = g3::cross(f.right, f.forward);
    f.projA = proj.m[10];
    f.projB = proj.m[14];
    f.invX = 1.0f / proj.m[0];
    f.invY = 1.0f / proj.m[5];
    f.toLight = g3::normalize({0.55f, 0.75f, 0.50f});
    f.time = sc->time;

    /* turn around the vertical axis, on top of a fixed tilt */
    const float c = __builtin_cosf(sc->angle), s = __builtin_sinf(sc->angle);
    const float ct = 0.7317f, st = 0.6816f;                 /* 0.75 rad */
    f.mx = {c, st * s, -ct * s};
    f.my = {0.0f, ct, st};
    f.mz = {s, -st * c, ct * c};
    g3::mat4f turn = g3::mat4f::identity();
    const vec3f axes[3] = {f.mx, f.my, f.mz};
    for (int i = 0; i < 3; i++) {
        turn.m[i * 4 + 0] = axes[i].x;
        turn.m[i * 4 + 1] = axes[i].y;
        turn.m[i * 4 + 2] = axes[i].z;
    }

    l->backdropShader = {nullptr, backdropSpan, &f};
    l->backdrop = {{1, 1, 1, 1}, {1, 1, 1, 1}, nullptr, g3::BlendMode::NONE, 0, 0, 0, g3::MaterialFlags::DOUBLE_SIDED};
    l->backdrop.shader = &l->backdropShader;
    l->modelShader = {normalToColor, SHADERS[sc->shader].span, &f};
    l->model = {{0.35f, 0.62f, 0.95f, 1}, {0.35f, 0.62f, 0.95f, 1}, nullptr, g3::BlendMode::NONE, 0, 0, 0, 0};
    l->model.shader = SHADERS[sc->shader].span ? &l->modelShader : nullptr;

    g.setPerspectiveProjection(FOV_Y, aspect, Z_NEAR, Z_FAR);
    g.disableClear();                                       /* the backdrop covers everything */
    g.beginScene();
    g.loadIdentity();
    g.lookAt(EYE, target);
    g.enableEnvironmentLight({0.32f, 0.34f, 0.40f, 1});
    g.enableParallelLight(-f.toLight, {0.85f, 0.82f, 0.75f, 1});

    g.beginLayer(g3::LayerFlags::NO_DEPTH);
    const float dist = 12.0f;
    const vec3f mid = EYE + f.forward * dist;
    const vec3f w = f.right * (f.invX * dist * 1.05f), h = f.up * (f.invY * dist * 1.05f);
    const g3::Vertex corners[4] = {
        {mid - w - h, -f.forward, {0, 0}, g3::VERTEX_WHITE}, {mid + w - h, -f.forward, {0, 0}, g3::VERTEX_WHITE},
        {mid - w + h, -f.forward, {0, 0}, g3::VERTEX_WHITE}, {mid + w + h, -f.forward, {0, 0}, g3::VERTEX_WHITE},
    };
    static const uint16_t strip[4] = {0, 1, 2, 3};
    g3::VertexBuffer vb = {4, corners};
    g.putPrimitive({g3::PrimitiveType::TRIANGLE_STRIP, 0, 4, &vb, strip, &l->backdrop});

    g.beginLayer();
    g.pushState();
    g.transform(turn);
    g.setMaterial(l->model);
    if (sc->model == 0)
        g.putTorus({0, 0, 0}, 0.76f, 0.34f, 44, 22);
    else if (sc->model == 1)
        g.putSphereUV({0, 0, 0}, 1.0f, 40, 20);
    else
        g.putCube({0, 0, 0}, {1.25f, 1.25f, 1.25f});
    g.popState();
    g.endScene();
    g.beginRender();
}

void lab_render(lab_t *l, int ctx, int y, int h, uint16_t *pixels)
{
    const g2::Surface dst = g2::makeSurface(g2::PixelFormat::RGB565, LAB_W, LAB_H, pixels);
    l->gfx.render(ctx, 0, (int16_t)y, LAB_W, (int16_t)h, dst, 0, (int16_t)y);
}

void lab_end(lab_t *l, lab_stats_t *st)
{
    l->gfx.endRender();
    const g3::Stats s = l->gfx.getStats();
    st->triangles = s.triCount;
    st->dropped = s.triDropped + s.spanDropped + s.shadersDropped + s.layersDropped + s.badIndices;
}
