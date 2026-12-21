/* tests/host/v3d/rt_heavy_test.h — the heavy raytracer (CZ_V3D_FS_RAYTRACE_HEAVY)
 * run on qpu_sim.h and compared pixel by pixel with a C model of the same
 * algorithm.  Included by test_v3d.c (uses its CHECK).  Writes the QPU image
 * to build/v3d-host/host/rt_heavy.ppm. */
#include "qpu_sim.h"
#include "v3d_rt_heavy_shader.h"

#define RTH_W 96
#define RTH_H 52

typedef struct { float x, y, z; } rth_v3;
static rth_v3 rth_v(float x, float y, float z) { rth_v3 r = { x, y, z }; return r; }
static float rth_dot(rth_v3 a, rth_v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static rth_v3 rth_sub(rth_v3 a, rth_v3 b) { return rth_v(a.x - b.x, a.y - b.y, a.z - b.z); }

static float rth_f(const u32 *u, int k) { float f; memcpy(&f, &u[k], 4); return f; }
static u32 rth_u(float f) { u32 u; memcpy(&u, &f, 4); return u; }

/* The scene the bench draws, scaled for the test image: glass, a mirror and
 * matte spheres, half of them in the water. */
static void rth_scene(u32 *u, int n, int s, int b, int steps, float angle)
{
    memset(u, 0, CZ_V3D_RTH_UNIF_COUNT * sizeof(u32));
    u[CZ_V3D_RTH_U_CAM_Y] = rth_u(0.55f);
    u[CZ_V3D_RTH_U_CAM_Z] = rth_u(3.6f);
    const float lx = 0.45f, ly = 0.80f, lz = -0.40f;
    const float ll = sqrtf(lx * lx + ly * ly + lz * lz);
    u[CZ_V3D_RTH_U_L_X] = rth_u(lx / ll);
    u[CZ_V3D_RTH_U_L_Y] = rth_u(ly / ll);
    u[CZ_V3D_RTH_U_L_Z] = rth_u(lz / ll);
    u[CZ_V3D_RTH_U_FLOOR_Y] = rth_u(-0.95f);
    u[CZ_V3D_RTH_U_WATER_Y] = rth_u(-0.40f);
    u[CZ_V3D_RTH_U_NSPH] = rth_u((float)n);
    u[CZ_V3D_RTH_U_NSAMP] = rth_u((float)s);
    u[CZ_V3D_RTH_U_NBOUNCE] = rth_u((float)b);
    u[CZ_V3D_RTH_U_INVS] = rth_u(1.0f / (float)s);
    u[CZ_V3D_RTH_U_WAVE] = rth_u(angle * 0.37f);
    u[CZ_V3D_RTH_U_FOG_STEPS] = rth_u((float)steps);
    u[CZ_V3D_RTH_U_FOG_AIR] = rth_u(0.05f);
    u[CZ_V3D_RTH_U_FOG_WATER] = rth_u(0.45f);
    u[CZ_V3D_RTH_U_WIND_X] = rth_u(angle * 0.8f);
    u[CZ_V3D_RTH_U_WIND_Z] = rth_u(angle * -0.3f);
    u[CZ_V3D_RTH_U_FOG_VAR] = rth_u(1.2f);
    u[CZ_V3D_RTH_U_FLOW_VX] = rth_u(1.8f);
    u[CZ_V3D_RTH_U_FLOW_VZ] = rth_u(0.45f);
    u[CZ_V3D_RTH_U_TIME] = rth_u(angle * 0.9f);
    static const float jit[8][2] = { { -0.25f, -0.25f }, { 0.25f, 0.25f }, { 0.25f, -0.25f },
                                     { -0.25f, 0.25f }, { 0.0f, 0.375f }, { 0.375f, 0.0f },
                                     { 0.0f, -0.375f }, { -0.375f, 0.0f } };
    const float px = 2.0f / (float)RTH_H;
    for (int k = 0; k < 8; k++) {
        u[CZ_V3D_RTH_U_JITTER + 2 * k] = rth_u(s > 1 ? jit[k][0] * px : 0.0f);
        u[CZ_V3D_RTH_U_JITTER + 2 * k + 1] = rth_u(s > 1 ? jit[k][1] * px : 0.0f);
    }
    /* x y z r  R G B m */
    static const float sph[8][8] = {
        { -0.05f,  0.05f, -0.30f, 0.55f,  0.92f, 0.97f, 1.00f, 1.50f },  /* glass, half in water */
        {  1.15f, -0.45f, -0.90f, 0.45f,  0.95f, 0.45f, 0.25f, 0.00f },  /* matte orange  */
        { -1.25f, -0.15f, -1.10f, 0.50f,  0.85f, 0.85f, 0.90f, 0.85f },  /* mirror        */
        {  0.55f, -0.70f,  0.55f, 0.22f,  0.30f, 0.85f, 0.45f, 0.10f },  /* green, under water */
        { -0.75f,  0.55f,  0.45f, 0.24f,  1.00f, 0.80f, 0.85f, 1.45f },  /* pink glass in the air */
        {  0.10f, -0.80f, -1.90f, 0.40f,  0.35f, 0.45f, 0.95f, 0.20f },  /* blue, deep    */
        {  0.62f, -0.48f, -0.05f, 0.24f,  0.42f, 0.40f, 0.38f, 0.05f },  /* rock in the current */
        { -0.55f, -0.52f,  0.95f, 0.20f,  0.30f, 0.28f, 0.26f, 0.00f },  /* rock in the current */
    };
    for (int k = 0; k < n; k++) {
        u32 *p = &u[CZ_V3D_RTH_U_SPHERES + CZ_V3D_RTH_SPHERE_WORDS * k];
        const float *q = sph[k % 8];
        const float bob = 0.06f * sinf(angle + (float)k);
        p[0] = rth_u(q[0]);
        p[1] = rth_u(q[1] + bob);
        p[2] = rth_u(q[2] - 0.9f * (float)(k / 8));
        p[3] = rth_u(q[3] * q[3]);
        for (int j = 4; j < 8; j++) p[j] = rth_u(q[j]);
    }
}

/* ---- the C model: the same steps, in the same order, as the QPU program ---- */
static void rth_sky(const u32 *u, rth_v3 d, float out[3])
{
    const rth_v3 L = rth_v(rth_f(u, 3), rth_f(u, 4), rth_f(u, 5));
    float sun = fmaxf(rth_dot(d, L), 0.0f);
    for (int q = 0; q < 5; q++) sun *= sun;
    const float ty = fminf(fmaxf(d.y * 1.5f + 0.25f, 0.0f), 1.0f);
    for (int c = 0; c < 3; c++)
        out[c] = (rth_sky_slope[c] * ty + rth_sky_base[c]) + rth_sun_col[c] * sun;
}

/* light in the sun's frame, as qx_light_ls: the table from v3d_rth_derive */
static float rth_light_ls(const u32 *u, float pu, float pv, float pl)
{
    float shad = 1.0f;
    const float q = pu * pu + pv * pv;
    const u32 n = (u32)rth_f(u, CZ_V3D_RTH_U_NSPH);
    const u32 *t = &u[CZ_V3D_RTH_U_SHADOW];
    for (u32 k = 0; k < n; k++) {
        float x = pu * rth_f(t, rth_shadow_word(n, k, 0)), y = pv * rth_f(t, rth_shadow_word(n, k, 1));
        x = x + rth_f(t, rth_shadow_word(n, k, 2));
        y = y + q;
        x = x + y;
        y = pl - rth_f(t, rth_shadow_word(n, k, 3));
        if (fmaxf(x, y) < 0.0f) shad = shad * rth_f(t, rth_shadow_word(n, k, 4));
    }
    return shad;
}

static float rth_ripple_frac(float x)
{
    x = x - (float)(int)x;
    x = x * 2.0f - 1.0f;
    return x * (1.0f - x * x);
}

static float rth_ripple(float x) { return rth_ripple_frac(x + 4096.0f); }

static u32 rth_nwake;              /* wakes v3d_rth_derive found */

static u32 rth_model(const u32 *u, float sx, float sy)
{
    const u32 nwake = rth_nwake;
    float foam;
    const float eps = RTH_EPS;
    const rth_v3 L = rth_v(rth_f(u, 3), rth_f(u, 4), rth_f(u, 5));
    const float floor_y = rth_f(u, 6), water_y = rth_f(u, 7);
    const int n = (int)rth_f(u, 8), ns = (int)rth_f(u, 9), nb = (int)rth_f(u, 10);
    const float wave = rth_f(u, 12), nstep = rth_f(u, 13);
    float acc[3] = { 0, 0, 0 };
    rth_v3 hc = rth_v(0, 0, 0);
    float hm[4] = { 0, 0, 0, 0 };
    for (int s = 0; s < ns; s++) {
        rth_v3 rd = rth_v(sx + rth_f(u, 16 + 2 * s), (sy + rth_f(u, 17 + 2 * s)) + -0.18f, -1.65f);
        const float il = 1.0f / sqrtf(rth_dot(rd, rd));
        rd = rth_v(rd.x * il, rd.y * il, rd.z * il);
        rth_v3 ro = rth_v(0.0f, rth_f(u, 1), rth_f(u, 2));
        float thr[3] = { 1, 1, 1 }, col[3] = { 0, 0, 0 };
        for (int b = 0; b < nb && (thr[0] != 0.0f || thr[1] != 0.0f || thr[2] != 0.0f); b++) {
            float best = 1000.0f, hit = 0.0f;
            float t = (floor_y - ro.y) * (1.0f / fminf(rd.y, -1e-4f));
            if (!(rd.y - (-1e-4f) < 0.0f)) t = 1000.0f;
            if (t - eps < 0.0f) t = 1000.0f;
            if (t - best < 0.0f) { best = t; hit = RTH_HIT_FLOOR; }
            float y = rd.y;
            const int par = fmaxf(y, 0.0f - y) - 1e-4f < 0.0f;
            if (par) y = 1e-4f;
            t = (water_y - ro.y) * (1.0f / y);
            if (par) t = 1000.0f;
            if (t - eps < 0.0f) t = 1000.0f;
            if (t - best < 0.0f) { best = t; hit = RTH_HIT_WATER; }
            for (int k = 0; k < n; k++) {
                const u32 *p = &u[CZ_V3D_RTH_U_SPHERES + 8 * k];
                const rth_v3 c = rth_v(rth_f(p, 0), rth_f(p, 1), rth_f(p, 2));
                const rth_v3 oc = rth_sub(ro, c);
                const float bb = rth_dot(oc, rd);
                const float cc = rth_dot(oc, oc) - rth_f(p, 3);
                const float disc = bb * bb - cc;
                const float d1 = fmaxf(disc, 1e-6f);
                const float sq = d1 * (1.0f / sqrtf(d1));
                const float far = -bb + sq;
                float tt = -bb - sq;
                if (tt - eps < 0.0f) tt = far;
                if (disc - 0.0f < 0.0f) tt = 1000.0f;
                if (tt - eps < 0.0f) tt = 1000.0f;
                if (tt - best < 0.0f) {
                    best = tt;
                    hit = RTH_HIT_SPHERE;
                    hc = c;
                    for (int q = 0; q < 4; q++) hm[q] = rth_f(p, 4 + q);
                }
            }
            /* fog */
            const float seg = fminf(best, RTH_FOG_MAX);
            const float dt = seg * (1.0f / nstep);
            const int under = ro.y - water_y < 0.0f;
            const float sigma = under ? rth_f(u, 15) : rth_f(u, 14);
            const float sdt = sigma * dt;
            const rth_v3 step = rth_v(rd.x * dt, rd.y * dt, rd.z * dt);
            const rth_v3 p0 = rth_v(ro.x + step.x * 0.5f, ro.y + step.y * 0.5f, ro.z + step.z * 0.5f);
            float pha = (p0.x - rth_f(u, CZ_V3D_RTH_U_WIND_X)) * 0.9f + 4096.0f;
            const float da = step.x * 0.9f;
            float phb = ((p0.z - rth_f(u, CZ_V3D_RTH_U_WIND_Z)) * 0.7f + p0.y * 0.6f) + 4096.0f;
            const float db = step.z * 0.7f + step.y * 0.6f;
            const float var = rth_f(u, CZ_V3D_RTH_U_FOG_VAR);
            const u32 *B = &u[CZ_V3D_RTH_U_BASIS];
            const rth_v3 U = rth_v(rth_f(B, 0), rth_f(B, 1), rth_f(B, 2));
            const rth_v3 V = rth_v(rth_f(B, 3), rth_f(B, 4), rth_f(B, 5));
            const float su = rth_dot(rd, U) * dt, sv = rth_dot(rd, V) * dt;
            float pu = rth_dot(ro, U) + su * 0.5f, pv = rth_dot(ro, V) + sv * 0.5f;
            const float sl = rth_dot(rd, L) * dt;
            float pl = rth_dot(ro, L) + sl * 0.5f;
            float T = 1.0f, ins = 0.0f;
            for (int i = 0; i < (int)nstep; i++) {
                const float vis = rth_light_ls(u, pu, pv, pl);
                const float dens = fmaxf((rth_ripple_frac(pha) + rth_ripple_frac(phb)) * var + 1.0f, 0.05f);
                ins = ins + (T * vis) * dens;
                T = T * exp2f(0.0f - sdt * dens);
                pha = pha + da;
                phb = phb + db;
                pu = pu + su;
                pv = pv + sv;
                pl = pl + sl;
            }
            float ph = fmaxf(rth_dot(rd, L), 0.0f);
            for (int q = 0; q < 3; q++) ph *= ph;
            ph = ph * 1.6f + 0.55f;
            float amount = ph * ins * sigma;
            const float seg2 = fminf(best, RTH_FOG_MAX);
            amount = amount * (seg2 * (1.0f / nstep));
            for (int c = 0; c < 3; c++)
                col[c] = col[c] + (under ? rth_fog_water[c] : rth_fog_air[c]) * amount * thr[c];
            for (int c = 0; c < 3; c++) {
                const float x = exp2f(0.0f - sigma * seg2 * rth_absorb[c]);
                thr[c] = thr[c] * (under ? x : T);
            }
            /* a miss */
            float sky[3];
            rth_sky(u, rd, sky);
            if (hit == 0.0f) {
                for (int c = 0; c < 3; c++) {
                    col[c] = col[c] + sky[c] * thr[c];
                    thr[c] = 0.0f;
                }
            }
            /* hit point, normal, material */
            const rth_v3 P = rth_v(ro.x + best * rd.x, ro.y + best * rd.y, ro.z + best * rd.z);
            rth_v3 N = rth_sub(P, hc);
            const float nl = 1.0f / sqrtf(fmaxf(rth_dot(N, N), 1e-8f));
            N = rth_v(N.x * nl, N.y * nl, N.z * nl);
            if (hit == RTH_HIT_FLOOR) {
                const int chk = (((int)(P.x * 2.0f + 4096.0f)) ^ ((int)(P.z * 2.0f + 4096.0f))) & 1;
                for (int c = 0; c < 3; c++) hm[c] = (rth_chk1[c] - rth_chk0[c]) * (float)chk + rth_chk0[c];
                hm[3] = 0.0f;
                N = rth_v(0, 1, 0);
            }
            if (hit == RTH_HIT_WATER) {
                const u32 *F = &u[CZ_V3D_RTH_U_FLOWHDR];
                const float fx = rth_f(F, 0), fz = rth_f(F, 1);
                const float ux = P.x - rth_f(F, 2), uz = P.z - rth_f(F, 3), off = rth_f(F, 4);
                const float along = ux * fx + uz * fz, across = uz * fx - ux * fz;
                float s1 = rth_ripple(along * 1.7f + wave) * -RTH_WAVE_AMP;
                float s2 = rth_ripple((across * 5.0f + along * 0.25f) - wave * 0.5f) * -RTH_WAVE_AMP2;
                {
                    static const float ka[2] = { 4.1f, 3.3f }, kc[2] = { 2.3f, -3.9f }, kw[2] = { 2.6f, 1.9f };
                    static const float da[2] = { 0.87f, 0.65f }, dc[2] = { 0.49f, -0.76f };
                    for (int k = 0; k < 2; k++) {
                        const float s = rth_ripple((along * ka[k] + across * kc[k]) + wave * kw[k]) *
                                        (k ? -RTH_CHOP_AMP2 : -RTH_CHOP_AMP);
                        s1 = s1 + s * da[k];
                        s2 = s2 + s * dc[k];
                    }
                }
                float nx = s1 * fx - s2 * fz;
                float nz = s1 * fz + s2 * fx;
                foam = 0.0f;
                for (u32 k = 0; k < nwake; k++) {
                    const u32 *W = &u[CZ_V3D_RTH_U_WAKE + 6 * k];
                    const float dx = P.x - rth_f(W, 0), dz = P.z - rth_f(W, 1), ir = rth_f(W, 2);
                    const float ad = dx * fx + dz * fz;
                    float bd = dz * fx - dx * fz;
                    float g = fminf(fmaxf(ad * ir + 1.0f, 0.0f), 1.0f);
                    g = g * fmaxf(1.0f - (bd * bd) * rth_f(W, 3), 0.0f);
                    g = g * fminf(fmaxf(1.0f - ad * rth_f(W, 4), 0.0f), 1.0f);
                    const float ph = ((ad - off) * ir) * 0.8f;
                    bd = bd * ir;
                    const float t1 = rth_ripple(bd * 0.7f + ph);
                    foam = fmaxf(foam, ((t1 + 0.4f) * g) * 2.0f);
                    const float sa = (t1 * g) * RTH_WAKE_AMP;
                    const float t2 = rth_ripple((ph * 1.37f - bd * 1.2f) + 0.5f);
                    const float sc = (t2 * g) * RTH_WAKE_AMP;
                    nx = nx + sa * fx;
                    nx = nx - sc * fz;
                    nz = nz + sa * fz;
                    nz = nz + sc * fx;
                }
                foam = fminf(foam, 0.85f);
                const float w = 1.0f / sqrtf((nx * nx + nz * nz) + 1.0f);
                N = rth_v(nx * w, w, nz * w);
                for (int c = 0; c < 3; c++) hm[c] = rth_water_tint[c];
                hm[3] = RTH_WATER_IOR;
                for (int c = 0; c < 3; c++) {
                    const float f = thr[c] * foam;
                    col[c] = col[c] + rth_foam[c] * f;
                    thr[c] = thr[c] - f;
                }
            }
            float cosi = 0.0f - rth_dot(rd, N);
            const int leaving = cosi < 0.0f;
            if (leaving) {
                N = rth_v(0.0f - N.x, 0.0f - N.y, 0.0f - N.z);
                cosi = 0.0f - cosi;
            }
            const float c2 = cosi * 2.0f;
            const rth_v3 rr = rth_v(rd.x + N.x * c2, rd.y + N.y * c2, rd.z + N.z * c2);
            /* opaque */
            ro = rth_v(P.x + N.x * eps, P.y + N.y * eps, P.z + N.z * eps);
            const u32 *B2 = &u[CZ_V3D_RTH_U_BASIS + 6];
            const float shad = rth_light_ls(u, rth_dot(ro, rth_v(rth_f(B2, 0), rth_f(B2, 1), rth_f(B2, 2))),
                                            rth_dot(ro, rth_v(rth_f(B2, 3), rth_f(B2, 4), rth_f(B2, 5))),
                                            rth_dot(ro, L));
            const float light = fmaxf(rth_dot(N, L), 0.0f) * shad * 0.85f + 0.15f;
            float sp = fmaxf(rth_dot(rr, L), 0.0f);
            for (int q = 0; q < 4; q++) sp *= sp;
            sp = sp * shad * 0.5f;
            const float wgt = 1.0f - hm[3];
            const int opaque = hm[3] - 1.0f < 0.0f;
            if (opaque) {
                for (int c = 0; c < 3; c++) {
                    col[c] = col[c] + ((hm[c] * light + sp) * wgt) * thr[c];
                    thr[c] = thr[c] * hm[3];
                }
            }
            /* glass and water */
            float env[3];
            rth_sky(u, rr, env);
            const float ior = fmaxf(hm[3], 1.0f);
            const float eta = leaving ? ior : 1.0f / ior;
            const float k = 1.0f - (1.0f - cosi * cosi) * (eta * eta);
            const float om = 1.0f - cosi;
            float F = om * om;
            F = F * F * om;
            F = F * 0.96f + 0.04f;
            const float k1 = fmaxf(k, 1e-8f);
            const float coef = eta * cosi - k1 * (1.0f / sqrtf(k1));
            const rth_v3 td = rth_v(rd.x * eta + N.x * coef, rd.y * eta + N.y * coef, rd.z * eta + N.z * coef);
            const float m = opaque ? -1.0f : k;
            if (!(m - 0.0f < 0.0f)) {
                for (int c = 0; c < 3; c++) {
                    col[c] = col[c] + (env[c] * F) * thr[c];
                    thr[c] = thr[c] * ((1.0f - F) * hm[c]);
                }
                rd = td;
                ro = rth_v(P.x - N.x * eps, P.y - N.y * eps, P.z - N.z * eps);
            } else {
                rd = rr;
            }
            if ((thr[0] + thr[1]) + thr[2] - 0.02f < 0.0f)
                thr[0] = thr[1] = thr[2] = 0.0f;
        }
        for (int c = 0; c < 3; c++) acc[c] = acc[c] + col[c];
    }
    const float inv = rth_f(u, 11);
    u32 out = 0xff000000u;
    for (int q = 0; q < 3; q++) {
        const float f = fminf(fmaxf(acc[q] * inv, 0.0f), 1.0f);
        out |= (u32)lrintf(f * 255.0f) << (8 * q);
    }
    return out;
}

static int rth_close(u32 a, u32 b, int tol)
{
    for (int q = 0; q < 3; q++) {
        const int x = (int)((a >> (8 * q)) & 0xffu), y = (int)((b >> (8 * q)) & 0xffu);
        if (x - y > tol || y - x > tol) return 0;
    }
    return 1;
}

static void test_rt_heavy_sim(void)
{
    static u64 code[V3D_FS_RTH_MAX_WORDS + 64];
    static u64 raw[V3D_FS_RTH_MAX_WORDS + 64];

    static const struct { int n, s, b, f; } cfg[] = { { 1, 1, 1, 1 }, { 3, 1, 3, 4 }, { 8, 2, 6, 8 } };
    static u32 img[RTH_W * RTH_H];
    for (unsigned c = 0; c < sizeof(cfg) / sizeof(cfg[0]); c++) {
        u32 unif[CZ_V3D_RTH_UNIF_COUNT];
        rth_scene(unif, cfg[c].n, cfg[c].s, cfg[c].b, cfg[c].f, 0.6f);
        const u32 bus = 0xC0100000u;
        unif[CZ_V3D_RTH_U_SELF] = bus;
        rth_nwake = v3d_rth_derive(unif);
        const u32 words = v3d_fs_rt_heavy_build(code, (u32)cfg[c].n, rth_nwake);
        CHECK(words > 100u && words <= V3D_FS_RTH_MAX_WORDS, "heavy raytracer is %u words (n=%d)",
              words, cfg[c].n);
        if (words > V3D_FS_RTH_MAX_WORDS)
            return;
        const u32 raw_words = v3d_fs_rt_heavy_emit(raw, (u32)cfg[c].n, rth_nwake);
        CHECK(words < raw_words, "the scheduler packed %u -> %u words (n=%d)", raw_words, words, cfg[c].n);
        if (shim_verbose)
            printf("  rt-heavy n=%d: %u wakes, %u words emitted, %u packed\n", cfg[c].n, rth_nwake,
                   raw_words, words);
        u64 raw_instr = 0;
        int sched_diff = 0;
        const float asp = 320.0f / 170.0f;
        int bad = 0, worst = 0, errs = 0;
        u64 instr = 0, batches = 0;
        u32 lo = 0xffffffffu, hi = 0;
        for (int i = 0; i < RTH_W * RTH_H; i += 16) {
            qsim_t q;
            memset(&q, 0, sizeof(q));
            q.code = code;
            q.words = words;
            q.unif = unif;
            q.unif_words = CZ_V3D_RTH_UNIF_COUNT;
            q.unif_bus = bus;
            for (int l = 0; l < 16; l++) {
                const int p = i + l, x = p % RTH_W, y = p / RTH_W;
                q.vary[0][l] = -asp + ((float)x + 0.5f) * (2.0f * asp / (float)RTH_W);
                q.vary[1][l] = 1.0f - ((float)y + 0.5f) * (2.0f / (float)RTH_H);
            }
            if (qsim_run(&q, 40000000u) < 0 || q.color_writes != 1) {
                if (errs++ == 0)
                    CHECK(0, "heavy raytracer on the QPU model (n=%d s=%d b=%d): %s (writes %d)",
                          cfg[c].n, cfg[c].s, cfg[c].b, q.err, q.color_writes);
                continue;
            }
            instr += q.instructions;
            batches++;
            if ((i / 16) % 7 == 0) {            /* the unpacked program, bit for bit */
                qsim_t r = q;
                r.code = raw;
                r.words = raw_words;
                if (qsim_run(&r, 40000000u) < 0) {
                    if (sched_diff++ == 0)
                        CHECK(0, "unpacked heavy raytracer: %s", r.err);
                } else {
                    raw_instr += r.instructions * 7u;
                    if (memcmp(r.color, q.color, sizeof(q.color)) != 0 && sched_diff++ == 0)
                        CHECK(0, "packed != unpacked at batch %d", i / 16);
                }
            }
            for (int l = 0; l < 16; l++) {
                const int p = i + l;
                img[p] = q.color[l];
                const u32 ref = rth_model(unif, q.vary[0][l], q.vary[1][l]);
                if (!rth_close(q.color[l], ref, 3)) {
                    bad++;
                    if (worst == 0 && shim_verbose)
                        printf("  px %d,%d qpu %08x model %08x\n", p % RTH_W, p / RTH_W, q.color[l], ref);
                    worst = 1;
                }
                const u32 g = (q.color[l] >> 8) & 0xffu;
                if (g < lo) lo = g;
                if (g > hi) hi = g;
            }
        }
        if (errs)
            continue;
        CHECK(bad * 200 <= RTH_W * RTH_H, "QPU image == C model (n=%d s=%d b=%d): %d of %d pixels differ",
              cfg[c].n, cfg[c].s, cfg[c].b, bad, RTH_W * RTH_H);
        CHECK(hi > lo + 80u, "the image has content (green %u..%u)", lo, hi);
        CHECK(sched_diff == 0, "packed program == unpacked program (n=%d): %d batches differ",
              cfg[c].n, sched_diff);
        const u64 per = batches ? instr / batches : 0;
        printf("  rt-heavy n=%d spp=%d bounces=%d fog=%d: %llu instructions per 16-pixel batch"
               " -> ~%.1f ms per 320x170 frame on 12 QPUs at 250 MHz\n",
               cfg[c].n, cfg[c].s, cfg[c].b, cfg[c].f, (unsigned long long)per,
               (double)per * 4.0 * 3400.0 / 12.0 / 250e3);
        printf("    unpacked: ~%llu instructions per batch\n",
               (unsigned long long)(batches ? raw_instr / batches : 0));
        if (c == sizeof(cfg) / sizeof(cfg[0]) - 1u) {
            FILE *f = fopen("build/v3d-host/host/rt_heavy.ppm", "wb");
            if (f) {
                fprintf(f, "P6\n%d %d\n255\n", RTH_W, RTH_H);
                for (int p = 0; p < RTH_W * RTH_H; p++) {
                    const u8 rgb[3] = { (u8)img[p], (u8)(img[p] >> 8), (u8)(img[p] >> 16) };
                    fwrite(rgb, 1, 3, f);
                }
                fclose(f);
            }
        }
    }
}
