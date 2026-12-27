/* apps/v3dbench/v3d_bench.c — VideoCore IV V3D + TinyGL Option A 3D Test & Benchmark App.
 *
 * Scenes 1..4 rasterize 3D geometry on the BCM2710A1 VideoCore IV V3D hardware
 * (12 QPUs) through the TinyGL Option A OpenGL 1.x frontend; Scene 5 runs a
 * custom 64-bit QPU hardware raytracing fragment shader (2 animated spheres,
 * hard cast shadows, 1-bounce reflection, checkerboard plane, Phong specular,
 * sky + sun) directly via cz_v3d_submit_frame().  ShapoGFX is used only for
 * the 2D telemetry HUD overlay.
 *
 * An ELF app with the permission CZ_PERM_GPU.  Measurements from the shell: the lines of
 * run.txt in its folder (/sd/apps/data/v3dbench) are run at the start, as the
 * former shell command took them, and answered in result.txt (run.txt goes):
 *     run | scene <1-6> [angle] | heavy [spheres spp bounces fog] | stress <tris> [size/1000] [frames] */
#include <cz/elfapp.h>
#include <cz/gl.h>
#include <cz/v3d.h>
#include <cz/shapo.h>
#include <cz/ui.h>
#include <cz/gfx.h>
#include <cz/vfs.h>
#include <cz/mem.h>
#include <cz/kernel.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define BENCH_W        CZ_LCD_WIDTH
#define BENCH_H        CZ_UI_APP_H
#define BENCH_SCENES   6
#define SCENE_RAYTRACE 4
#define SCENE_RT_HEAVY 5
#define IS_RT(scene)   ((scene) >= SCENE_RAYTRACE)
#define BENCH_FRAMES   30
#define PI_F           3.14159265f

typedef struct {
    const char *name;
    u32  tris;
    u32  fps_x10;
    u32  gpu_us;
    u32  ktris_s;
    u32  mpix_x10;   /* megapixels/sec * 10 (for QPU raytrace scene) */
    bool is_rt;
    bool valid;
} bench_res_t;

static const float k_cube_v[8][3] = {
    { -1, -1, -1 }, {  1, -1, -1 }, {  1,  1, -1 }, { -1,  1, -1 },
    { -1, -1,  1 }, {  1, -1,  1 }, {  1,  1,  1 }, { -1,  1,  1 },
};
static const u8 k_cube_f[6][4] = {
    { 4, 5, 6, 7 }, { 1, 0, 3, 2 }, { 0, 4, 7, 3 },
    { 5, 1, 2, 6 }, { 3, 7, 6, 2 }, { 0, 1, 5, 4 },
};
static const float k_cube_n[6][3] = {
    {  0,  0,  1 }, {  0,  0, -1 }, { -1,  0,  0 },
    {  1,  0,  0 }, {  0,  1,  0 }, {  0, -1,  0 },
};
static const float k_cube_c[6][3] = {
    { 0.95f, 0.25f, 0.30f }, { 0.20f, 0.90f, 0.35f }, { 0.25f, 0.45f, 0.98f },
    { 0.98f, 0.85f, 0.20f }, { 0.92f, 0.25f, 0.90f }, { 0.20f, 0.90f, 0.92f },
};
static const char *const k_scene_name[BENCH_SCENES] = {
    "1:Lit Cube", "2:3x3 Grid", "3:Torus", "4:Stress Torus", "5:QPU Raytrace",
    "6:Glass+Water+Fog"
};

static inline u32 f32_to_u32(float f)
{
    u32 u;
    memcpy(&u, &f, 4);
    return u;
}

/* ---- 3D scene geometry emitters (TinyGL Option A -> V3D HW) --------------- */
static void emit_cube(float scale)
{
    for (int f = 0; f < 6; f++) {
        glNormal3f(k_cube_n[f][0], k_cube_n[f][1], k_cube_n[f][2]);
        glColor3f(k_cube_c[f][0], k_cube_c[f][1], k_cube_c[f][2]);
        const u8 *q = k_cube_f[f];
        glBegin(GL_TRIANGLES);
        glVertex3f(k_cube_v[q[0]][0] * scale, k_cube_v[q[0]][1] * scale, k_cube_v[q[0]][2] * scale);
        glVertex3f(k_cube_v[q[1]][0] * scale, k_cube_v[q[1]][1] * scale, k_cube_v[q[1]][2] * scale);
        glVertex3f(k_cube_v[q[2]][0] * scale, k_cube_v[q[2]][1] * scale, k_cube_v[q[2]][2] * scale);
        glEnd();
        glBegin(GL_TRIANGLES);
        glVertex3f(k_cube_v[q[0]][0] * scale, k_cube_v[q[0]][1] * scale, k_cube_v[q[0]][2] * scale);
        glVertex3f(k_cube_v[q[2]][0] * scale, k_cube_v[q[2]][1] * scale, k_cube_v[q[2]][2] * scale);
        glVertex3f(k_cube_v[q[3]][0] * scale, k_cube_v[q[3]][1] * scale, k_cube_v[q[3]][2] * scale);
        glEnd();
    }
}

static void torus_pt(float u, float v, float R, float r, float p[3], float n[3], float c[3])
{
    const float cu = cosf(u), su = sinf(u);
    const float cv = cosf(v), sv = sinf(v);
    n[0] = cv * cu;
    n[1] = sv;
    n[2] = cv * su;
    p[0] = (R + r * cv) * cu;
    p[1] = r * sv;
    p[2] = (R + r * cv) * su;
    c[0] = 0.55f + 0.45f * cu;
    c[1] = 0.55f + 0.45f * sv;
    c[2] = 0.55f + 0.45f * su;
}

