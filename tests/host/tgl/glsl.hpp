// GLSL as C++: a second opinion on lib/tgl/shader.c that shares no code with
// it.  glsl_oracle.py puts a shader's text into a struct that has these names.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
namespace glsl {
typedef unsigned int uint;
struct vec2; struct vec3; struct vec4;
template <class T, int A, int B, int C = -1, int D = -1> struct sw {     // v.zy
    float e[4];
    T get() const;
    operator T() const { return get(); }
    void put(const T &t);
    sw &operator=(const T &t) { put(t); return *this; }
    sw &operator=(const sw &o) { put(o.get()); return *this; }
    #define X(OP) template <class U> sw &operator OP##=(const U &u) { put(get() OP u); return *this; }
    X(+) X(-) X(*) X(/)
    #undef X
};
#define S2(a, b, A, B) sw<vec2, A, B> a##b;
#define S3(a, b, c, A, B, C) sw<vec3, A, B, C> a##b##c;
#define S4(a, b, c, d, A, B, C, D) sw<vec4, A, B, C, D> a##b##c##d;
#include "swizzles.inc"
struct vec2 {
    union { struct { float x, y; }; struct { float r, g; }; float e[2]; SW2 };
    vec2() : e{0, 0} {}
    vec2(const vec2 &o) { memcpy(e, o.e, sizeof(e)); }
    explicit vec2(float a) : e{a, a} {}
    vec2(float a, float b) : e{a, b} {}
    explicit vec2(const vec3 &v); explicit vec2(const vec4 &v);
    vec2 &operator=(const vec2 &o) { memmove(e, o.e, sizeof(e)); return *this; }
    float &operator[](int i) { return e[i]; } float operator[](int i) const { return e[i]; }
};
struct vec3 {
    union { struct { float x, y, z; }; struct { float r, g, b; }; float e[3]; SW3 };
    vec3() : e{0, 0, 0} {}
    vec3(const vec3 &o) { memcpy(e, o.e, sizeof(e)); }
    explicit vec3(float a) : e{a, a, a} {}
    vec3(float a, float b, float c) : e{a, b, c} {}
    vec3(const vec2 &v, float c) : e{v.e[0], v.e[1], c} {}
    vec3(float a, const vec2 &v) : e{a, v.e[0], v.e[1]} {}
    explicit vec3(const vec4 &v);
    vec3 &operator=(const vec3 &o) { memmove(e, o.e, sizeof(e)); return *this; }
    float &operator[](int i) { return e[i]; } float operator[](int i) const { return e[i]; }
};
struct vec4 {
    union { struct { float x, y, z, w; }; struct { float r, g, b, a; }; float e[4]; SW4 };
    vec4() : e{0, 0, 0, 0} {}
    vec4(const vec4 &o) { memcpy(e, o.e, sizeof(e)); }
    explicit vec4(float q) : e{q, q, q, q} {}
    vec4(float p, float q, float s, float t) : e{p, q, s, t} {}
    vec4(const vec3 &v, float t) : e{v.e[0], v.e[1], v.e[2], t} {}
    vec4(float t, const vec3 &v) : e{t, v.e[0], v.e[1], v.e[2]} {}
    vec4(const vec2 &v, float s, float t) : e{v.e[0], v.e[1], s, t} {}
    vec4(const vec2 &v, const vec2 &u) : e{v.e[0], v.e[1], u.e[0], u.e[1]} {}
    vec4 &operator=(const vec4 &o) { memmove(e, o.e, sizeof(e)); return *this; }
    float &operator[](int i) { return e[i]; } float operator[](int i) const { return e[i]; }
};
inline vec2::vec2(const vec3 &v) : e{v.e[0], v.e[1]} {}
inline vec2::vec2(const vec4 &v) : e{v.e[0], v.e[1]} {}
inline vec3::vec3(const vec4 &v) : e{v.e[0], v.e[1], v.e[2]} {}
template <class T, int A, int B, int C, int D> T sw<T, A, B, C, D>::get() const
{
    const int at[4] = { A, B, C, D };
    T t;
    for (int i = 0; i < (C < 0 ? 2 : D < 0 ? 3 : 4); i++) t.e[i] = e[at[i]];
    return t;
}
template <class T, int A, int B, int C, int D> void sw<T, A, B, C, D>::put(const T &t)
{
    const int at[4] = { A, B, C, D };
    const T k = t;
    for (int i = 0; i < (C < 0 ? 2 : D < 0 ? 3 : 4); i++) e[at[i]] = k.e[i];
}
#define OP(T, N, O) \
    inline T operator O(const T &a, const T &b) { T r; for (int i = 0; i < N; i++) r.e[i] = a.e[i] O b.e[i]; return r; } \
    inline T operator O(const T &a, float b) { T r; for (int i = 0; i < N; i++) r.e[i] = a.e[i] O b; return r; } \
    inline T operator O(float a, const T &b) { T r; for (int i = 0; i < N; i++) r.e[i] = a O b.e[i]; return r; } \
    inline T &operator O##=(T &a, const T &b) { return a = a O b; } \
    inline T &operator O##=(T &a, float b) { return a = a O b; }
#define F1(T, N, F, E) inline T F(const T &v) { T r; for (int i = 0; i < N; i++) { const float x = v.e[i]; r.e[i] = E; } return r; }
#define F2(T, N, F, E) \
    inline T F(const T &v, const T &w) { T r; for (int i = 0; i < N; i++) { const float x = v.e[i], y = w.e[i]; r.e[i] = E; } return r; } \
    inline T F(const T &v, float y) { T r; for (int i = 0; i < N; i++) { const float x = v.e[i]; r.e[i] = E; } return r; } \
    inline T F(float x, const T &w) { T r; for (int i = 0; i < N; i++) { const float y = w.e[i]; r.e[i] = E; } return r; }
// The approximations of shader.c: with the exact ones every difference would
// have to be judged.  What is undefined in GLSL is also as there.
inline float turns(float x, float at)
{
    const float t = x * 0.15915494f + at, f = t - floorf(t + .5f), z = f * f;
    return f * (((-56.086232f * z + 77.930298f) * z - 41.093727f) * z + 6.2786355f);
}
inline float arc(float y, float x)
{
    const float ax = fabsf(x), ay = fabsf(y), q = fminf(ax, ay) * (1 / fmaxf(fmaxf(ax, ay), 1e-20f)), z = q * q;
    float r = q * (((-0.038985858f * z + 0.14626352f) * z - 0.32117461f) * z + 0.99921379f);
    if (ax - ay < 0) r = 1.57079633f - r;
    if (x < 0) r = 3.14159265f - r;
    return y < 0 ? -r : r;
}
inline float root(float x) { x = fmaxf(x, 1e-20f); return x * (1 / sqrtf(x)); }
inline float arccos(float x)
{
    const float a = fminf(fabsf(x), 1), r = root(1 - a) * (((-0.0187293f * a + 0.0742610f) * a - 0.2121144f) * a + 1.5707288f);
    return x < 0 ? 3.14159265f - r : r;
}
#define ONE(X) X(sin, turns(x, 0)) X(cos, turns(x, .25f)) X(tan, turns(x, 0) / turns(x, .25f)) X(asin, 1.57079633f - arccos(x)) X(acos, arccos(x)) X(exp, expf(x)) X(log, logf(fmaxf(x, 1e-20f))) \
    X(exp2, exp2f(x)) X(log2, log2f(fmaxf(x, 1e-20f))) X(sqrt, root(x)) X(inversesqrt, 1 / sqrtf(fmaxf(x, 1e-20f))) X(abs, fabsf(x)) X(floor, floorf(x)) X(ceil, ceilf(x)) \
    X(fract, x - floorf(x)) X(trunc, truncf(x)) X(round, roundf(x)) X(sign, float((x > 0) - (x < 0))) X(sinh, sinhf(x)) X(cosh, coshf(x)) X(tanh, tanhf(x)) \
    X(radians, x * 0.0174532925f) X(degrees, x * 57.2957795f) X(atan, arc(x, 1))
#define TWO(X) X(min, y < x ? y : x) X(max, x < y ? y : x) X(mod, x - y * floorf(x / y)) X(pow, exp2f(y * log2f(fmaxf(x, 1e-20f)))) X(atan, arc(x, y)) X(step, y < x ? 0.f : 1.f)
#define X(F, E) inline float F(float x) { return E; }
ONE(X)
#undef X
#define X(F, E) inline float F(float x, float y) { return E; }
TWO(X)
#undef X
inline int abs(int x) { return x < 0 ? -x : x; }
inline int min(int x, int y) { return y < x ? y : x; }
inline int max(int x, int y) { return x < y ? y : x; }
inline int clamp(int x, int a, int b) { return min(max(x, a), b); }
inline float clamp(float x, float a, float b) { return min(max(x, a), b); }
inline float mix(float a, float b, float t) { return a * (1 - t) + b * t; }
inline float smoothstep(float a, float b, float x) { const float t = clamp((x - a) / (b - a), 0.f, 1.f); return t * t * (3 - 2 * t); }
inline float dot(float a, float b) { return a * b; }
inline float length(float a) { return fabsf(a); }
#define X1_2(F, E) F1(vec2, 2, F, E)
#define X1_3(F, E) F1(vec3, 3, F, E)
#define X1_4(F, E) F1(vec4, 4, F, E)
#define X2_2(F, E) F2(vec2, 2, F, E)
#define X2_3(F, E) F2(vec3, 3, F, E)
#define X2_4(F, E) F2(vec4, 4, F, E)
#define ALL(T, N) OP(T, N, +) OP(T, N, -) OP(T, N, *) OP(T, N, /) ONE(X1_##N) TWO(X2_##N) \
    inline T operator-(const T &a) { return a * -1.f; } inline T operator+(const T &a) { return a; } \
    inline bool operator==(const T &a, const T &b) { for (int i = 0; i < N; i++) if (a.e[i] != b.e[i]) return false; return true; } \
    inline bool operator!=(const T &a, const T &b) { return !(a == b); } \
    inline T clamp(const T &x, const T &a, const T &b) { return min(max(x, a), b); } \
    inline T clamp(const T &x, float a, float b) { return min(max(x, a), b); } \
    inline T mix(const T &a, const T &b, float t) { return a * (1 - t) + b * t; } \
    inline T mix(const T &a, const T &b, const T &t) { return a * (1.f - t) + b * t; } \
    inline T smoothstep(float a, float b, const T &x) { const T t = clamp((x - a) / (b - a), 0.f, 1.f); return t * t * (3.f - 2.f * t); } \
    inline T smoothstep(const T &a, const T &b, const T &x) { const T t = clamp((x - a) / (b - a), 0.f, 1.f); return t * t * (3.f - 2.f * t); } \
    inline float dot(const T &a, const T &b) { float s = 0; for (int i = 0; i < N; i++) s += a.e[i] * b.e[i]; return s; } \
    inline float length(const T &a) { return sqrtf(dot(a, a)); } \
    inline float distance(const T &a, const T &b) { return length(a - b); } \
    inline T normalize(const T &a) { return a / length(a); } \
    inline T reflect(const T &i, const T &n) { return i - 2 * dot(n, i) * n; } \
    inline T refract(const T &i, const T &n, float e) { const float d = dot(n, i), k = 1 - e * e * (1 - d * d); return k < 0 ? T(0.f) : e * i - (e * d + sqrtf(k)) * n; }
ALL(vec2, 2) ALL(vec3, 3) ALL(vec4, 4)
inline vec3 cross(const vec3 &a, const vec3 &b) { return vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
struct mat2 {
    vec2 c[2];
    mat2() {}
    mat2(float a, float b, float d, float e) { c[0] = vec2(a, b); c[1] = vec2(d, e); }
    mat2(const vec2 &a, const vec2 &b) { c[0] = a; c[1] = b; }
    vec2 &operator[](int i) { return c[i]; }
};
struct mat3 {
    vec3 c[3];
    mat3() {}
    mat3(float a, float b, float d, float e, float f, float g, float h, float i, float j) { c[0] = vec3(a, b, d); c[1] = vec3(e, f, g); c[2] = vec3(h, i, j); }
    mat3(const vec3 &a, const vec3 &b, const vec3 &d) { c[0] = a; c[1] = b; c[2] = d; }
    vec3 &operator[](int i) { return c[i]; }
};
#define MAT(M, T, N) \
    inline T operator*(const M &m, const T &v) { T r; for (int i = 0; i < N; i++) r = r + m.c[i] * v.e[i]; return r; } \
    inline T operator*(const T &v, const M &m) { T r; for (int i = 0; i < N; i++) r.e[i] = dot(v, m.c[i]); return r; } \
    inline M operator*(const M &a, const M &b) { M r; for (int i = 0; i < N; i++) r.c[i] = a * b.c[i]; return r; } \
    inline M operator*(const M &a, float b) { M r; for (int i = 0; i < N; i++) r.c[i] = a.c[i] * b; return r; } \
    inline M operator*(float b, const M &a) { return a * b; } \
    inline M &operator*=(M &a, const M &b) { return a = a * b; } \
    inline T &operator*=(T &v, const M &m) { return v = v * m; } \
    inline M transpose(const M &m) { M r; for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) r.c[i].e[j] = m.c[j].e[i]; return r; }
MAT(mat2, vec2, 2) MAT(mat3, vec3, 3)
template <int A, int B> inline sw<vec2, A, B> &operator*=(sw<vec2, A, B> &s, const mat2 &m) { s.put(s.get() * m); return s; }
struct in_t { vec4 gl_FragCoord, gl_FragColor; vec3 iResolution; vec4 iMouse; float iTime = 0, iTimeDelta = 0; int iFrame = 0; };
#undef X
}
