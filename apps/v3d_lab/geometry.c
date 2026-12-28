/* Screen-space NV meshes. The V3D interpolates RGB, compares Z and stores tiles. */
#include "lab.h"
#include <math.h>

typedef cz_v3d_nv_vertex_t vertex_t;
static const float tau = 6.28318530718f;

static vertex_t point(float x, float y, float z, float inv_w, float r, float g, float b)
{
    return (vertex_t){ (i16)(16 * x), (i16)(16 * y), z, inv_w, r, g, b };
}

static void quad(cz_lab_scene_t *s, vertex_t a, vertex_t b, vertex_t c, vertex_t d)
{
    vertex_t *v = s->verts + s->count;
    v[0] = a; v[1] = b; v[2] = c;
    v[3] = a; v[4] = c; v[5] = d;
    s->count += 6;
}

/* 1 sky + 9 sun bands + 16 x 14 rolling hills = 1404 vertices. */
void cz_lab_terrain(cz_lab_scene_t *s, unsigned frame)
{
    const float t = frame * (tau / 360);
    quad(s, point(0, 0, .99f, 1, .09f, .04f, .29f),
            point(320, 0, .99f, 1, .09f, .04f, .29f),
            point(320, 104, .99f, 1, .97f, .24f, .35f),
            point(0, 104, .99f, 1, .97f, .24f, .35f));
    for (int i = 0; i < 9; ++i) {
        vertex_t edge[4];
        for (int j = 0; j < 2; ++j) {
            float y = -26 + 6 * i + j * (6 - .23f * i);
            float dx = sqrtf(729 - y * y);
            float g = .60f - .013f * y;
            edge[2*j] = point(202 - dx, 45 + y, .96f, 1, 1, g, .26f);
            edge[2*j+1] = point(202 + dx, 45 + y, .96f, 1, 1, g, .26f);
        }
        quad(s, edge[0], edge[1], edge[3], edge[2]);
    }
    vertex_t row[2][17];
    for (int j = 0; j <= 14; ++j) {
        vertex_t *cur = row[j & 1], *prev = row[1 - (j & 1)];
        float near = j / 14.0f;
        float w = 1 / (3 - 2 * near);
        for (int i = 0; i <= 16; ++i) {
            float x = (i - 8) / 8.0f;
            float wave = .5f + .28f * sinf(9*x + .86f*j - 2*t)
                              + .22f * cosf(14*x - .75f*j + 3*t);
            float h = wave * (.3f + .7f*x*x);
            cur[i] = point(160 + 162*x, 64 + 154*near*near - 48*h,
                           .9f - .8f*near, w, .37f*(1-near) + .25f*h,
                           .04f + .68f*h, .31f + .60f*wave);
            if (i && j)
                quad(s, prev[i-1], prev[i], cur[i], cur[i-1]);
        }
    }
}

/* 15 x 16 panels. Rotate each ring and send a light wave down the bore. */
void cz_lab_tunnel(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x0843;
    const float t = frame * (tau / 360);
    vertex_t ring[2][16];
    for (int j = 0; j <= 15; ++j) {
        vertex_t *cur = ring[j & 1], *prev = ring[1 - (j & 1)];
        float d = j / 15.0f;
        float w = 1 / (1 + .1f*j*j);
        float cx = 160 + 54*d*cosf(t + 2*d);
        float cy = 85 + 36*d*sinf(2*t + 2*d);
        float glow = .55f + .45f*cosf(1.45f*j - 4*t);
        for (int i = 0; i < 16; ++i) {
            float a = tau*i/16 + t + .13f*j;
            float f = (i & 1 ? .55f : 1) * glow;
            cur[i] = point(cx + 204*w*cosf(a), cy + 204*w*sinf(a),
                           .04f + .9f*d, w, .07f + .91f*f*d,
                           .06f + .86f*f*(1-d), .18f + .80f*f);
        }
        if (j)
            for (int i = 0; i < 16; ++i) {
                int k = (i + 1) % 16;
                quad(s, prev[i], prev[k], cur[k], cur[i]);
            }
    }
}

/* A six-band satin ribbon. Its figure eight crosses itself at distinct
 * depths. Draw in path order to expose failed depth compares at the knot. */
void cz_lab_ribbon(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x08a4;
    const float t = frame * (tau / 360);
    vertex_t band[2][7];
    for (int j = 0; j <= 42; ++j) {
        vertex_t *cur = band[j & 1], *prev = band[1 - (j & 1)];
        float a = tau * (j % 42) / 42;
        float x = 160 + 114*sinf(a);
        float y = 85 + 49*sinf(2*a);
        float dx = 114*cosf(a), dy = 98*cosf(2*a);
        float scale = (18 + 8*cosf(3*a + t)) / sqrtf(dx*dx + dy*dy);
        float z = .5f + .28f*cosf(a + .45f*sinf(t));
        float tint = .5f + .5f*sinf(2*a - t);
        for (int i = 0; i <= 6; ++i) {
            float u = (i - 3) / 3.0f;
            float h = u - .42f*sinf(3*a + t);
            float spec = 1 / (1 + 22*h*h);
            float rim = i == 0 || i == 6 ? .34f : 0;
            cur[i] = point(x - dy*scale*u, y + dx*scale*u, z + .04f*u, 1,
                           .11f + .45f*tint + .43f*spec,
                           .08f + .50f*spec + rim,
                           .28f + .39f*(1-tint) + .32f*spec);
            if (i && j)
                quad(s, prev[i-1], prev[i], cur[i], cur[i-1]);
        }
    }
}