static void emit_torus(int seg_u, int seg_v, float R, float r)
{
    const float du = 2.0f * PI_F / (float)seg_u;
    const float dv = 2.0f * PI_F / (float)seg_v;
    for (int iu = 0; iu < seg_u; iu++) {
        const float u0 = (float)iu * du, u1 = (float)(iu + 1) * du;
        for (int iv = 0; iv < seg_v; iv++) {
            const float v0 = (float)iv * dv, v1 = (float)(iv + 1) * dv;
            float p[4][3], n[4][3], c[4][3];
            torus_pt(u0, v0, R, r, p[0], n[0], c[0]);
            torus_pt(u1, v0, R, r, p[1], n[1], c[1]);
            torus_pt(u1, v1, R, r, p[2], n[2], c[2]);
            torus_pt(u0, v1, R, r, p[3], n[3], c[3]);
            static const int idx[6] = { 0, 2, 1, 0, 3, 2 };    /* counter-clockwise from outside */
            glBegin(GL_TRIANGLES);
            for (int k = 0; k < 6; k++) {
                int j = idx[k];
                glNormal3f(n[j][0], n[j][1], n[j][2]);
                glColor3f(c[j][0], c[j][1], c[j][2]);
                glVertex3f(p[j][0], p[j][1], p[j][2]);
            }
            glEnd();
        }
    }
}

/* ---- Scene 5: Full-screen QPU Hardware Raytracing (12 QPUs) -------------- */
static int submit_raytrace_frame(u16 *out_rgb565, float angle, float dist)
{
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (!vb || cap < 6u)
        return -CZ_ENOMEM;

    const float asp = (float)BENCH_W / (float)BENCH_H;
    const i16 x1 = (i16)(BENCH_W * 16);
    const i16 y1 = (i16)(BENCH_H * 16);

    /* Full-screen quad (2 triangles) carrying (sx, sy) ray coords in r, g varyings. */
    const cz_v3d_nv_vertex_t tl = { 0,  0,  0.5f, 1.0f, -asp,  1.0f, 0.0f };
    const cz_v3d_nv_vertex_t tr = { x1, 0,  0.5f, 1.0f,  asp,  1.0f, 0.0f };
    const cz_v3d_nv_vertex_t br = { x1, y1, 0.5f, 1.0f,  asp, -1.0f, 0.0f };
    const cz_v3d_nv_vertex_t bl = { 0,  y1, 0.5f, 1.0f, -asp, -1.0f, 0.0f };
    vb[0] = tl; vb[1] = tr; vb[2] = br;
    vb[3] = tl; vb[4] = br; vb[5] = bl;

    const float rad = angle * (PI_F / 180.0f);
    const float r1 = 0.78f;
    const float r2 = 0.56f;
    float lx = 0.55f * cosf(rad * 0.35f) + 0.35f;
    float ly = 0.85f;
    float lz = 0.55f * sinf(rad * 0.35f) + 0.35f;
    const float ll = sqrtf(lx * lx + ly * ly + lz * lz);
    lx /= ll; ly /= ll; lz /= ll;

    u32 unif[CZ_V3D_RT_UNIF_COUNT];
    unif[CZ_V3D_RT_U_CAM_Y]   = f32_to_u32(0.65f);
    unif[CZ_V3D_RT_U_CAM_Z]   = f32_to_u32(dist);
    unif[CZ_V3D_RT_U_S1_X]    = f32_to_u32(0.85f * cosf(rad));
    unif[CZ_V3D_RT_U_S1_Y]    = f32_to_u32(0.12f + 0.22f * sinf(rad * 2.0f));
    unif[CZ_V3D_RT_U_S1_Z]    = f32_to_u32(0.65f * sinf(rad) - 0.30f);
    unif[CZ_V3D_RT_U_S1_R2]   = f32_to_u32(r1 * r1);
    unif[CZ_V3D_RT_U_S1_IR]   = f32_to_u32(1.0f / r1);
    unif[CZ_V3D_RT_U_S2_X]    = f32_to_u32(-1.05f * cosf(rad * 0.85f));
    unif[CZ_V3D_RT_U_S2_Y]    = f32_to_u32(-0.15f + 0.18f * cosf(rad * 1.7f));
    unif[CZ_V3D_RT_U_S2_Z]    = f32_to_u32(-0.80f * sinf(rad * 0.85f) - 0.55f);
    unif[CZ_V3D_RT_U_S2_R2]   = f32_to_u32(r2 * r2);
    unif[CZ_V3D_RT_U_S2_IR]   = f32_to_u32(1.0f / r2);
    unif[CZ_V3D_RT_U_L_X]     = f32_to_u32(lx);
    unif[CZ_V3D_RT_U_L_Y]     = f32_to_u32(ly);
    unif[CZ_V3D_RT_U_L_Z]     = f32_to_u32(lz);
    unif[CZ_V3D_RT_U_PLANE_Y] = f32_to_u32(-0.85f);

    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb;
    f.count = 6u;
    f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = BENCH_W;
    f.h = BENCH_H;
    f.out_rgb565 = out_rgb565;
    f.clear_rgb565 = CZ_RGB(10, 14, 24);
    f.depth_test = false;
    f.cull_back = false;
    f.store_ms = true;
    f.fs_id = CZ_V3D_FS_RAYTRACE;
    f.uniforms = unif;
    f.num_uniforms = CZ_V3D_RT_UNIF_COUNT;
    return cz_v3d_submit_frame(&f, NULL);
}

