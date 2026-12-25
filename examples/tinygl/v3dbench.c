// The V3D benchmark (apps/v3dbench) in the sketch VM.
// Left/Right: scene, Up/Down: zoom, Enter: reset.  Tab shows the metrics.
// Everything between the marks is the app's source, unchanged; what comes
// before gives it the types and calls it knows from the kernel.  Scenes 5 and 6
// are fragment shaders of the V3D driver: only their inputs are C code, and
// they need the real chip.  Scene 7 is `v3dbench stress`.
#define SCENE 1         // the first scene, 1..7
#define STRESS 3000     // triangles of scene 7

#define BENCH_W tglWidth()
#define BENCH_H tglHeight()
#define PI_F 3.14159265f
#define SCENE_RT_HEAVY 5
#define CZ_ENOMEM 12

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef short i16;
typedef struct { int unused; } cz_gl_ctx_t;
void cz_gl_begin_frame(cz_gl_ctx_t *ctx) { }        // the VM starts the frame

// The app turns and lights the way TinyGL does it, sketches follow OpenGL.
// Its light vector is 1.005 long; here it gets length 1 (0.5 % darker).
void bench_rotate(float angle, float x, float y, float z) { glRotatef(-angle, x, y, z); }
void bench_light(int light, int name, const float *v)
{
    float p[4] = { v[0], v[1], v[2], 0 };
    if (name == GL_POSITION) for (int i = 0; i < 3; i++) p[i] = -p[i];
    glLightfv(light, name, p);
}
#define glRotatef bench_rotate
#define glLightfv bench_light

// The driver's shaders: tglShader() draws them over the whole picture.
enum {
    CZ_V3D_FS_RAYTRACE = 2, CZ_V3D_FS_RAYTRACE_HEAVY = 3, CZ_V3D_PRIM_TRIANGLES = 4,
    CZ_V3D_RTH_MAX_SAMPLES = 8, CZ_V3D_RTH_SPHERE_WORDS = 8, CZ_V3D_RTH_UNIF_COUNT = 249,
    CZ_V3D_RTH_U_CAM_Y = 1, CZ_V3D_RTH_U_CAM_Z = 2, CZ_V3D_RTH_U_FLOOR_Y = 6,
    CZ_V3D_RTH_U_FLOW_VX = 37, CZ_V3D_RTH_U_FLOW_VZ = 38, CZ_V3D_RTH_U_FOG_AIR = 14,
    CZ_V3D_RTH_U_FOG_STEPS = 13, CZ_V3D_RTH_U_FOG_VAR = 34, CZ_V3D_RTH_U_FOG_WATER = 15,
    CZ_V3D_RTH_U_INVS = 11, CZ_V3D_RTH_U_JITTER = 16, CZ_V3D_RTH_U_L_X = 3, CZ_V3D_RTH_U_L_Y = 4,
    CZ_V3D_RTH_U_L_Z = 5, CZ_V3D_RTH_U_NBOUNCE = 10, CZ_V3D_RTH_U_NSAMP = 9, CZ_V3D_RTH_U_NSPH = 8,
    CZ_V3D_RTH_U_SPHERES = 40, CZ_V3D_RTH_U_TIME = 39, CZ_V3D_RTH_U_WATER_Y = 7,
    CZ_V3D_RTH_U_WAVE = 12, CZ_V3D_RTH_U_WIND_X = 32, CZ_V3D_RTH_U_WIND_Z = 33,
    CZ_V3D_RT_UNIF_COUNT = 16, CZ_V3D_RT_U_CAM_Y = 0, CZ_V3D_RT_U_CAM_Z = 1, CZ_V3D_RT_U_L_X = 12,
    CZ_V3D_RT_U_L_Y = 13, CZ_V3D_RT_U_L_Z = 14, CZ_V3D_RT_U_PLANE_Y = 15, CZ_V3D_RT_U_S1_IR = 6,
    CZ_V3D_RT_U_S1_R2 = 5, CZ_V3D_RT_U_S1_X = 2, CZ_V3D_RT_U_S1_Y = 3, CZ_V3D_RT_U_S1_Z = 4,
    CZ_V3D_RT_U_S2_IR = 11, CZ_V3D_RT_U_S2_R2 = 10, CZ_V3D_RT_U_S2_X = 7, CZ_V3D_RT_U_S2_Y = 8,
    CZ_V3D_RT_U_S2_Z = 9,
};
typedef struct { i16 xs, ys; float zs, rhw, r, g, b; } cz_v3d_nv_vertex_t;
typedef struct {
    const cz_v3d_nv_vertex_t *verts;
    u32 count, mode, clear_rgb565, fs_id, num_uniforms;
    int w, h;
    u16 *out_rgb565;
    bool depth_test, cull_back, store_ms;
    const u32 *uniforms;
} cz_v3d_frame_t;
cz_v3d_nv_vertex_t quad[6];
cz_v3d_nv_vertex_t *cz_v3d_vertex_buffer(u32 *cap) { *cap = 6; return quad; }
u32 CZ_RGB(int r, int g, int b)
{
    glClearColor(r / 255.0f, g / 255.0f, b / 255.0f, 1);
    return 0;
}
int cz_v3d_submit_frame(cz_v3d_frame_t *f, void *stats) { return tglShader(f->fs_id, f->uniforms, f->num_uniforms); }

// ---- apps/v3dbench/v3d_bench.c, unchanged ----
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
// ---- end ----

const char *name[7] = { "1:Lit Cube", "2:3x3 Grid", "3:Torus", "4:Stress Torus", "5:QPU Raytrace",
                       "6:Glass+Water+Fog", "7:Triangle Cloud" };
int scene = SCENE - 1, held;
float angle = 25.0f, dist = SCENE == 2 ? 5.2f : 3.9f;
cz_gl_ctx_t gl;

void setup(void)
{
    tglFps(60);
    // TinyGL's rules: glColor lights up, only LIGHT0 has ambient light, equal depth passes
    float dark[4] = { 0, 0, 0, 1 };
    glEnable(GL_COLOR_MATERIAL);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, dark);
    glDepthFunc(GL_LEQUAL);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    float asp = (float)BENCH_H / (float)BENCH_W;
    glFrustum(-0.55f, 0.55f, -0.55f * asp, 0.55f * asp, 0.5f, 24.0f);
}

bool pressed(int key, int bit)
{
    bool was = held & bit, now = tglKey(key);
    held = now ? held | bit : held & ~bit;
    return now && !was;
}

void draw(float t)
{
    int step = pressed(KEY_RIGHT, 1) - pressed(KEY_LEFT, 2);
    if (step) scene = (scene + step + 7) % 7;
    if (step || pressed(KEY_ENTER, 4)) dist = scene == 1 ? 5.2f : 3.9f;
    if (tglKey(KEY_UP) && dist > 2.2f) dist -= 0.05f;
    if (tglKey(KEY_DOWN) && dist < 9.0f) dist += 0.05f;
    bool real = true;
    if (scene == 6) setup_stress_frame(&gl, STRESS, 0.03f, angle);
    else if (scene < 4) setup_scene_frame(&gl, scene, angle, dist);
    else real = submit_rt_scene(scene, NULL, angle, dist) >= 0;
    if (step || tglFrame() == 0) printf("%s%s\n", name[scene], real ? "" : " needs the V3D");
    angle += 2.8f;
    if (angle >= 360.0f) angle -= 360.0f;
}