/* ---- Scene 6: heavy raytracer: glass, water, fog (loops on all 12 QPUs) -- */
static int g_rth_spheres = 8, g_rth_spp = 2, g_rth_bounces = 6, g_rth_fog = 8;

static int submit_rt_heavy_frame(u16 *out_rgb565, float angle, float dist)
{
    u32 cap = 0;
    cz_v3d_nv_vertex_t *vb = cz_v3d_vertex_buffer(&cap);
    if (!vb || cap < 6u)
        return -CZ_ENOMEM;
    const float asp = (float)BENCH_W / (float)BENCH_H;
    const i16 x1 = (i16)(BENCH_W * 16);
    const i16 y1 = (i16)(BENCH_H * 16);
    const cz_v3d_nv_vertex_t tl = { 0,  0,  0.5f, 1.0f, -asp,  1.0f, 0.0f };
    const cz_v3d_nv_vertex_t tr = { x1, 0,  0.5f, 1.0f,  asp,  1.0f, 0.0f };
    const cz_v3d_nv_vertex_t br = { x1, y1, 0.5f, 1.0f,  asp, -1.0f, 0.0f };
    const cz_v3d_nv_vertex_t bl = { 0,  y1, 0.5f, 1.0f, -asp, -1.0f, 0.0f };
    vb[0] = tl; vb[1] = tr; vb[2] = br;
    vb[3] = tl; vb[4] = br; vb[5] = bl;

    const int n = g_rth_spheres, ns = g_rth_spp;
    static u32 u[CZ_V3D_RTH_UNIF_COUNT];
    memset(u, 0, sizeof(u));
    const float rad = angle * (PI_F / 180.0f);
    /* the sun circles slowly, low enough for long light shafts */
    float lx = 0.75f * cosf(rad * 0.25f) - 0.2f, ly = 0.50f, lz = 0.55f * sinf(rad * 0.25f) - 0.45f;
    const float ll = sqrtf(lx * lx + ly * ly + lz * lz);
    u[CZ_V3D_RTH_U_CAM_Y] = f32_to_u32(0.55f);
    u[CZ_V3D_RTH_U_CAM_Z] = f32_to_u32(dist - 0.3f);
    u[CZ_V3D_RTH_U_L_X] = f32_to_u32(lx / ll);
    u[CZ_V3D_RTH_U_L_Y] = f32_to_u32(ly / ll);
    u[CZ_V3D_RTH_U_L_Z] = f32_to_u32(lz / ll);
    u[CZ_V3D_RTH_U_FLOOR_Y] = f32_to_u32(-1.30f);
    u[CZ_V3D_RTH_U_WATER_Y] = f32_to_u32(-0.40f);
    u[CZ_V3D_RTH_U_NSPH] = f32_to_u32((float)n);
    u[CZ_V3D_RTH_U_NSAMP] = f32_to_u32((float)ns);
    u[CZ_V3D_RTH_U_NBOUNCE] = f32_to_u32((float)g_rth_bounces);
    u[CZ_V3D_RTH_U_INVS] = f32_to_u32(1.0f / (float)ns);
    u[CZ_V3D_RTH_U_WAVE] = f32_to_u32(rad * 0.6f);
    u[CZ_V3D_RTH_U_FOG_STEPS] = f32_to_u32((float)g_rth_fog);
    u[CZ_V3D_RTH_U_FOG_AIR] = f32_to_u32(0.16f);      /* thick enough for shafts */
    u[CZ_V3D_RTH_U_FOG_WATER] = f32_to_u32(3.20f);    /* a murky river            */
    /* motion: the wind carries the fog banks, the current the ripples */
    u[CZ_V3D_RTH_U_WIND_X] = f32_to_u32(rad * 0.9f);
    u[CZ_V3D_RTH_U_WIND_Z] = f32_to_u32(rad * -0.35f);
    u[CZ_V3D_RTH_U_FOG_VAR] = f32_to_u32(1.25f);
    /* a fast current: the driver draws a wake behind every sphere that
     * breaks the surface */
    u[CZ_V3D_RTH_U_FLOW_VX] = f32_to_u32(1.8f);
    u[CZ_V3D_RTH_U_FLOW_VZ] = f32_to_u32(0.45f);
    u[CZ_V3D_RTH_U_TIME] = f32_to_u32(rad * 0.8f);
    /* sub-pixel offsets of the samples (rotated grid), in ray units */
    static const float jit[8][2] = { { -0.25f, -0.25f }, { 0.25f, 0.25f }, { 0.25f, -0.25f },
                                     { -0.25f, 0.25f }, { 0.0f, 0.375f }, { 0.375f, 0.0f },
                                     { 0.0f, -0.375f }, { -0.375f, 0.0f } };
    const float px = 2.0f / (float)BENCH_H;
    for (int k = 0; k < CZ_V3D_RTH_MAX_SAMPLES; k++) {
        u[CZ_V3D_RTH_U_JITTER + 2 * k] = f32_to_u32(ns > 1 ? jit[k][0] * px : 0.0f);
        u[CZ_V3D_RTH_U_JITTER + 2 * k + 1] = f32_to_u32(ns > 1 ? jit[k][1] * px : 0.0f);
    }
    /* x y z r  R G B m  (m < 1: opaque with that mirror share; m >= 1: glass index) */
    static const float sph[8][8] = {
        { -0.05f,  0.05f, -0.30f, 0.55f,  0.92f, 0.97f, 1.00f, 1.50f },  /* glass, half in water */
        {  1.15f, -0.45f, -0.90f, 0.45f,  0.95f, 0.45f, 0.25f, 0.00f },  /* matte orange   */
        { -1.25f, -0.15f, -1.10f, 0.50f,  0.85f, 0.85f, 0.90f, 0.85f },  /* mirror         */
        {  0.55f, -0.95f,  0.55f, 0.22f,  0.30f, 0.85f, 0.45f, 0.10f },  /* green, under water */
        { -0.75f,  0.55f,  0.45f, 0.24f,  1.00f, 0.80f, 0.85f, 1.45f },  /* pink glass, in the air */
        {  0.10f, -0.95f, -1.90f, 0.40f,  0.35f, 0.45f, 0.95f, 0.20f },  /* blue, deep     */
        {  0.62f, -0.48f, -0.05f, 0.24f,  0.42f, 0.40f, 0.38f, 0.05f },  /* rock in the current */
        { -0.55f, -0.52f,  0.95f, 0.20f,  0.30f, 0.28f, 0.26f, 0.00f },  /* rock in the current */
    };
    for (int k = 0; k < n; k++) {
        u32 *p = &u[CZ_V3D_RTH_U_SPHERES + CZ_V3D_RTH_SPHERE_WORDS * k];
        const float *q = sph[k % 8];
        const float bob = k >= 6 ? 0.0f : 0.06f * sinf(rad * 2.0f + (float)k);
        /* the floating glass drifts with the current and back */
        const float drift = (k == 0) ? 0.55f * sinf(rad * 0.5f) : 0.0f;
        p[0] = f32_to_u32(q[0] + drift);
        p[1] = f32_to_u32(q[1] + bob);
        p[2] = f32_to_u32(q[2] - 0.9f * (float)(k / 8));
        p[3] = f32_to_u32(q[3] * q[3]);
        for (int j = 4; j < 8; j++)
            p[j] = f32_to_u32(q[j]);
    }

    cz_v3d_frame_t f;
    memset(&f, 0, sizeof(f));
    f.verts = vb;
    f.count = 6u;
    f.mode = CZ_V3D_PRIM_TRIANGLES;
    f.w = BENCH_W;
    f.h = BENCH_H;
    f.out_rgb565 = out_rgb565;
    f.clear_rgb565 = CZ_RGB(10, 14, 24);
    f.store_ms = true;
    f.fs_id = CZ_V3D_FS_RAYTRACE_HEAVY;
    f.uniforms = u;
    f.num_uniforms = CZ_V3D_RTH_UNIF_COUNT;
    return cz_v3d_submit_frame(&f, NULL);
}

static int submit_rt_scene(int scene, u16 *out, float angle, float dist)
{
    return scene == SCENE_RT_HEAVY ? submit_rt_heavy_frame(out, angle, dist)
                                   : submit_raytrace_frame(out, angle, dist);
}

static void setup_scene_frame(cz_gl_ctx_t *ctx, int scene, float angle, float dist)
{
    cz_gl_begin_frame(ctx);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -dist);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const float amb[3] = { 0.28f, 0.28f, 0.32f };
    const float dif[3] = { 0.85f, 0.85f, 0.85f };
    const float dir[4] = { -0.4f, -0.7f, -0.6f, 0.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glClearColor(0.04f, 0.06f, 0.11f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (scene == 0) {
        glRotatef(angle, 0.35f, 1.0f, 0.25f);
        emit_cube(1.05f);
    } else if (scene == 1) {
        glRotatef(angle * 0.4f, 0.25f, 1.0f, 0.0f);
        for (int gy = -1; gy <= 1; gy++) {
            for (int gx = -1; gx <= 1; gx++) {
                glPushMatrix();
                glTranslatef((float)gx * 1.45f, (float)gy * 1.15f, 0.0f);
                glRotatef(angle + (float)(gx * 37 + gy * 53), 0.6f, 1.0f, 0.3f);
                emit_cube(0.42f);
                glPopMatrix();
            }
        }
    } else if (scene == 2) {
        glRotatef(angle, 0.55f, 1.0f, 0.2f);
        emit_torus(16, 9, 1.15f, 0.45f);
    } else {
        glRotatef(angle, 0.45f, 1.0f, 0.3f);
        emit_torus(24, 14, 1.20f, 0.44f);
    }
}

/* ---- Stress: a cloud of n small lit triangles (particles) ---------------- */
static u32 stress_rand(u32 *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

static void setup_stress_frame(cz_gl_ctx_t *ctx, u32 n, float size, float angle)
{
    cz_gl_begin_frame(ctx);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -4.2f);
    glRotatef(angle, 0.3f, 1.0f, 0.2f);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const float amb[3] = { 0.35f, 0.35f, 0.40f };
    const float dif[3] = { 0.80f, 0.80f, 0.80f };
    const float dir[4] = { -0.4f, -0.7f, -0.6f, 0.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glClearColor(0.02f, 0.03f, 0.06f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    u32 seed = 12345u;
    const float k = 1.0f / 16777216.0f;
    for (u32 i = 0; i < n; i++) {
        /* a point in a flattened ball, a random small triangle around it */
        float x, y, z;
        do {
            x = (float)stress_rand(&seed) * k * 2.0f - 1.0f;
            y = (float)stress_rand(&seed) * k * 2.0f - 1.0f;
            z = (float)stress_rand(&seed) * k * 2.0f - 1.0f;
        } while (x * x + y * y + z * z > 1.0f);
        x *= 1.9f; y *= 1.0f; z *= 1.9f;
        const float a = (float)stress_rand(&seed) * k * 6.2831853f;
        const float ca = cosf(a) * size, sa = sinf(a) * size;
        glNormal3f(sa, 0.6f, ca);
        glColor3f(0.4f + 0.6f * (float)(i & 7u) / 7.0f, 0.5f + 0.5f * y, 0.9f - 0.4f * (float)((i >> 3) & 3u) / 3.0f);
        glBegin(GL_TRIANGLES);
        glVertex3f(x + ca, y, z + sa);
        glVertex3f(x - sa, y + size, z + ca);
        glVertex3f(x - ca, y - size * 0.5f, z - sa);
        glEnd();
    }
}

static cz_gl_ctx_t *bench_create_ctx(void)
{
    cz_gl_ctx_t *ctx = cz_gl_create(BENCH_W, BENCH_H);
    if (!ctx)
        return NULL;
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    const float asp = (float)BENCH_H / (float)BENCH_W;
    glFrustum(-0.55f, 0.55f, -0.55f * asp, 0.55f * asp, 0.5f, 24.0f);
    glViewport(0, 0, BENCH_W, BENCH_H);
    return ctx;
}

/* ---- Timed benchmark runner (used by both GUI 'B' and `run`) */
static bool run_timed_scene(cz_gl_ctx_t *ctx, u16 *rt_out, int scene, bench_res_t *out)
{
    memset(out, 0, sizeof(*out));
    out->name = k_scene_name[scene];
    out->is_rt = (IS_RT(scene));
    const float dist = (scene == 1) ? 5.2f : 3.9f;
    u64 sum_gpu = 0;
    u32 tris = 0;
    const u64 t0 = cz_time_us();
    for (int i = 0; i < BENCH_FRAMES; i++) {
        const float ang = (float)i * 6.0f;
        int r;
        if (IS_RT(scene)) {
            r = submit_rt_scene(scene, rt_out, ang, dist);
            tris = 2u;
        } else {
            setup_scene_frame(ctx, scene, ang, dist);
            r = cz_gl_end_frame(ctx, NULL);
            tris = cz_gl_triangles_last(ctx);
        }
        if (r < 0)
            return false;
        cz_v3d_stats_t st;
        if (cz_v3d_last_stats(&st))
            sum_gpu += st.us;
    }
    const u64 dt = cz_time_us() - t0;
    const u64 safe_dt = dt > 0u ? dt : 1u;
    out->tris = tris;
    out->gpu_us = (u32)(sum_gpu / BENCH_FRAMES);
    out->fps_x10 = (u32)(((u64)BENCH_FRAMES * 10000000ULL) / safe_dt);
    out->ktris_s = (u32)(((u64)tris * (u64)BENCH_FRAMES * 1000ULL) / safe_dt);
    out->mpix_x10 = (u32)(((u64)BENCH_W * (u64)BENCH_H * (u64)BENCH_FRAMES * 10ULL) / safe_dt);
    out->valid = true;
    return true;
}

/* ---- ShapoGFX 2D HUD overlays -------------------------------------------- */
static void draw_live_hud(const u16 *fb, int scene, u32 tris, u32 gpu_us,
                          u32 fps_x10, bool show_hud)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    const int y0 = CZ_UI_APP_Y;
    cz_shapo_blit(s, 0, y0, fb, BENCH_W, BENCH_H, NULL);
    if (show_hud) {
        const cz_v3d_info_t *inf = cz_v3d_get_info();
        cz_shapo_fill_rect(s, 0, y0, BENCH_W, 15, CZ_BLACK, 175);
        char top[80];
        if (IS_RT(scene)) {
            snprintf(top, sizeof(top), "%s %u.%u fps GPU:%u.%ums RT (%uQPU)",
                     k_scene_name[scene], fps_x10 / 10u, fps_x10 % 10u,
                     gpu_us / 1000u, (gpu_us % 1000u) / 100u,
                     inf ? inf->qpus_total : 0u);
        } else {
            snprintf(top, sizeof(top), "%s  %u.%u fps  GPU:%u.%ums  %utri (%uQPU)",
                     k_scene_name[scene], fps_x10 / 10u, fps_x10 % 10u,
                     gpu_us / 1000u, (gpu_us % 1000u) / 100u, tris,
                     inf ? inf->qpus_total : 0u);
        }
        cz_shapo_text(s, 5, y0 + 2, top, CZ_SHAPO_FONT_SMALL, CZ_RGB(140, 240, 180), NULL);

        cz_shapo_fill_rect(s, 0, y0 + BENCH_H - 14, BENCH_W, 14, CZ_RGB(18, 24, 38), 210);
        cz_shapo_text(s, 6, y0 + BENCH_H - 12,
                      "L/R:scene  U/D:zoom  B:bench  Spc:HUD  Esc:exit",
                      CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    }
    cz_ui_set_title("V3D 3D Bench (HW)");
    cz_gfx_present();
}

static void draw_scorecard(const bench_res_t res[BENCH_SCENES])
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    const int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_rect(s, 0, y0, BENCH_W, BENCH_H, CZ_RGB(12, 16, 28), 255);
    cz_shapo_text(s, 10, y0 + 5, "VideoCore IV V3D + TinyGL Benchmark (30f)",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(120, 220, 255), NULL);
    for (int i = 0; i < BENCH_SCENES; i++) {
        const int ry = y0 + 21 + i * 24;
        cz_shapo_fill_round_rect(s, 8, ry, 304, 21, 5, CZ_RGB(24, 32, 50), 255);
        char line[72];
        if (!res[i].valid) {
            snprintf(line, sizeof(line), "%-14s FAILED", res[i].name);
        } else if (res[i].is_rt) {
            snprintf(line, sizeof(line), "%-14s  RT    %3u.%ufps %u.%ums %u.%uMP/s",
                     res[i].name,
                     res[i].fps_x10 / 10u, res[i].fps_x10 % 10u,
                     res[i].gpu_us / 1000u, (res[i].gpu_us % 1000u) / 100u,
                     res[i].mpix_x10 / 10u, res[i].mpix_x10 % 10u);
        } else {
            snprintf(line, sizeof(line), "%-14s %3utri %3u.%ufps %u.%ums %uKt/s",
                     res[i].name, res[i].tris,
                     res[i].fps_x10 / 10u, res[i].fps_x10 % 10u,
                     res[i].gpu_us / 1000u, (res[i].gpu_us % 1000u) / 100u,
                     res[i].ktris_s);
        }
        cz_shapo_text(s, 14, ry + 5, line, CZ_SHAPO_FONT_SMALL, CZ_WHITE, NULL);
    }
    cz_shapo_fill_rect(s, 0, y0 + BENCH_H - 14, BENCH_W, 14, CZ_RGB(18, 24, 38), 255);
    cz_shapo_text(s, 12, y0 + BENCH_H - 12, "B:rerun   Any key:live view   Esc:exit",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    cz_ui_set_title("V3D Benchmark Results");
    cz_gfx_present();
}

static void show_no_v3d_screen(void)
{
    cz_shapo_t *s = cz_shapo_screen();
    if (!s)
        return;
    const int y0 = CZ_UI_APP_Y;
    cz_shapo_fill_rect(s, 0, y0, BENCH_W, BENCH_H, CZ_RGB(14, 18, 28), 255);
    cz_shapo_text(s, 28, y0 + 54, "No VideoCore IV V3D hardware",
                  CZ_SHAPO_FONT_UI, CZ_RGB(255, 160, 120), NULL);
    cz_shapo_text(s, 28, y0 + 78, "Requires real BCM2710A1 (QEMU has no V3D)",
                  CZ_SHAPO_FONT_SMALL, CZ_GRAY, NULL);
    cz_shapo_text(s, 28, y0 + 138, "Esc: back to Home",
                  CZ_SHAPO_FONT_SMALL, CZ_RGB(220, 230, 245), NULL);
    cz_ui_set_title("V3D 3D Bench");
    cz_gfx_present();
}

typedef struct {
    int   scene;
    float angle;
    float dist;
    bool  show_hud;
    bool  show_score;
    u32   fps_x10;
    u16  *rt_out;
    bench_res_t res[BENCH_SCENES];
} bench_ui_t;

static bool bench_handle_key(cz_gl_ctx_t *ctx, bench_ui_t *ui, u32 k)
{
    if (k == CZ_KEY_ESC) return false;
    if (ui->show_score && k != CZ_KEY_B) { ui->show_score = false; return true; }
    if (k == CZ_KEY_RIGHT) {
        ui->scene = (ui->scene + 1) % BENCH_SCENES;
        ui->dist = (ui->scene == 1) ? 5.2f : 3.9f;
    } else if (k == CZ_KEY_LEFT) {
        ui->scene = (ui->scene + BENCH_SCENES - 1) % BENCH_SCENES;
        ui->dist = (ui->scene == 1) ? 5.2f : 3.9f;
    } else if (k == CZ_KEY_UP) {
        ui->dist = ui->dist > 2.55f ? ui->dist - 0.35f : 2.2f;
    } else if (k == CZ_KEY_DOWN) {
        ui->dist = ui->dist < 8.65f ? ui->dist + 0.35f : 9.0f;
    } else if (k == CZ_KEY_SPACE) {
        ui->show_hud = !ui->show_hud;
    } else if (k == CZ_KEY_B) {
        for (int i = 0; i < BENCH_SCENES; i++)
            run_timed_scene(ctx, ui->rt_out, i, &ui->res[i]);
        ui->show_score = true;
        draw_scorecard(ui->res);
    }
    return true;
}

/* ---- GUI app entry ------------------------------------------------------- */
static bool run_script(void);

static void v3dbench_main(void *arg)
{
    (void)arg;
    if (cz_v3d_init() < 0) {
        run_script();
        show_no_v3d_screen();
        while (!cz_ui_should_quit()) {
            cz_ui_event_t ev;
            int t = cz_ui_get_event(&ev, 100);
            if (t == CZ_UI_EV_QUIT) break;
            if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED && ev.key.code == CZ_KEY_ESC)
                break;
        }
        return;
    }
    if (run_script()) {         /* its last picture stays, for a screenshot */
        cz_ui_event_t ev;
        while (cz_ui_get_event(&ev, -1) != CZ_UI_EV_QUIT)
            if (ev.type == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED)
                break;
        if (cz_ui_should_quit()) return;
    }
    cz_gl_ctx_t *ctx = bench_create_ctx();
    if (!ctx) return;
    u16 *rt_out = cz_dma_alloc((size_t)BENCH_W * BENCH_H * 2u, 64);
    if (!rt_out) {
        cz_gl_destroy(ctx);
        return;
    }

    bench_ui_t ui;
    memset(&ui, 0, sizeof(ui));
    ui.angle = 25.0f;
    ui.dist = 3.9f;
    ui.show_hud = true;
    ui.rt_out = rt_out;

    while (!cz_ui_should_quit()) {
        if (!ui.show_score) {
            const u64 t0 = cz_time_us();
            const u16 *fb;
            u32 tris;
            if (IS_RT(ui.scene)) {
                (void)submit_rt_scene(ui.scene, ui.rt_out, ui.angle, ui.dist);
                fb = ui.rt_out;
                tris = 2u;
            } else {
                setup_scene_frame(ctx, ui.scene, ui.angle, ui.dist);
                (void)cz_gl_end_frame(ctx, NULL);
                fb = cz_gl_output(ctx);
                tris = cz_gl_triangles_last(ctx);
            }
            cz_v3d_stats_t st = {0};
            (void)cz_v3d_last_stats(&st);
            draw_live_hud(fb, ui.scene, tris, (u32)st.us, ui.fps_x10, ui.show_hud);
            const u64 dt = cz_time_us() - t0;
            if (dt > 0u) ui.fps_x10 = (u32)(10000000ULL / dt);
            ui.angle += 2.8f;
            if (ui.angle >= 360.0f) ui.angle -= 360.0f;
        }
        cz_ui_event_t ev;
        const int t = cz_ui_get_event(&ev, ui.show_score ? 100 : 1);
        if (t == CZ_UI_EV_QUIT) break;
        if (t == CZ_UI_EV_KEY && ev.key.action != CZ_KEY_RELEASED) {
            if (!bench_handle_key(ctx, &ui, ev.key.code)) break;
        }
    }
    cz_dma_free(rt_out);
    cz_gl_destroy(ctx);
}

/* ---- run.txt ------------------------------------------------------------- */
static cz_file_t *g_result;

static void __attribute__((format(printf, 1, 2))) say(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    cz_write(g_result, line, (size_t)CZ_MIN(n, (int)sizeof(line) - 1));
}

static int bench_command(int argc, char **argv)
{
    const char *sub = argv[0];
    argc++;                     /* argv[1] is the first argument below, as in a shell command */
    argv--;
    if (strcmp(sub, "run") == 0) {
        if (cz_v3d_init() < 0) {
            say("v3dbench: no V3D hardware\n");
            return 1;
        }
        cz_gl_ctx_t *ctx = bench_create_ctx();
        if (!ctx) return 1;
        u16 *rt_out = cz_dma_alloc((size_t)BENCH_W * BENCH_H * 2u, 64);
        if (!rt_out) {
            cz_gl_destroy(ctx);
            return 1;
        }
        bench_res_t res[BENCH_SCENES];
        for (int i = 0; i < BENCH_SCENES; i++) {
            run_timed_scene(ctx, rt_out, i, &res[i]);
            if (res[i].is_rt) {
                say("  %-15s RT      fps=%3u.%u  gpu=%u.%ums  %u.%u MPix/s\n",
                              res[i].name,
                              res[i].fps_x10 / 10u, res[i].fps_x10 % 10u,
                              res[i].gpu_us / 1000u, (res[i].gpu_us % 1000u) / 100u,
                              res[i].mpix_x10 / 10u, res[i].mpix_x10 % 10u);
            } else {
                say("  %-15s tris=%3u  fps=%3u.%u  gpu=%u.%ums  %u Ktris/s\n",
                              res[i].name, res[i].tris,
                              res[i].fps_x10 / 10u, res[i].fps_x10 % 10u,
                              res[i].gpu_us / 1000u, (res[i].gpu_us % 1000u) / 100u,
                              res[i].ktris_s);
            }
        }
        draw_scorecard(res);
        cz_dma_free(rt_out);
        cz_gl_destroy(ctx);
        return 0;
    }
    if (strcmp(sub, "heavy") == 0) {
        /* parameters of scene 6: spheres, samples per pixel, bounces, fog steps */
        if (argc > 2) g_rth_spheres = atoi(argv[2]);
        if (argc > 3) g_rth_spp = atoi(argv[3]);
        if (argc > 4) g_rth_bounces = atoi(argv[4]);
        if (argc > 5) g_rth_fog = atoi(argv[5]);
        if (g_rth_spheres < 1) g_rth_spheres = 1;
        if (g_rth_spheres > CZ_V3D_RTH_MAX_SPHERES) g_rth_spheres = CZ_V3D_RTH_MAX_SPHERES;
        if (g_rth_spp < 1) g_rth_spp = 1;
        if (g_rth_spp > CZ_V3D_RTH_MAX_SAMPLES) g_rth_spp = CZ_V3D_RTH_MAX_SAMPLES;
        if (g_rth_bounces < 1) g_rth_bounces = 1;
        if (g_rth_bounces > CZ_V3D_RTH_MAX_BOUNCES) g_rth_bounces = CZ_V3D_RTH_MAX_BOUNCES;
        if (g_rth_fog < 1) g_rth_fog = 1;
        if (g_rth_fog > 64) g_rth_fog = 64;
        say("heavy RT: %d spheres, %d samples/pixel, %d bounces, %d fog steps\n",
                      g_rth_spheres, g_rth_spp, g_rth_bounces, g_rth_fog);
        return 0;
    }
    if (strcmp(sub, "scene") == 0 && argc > 2) {
        /* one frame of scene N (1..6) on the screen, as the live view draws it */
        const int scene = atoi(argv[2]) - 1;
        const float ang = argc > 3 ? (float)atoi(argv[3]) : 25.0f;
        if (scene < 0 || scene >= BENCH_SCENES)
            return 2;
        if (cz_v3d_init() < 0) {
            say("v3dbench: no V3D hardware\n");
            return 1;
        }
        cz_gl_ctx_t *ctx = bench_create_ctx();
        if (!ctx) return 1;
        u16 *rt_out = cz_dma_alloc((size_t)BENCH_W * BENCH_H * 2u, 64);
        if (!rt_out) {
            cz_gl_destroy(ctx);
            return 1;
        }
        const float dist = (scene == 1) ? 5.2f : 3.9f;
        const u16 *fb = rt_out;
        u32 tris = 2u;
        int r;
        if (IS_RT(scene)) {
            r = submit_rt_scene(scene, rt_out, ang, dist);
        } else {
            setup_scene_frame(ctx, scene, ang, dist);
            r = cz_gl_end_frame(ctx, NULL);
            fb = cz_gl_output(ctx);
            tris = cz_gl_triangles_last(ctx);
        }
        cz_v3d_stats_t st = {0};
        (void)cz_v3d_last_stats(&st);
        if (r >= 0)                   /* cz_gl_end_frame: triangles drawn */
            draw_live_hud(fb, scene, tris, (u32)st.us, 0u, true);
        const u32 px = r >= 0 ? cz_v3d_count_pixels(fb, BENCH_W, BENCH_H,
                                                     IS_RT(scene) ? CZ_RGB(10, 14, 24) : 0u) : 0u;
        say("v3dbench scene %d: %s tris=%u px=%u us=%llu bin=%u render=%u\n", scene + 1,
                      r >= 0 ? "ok" : "FAILED", tris, px, (unsigned long long)st.us,
                      st.bin_us, st.render_us);
        cz_dma_free(rt_out);
        cz_gl_destroy(ctx);
        return r >= 0 ? 0 : 1;
    }
    if (strcmp(sub, "stress") == 0 && argc > 2) {
        /* n particles (lit triangles) of a given size; where the frame's time goes */
        const u32 n = (u32)atoi(argv[2]);
        const float size = argc > 3 ? (float)atoi(argv[3]) / 1000.0f : 0.03f;
        const int frames = argc > 4 ? atoi(argv[4]) : 5;
        if (n == 0u || frames < 1 || cz_v3d_init() < 0)
            return 2;
        cz_gl_ctx_t *ctx = bench_create_ctx();
        if (!ctx) return 1;
        u64 cpu = 0, sub_t = 0, bin = 0, ren = 0, wall0 = cz_time_us();
        u32 tris = 0, err = 0;
        int r = 0;
        for (int i = 0; i < frames && r >= 0; i++) {
            const u64 t0 = cz_time_us();
            setup_stress_frame(ctx, n, size, (float)i * 6.0f);
            const u64 t1 = cz_time_us();
            r = cz_gl_end_frame(ctx, NULL);
            const u64 t2 = cz_time_us();
            cz_v3d_stats_t st = {0};
            (void)cz_v3d_last_stats(&st);
            cpu += t1 - t0;
            sub_t += t2 - t1;
            bin += st.bin_us;
            ren += st.render_us;
            tris = cz_gl_triangles_last(ctx);
            err |= st.errstat;
        }
        const u64 wall = cz_time_us() - wall0;
        const u32 fr = (u32)frames;
        /* what the frontend costs alone: 3n vertices, nothing else */
        cz_gl_begin_frame(ctx);
        const u64 tv = cz_time_us();
        glBegin(GL_TRIANGLES);
        for (u32 i = 0; i < 3u * n; i++)
            glVertex3f((float)(i & 63u) * 0.01f, (float)(i >> 6 & 63u) * 0.01f, -0.5f);
        glEnd();
        const u64 vtx_ns = (cz_time_us() - tv) * 1000u / (3u * n);
        cz_gl_begin_frame(ctx);
        const u32 px = r >= 0 ? cz_v3d_count_pixels(cz_gl_output(ctx), BENCH_W, BENCH_H,
                                                     cz_gl_output(ctx)[0]) : 0u;
        if (r >= 0)
            draw_live_hud(cz_gl_output(ctx), 3, tris, (u32)(sub_t / fr), (u32)(fr * 10000000ull / (wall ? wall : 1)), true);
        say("v3dbench stress %u: %s drawn=%u px=%u  cpu=%llu submit=%llu (bin=%llu render=%llu) us/frame  %llu Ktris/s glVertex=%llu ns errstat=0x%x\n",
                      n, r >= 0 ? "ok" : "FAILED", tris, px,
                      (unsigned long long)(cpu / fr), (unsigned long long)(sub_t / fr),
                      (unsigned long long)(bin / fr), (unsigned long long)(ren / fr),
                      (unsigned long long)((u64)tris * fr * 1000ull / (wall ? wall : 1)),
                      (unsigned long long)vtx_ns, (unsigned)err);
        cz_gl_destroy(ctx);
        return r >= 0 ? 0 : 1;
    }
    say("unknown: %s\n", sub);
    return 2;
}

static bool run_script(void)
{
    char *txt = NULL;
    size_t len;
    if (cz_read_file("run.txt", &txt, &len) < 0)
        return false;
    cz_unlink("run.txt");
    if (cz_open("result.txt", CZ_O_RDWR | CZ_O_CREAT | CZ_O_TRUNC, &g_result) < 0) {
        cz_free(txt);
        return false;
    }
    int failed = 0;
    char *lines, *words;
    for (char *l = strtok_r(txt, "\r\n", &lines); l; l = strtok_r(NULL, "\r\n", &lines)) {
        char *argv[8];
        int argc = 0;
        for (char *w = strtok_r(l, " ", &words); w && argc < 8; w = strtok_r(NULL, " ", &words))
            argv[argc++] = w;
        if (argc && bench_command(argc, argv) != 0)
            failed++;
    }
    say("done, %d failed\n", failed);
    cz_close(g_result);
    cz_free(txt);
    return true;
}

CZ_ELF_APP("v3dbench", .title = "V3D 3D Bench", .main = v3dbench_main, .glyph = '3',
           .color = CZ_RGB(120, 90, 255), .order = 35, .perms = CZ_PERM_GPU);
