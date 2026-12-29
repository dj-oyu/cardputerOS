/* Five bounded NV workloads, one submission each. */
#include "lab.h"
#include <math.h>

typedef cz_v3d_nv_vertex_t nv_t;
static const float circle = 6.28318530718f;

static nv_t vtx(float x, float y, float z, float r, float g, float b)
{
    return (nv_t){ (i16)(16*x), (i16)(16*y), z, 1, r, g, b };
}

static void tri(cz_lab_scene_t *s, nv_t a, nv_t b, nv_t c)
{
    s->verts[s->count++] = a;
    s->verts[s->count++] = b;
    s->verts[s->count++] = c;
}

static void panel(cz_lab_scene_t *s, nv_t a, nv_t b, nv_t c, nv_t d)
{
    tri(s, a, b, c);
    tri(s, a, c, d);
}

/* 480 tiny tapered streaks. Spread ages evenly, scramble the angles. */
void cz_lab_particles(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x0843;
    s->depth = false;
    float t = circle*frame / 360;
    float cx = 160 + 42*cosf(t), cy = 85 + 25*sinf(2*t);
    for (unsigned i = 0; i < 480; ++i) {
        float age = ((i*3 + frame*8) % 1440) / 1440.0f;
        float a = circle*((i*187) % 480) / 480 + .34f*age + t;
        float dx = 1.8f*cosf(a), dy = sinf(a);
        float r = 4 + 148*age*age;
        float w = .22f + age;
        float x = cx + r*dx, y = cy + r*dy;
        float red = i % 7 ? .18f + .6f*age : 1;
        float blue = i % 7 ? 1 : .25f;
        tri(s, vtx(x - w*dy, y + w*dx, .5f, red, age, blue),
               vtx(x + w*dy, y - w*dx, .5f, red, age, blue),
               vtx(cx + .78f*r*dx, cy + .78f*r*dy, .5f, .04f, .03f, .14f));
    }
}

/* Contrasting squares share positions but duplicate edge colours, so cracks
 * along the crests of the travelling waves should be easy to spot. */
void cz_lab_cloth(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x1106;
    float t = circle*frame / 360;
    nv_t row[2][21];
    for (int j = 0; j <= 12; ++j) {
        nv_t *cur = row[j & 1], *prev = row[1 - (j & 1)];
        for (int i = 0; i <= 20; ++i) {
            float a = .66f*i + .19f*j - 3*t;
            float b = .33f*j + .42f*i - 2*t;
            float wave = sinf(a) + .46f*cosf(b);
            float light = .68f + .30f*cosf(a);
            cur[i] = vtx(22 + 12.6f*i + 1.5f*j + 4*sinf(b),
                         26 + 9.7f*j + .71f*i*wave, .5f + .18f*wave,
                         light, .92f*light, .68f*light);
            if (!i || !j)
                continue;
            nv_t q[] = { prev[i-1], prev[i], cur[i], cur[i-1] };
            if ((i+j) & 1)
                for (int k = 0; k < 4; ++k) {
                    q[k].g *= .16f;
                    q[k].b *= .24f;
                }
            panel(s, q[0], q[1], q[2], q[3]);
        }
    }
}

/* Near buildings arrive first. Each has two shaded walls, a bright roof,
 * and a thin illuminated sign on the left wall at a small depth bias. */
void cz_lab_city(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x1045;
    float t = circle*frame / 360;
    for (int d = 14; d >= 0; --d) {
        for (int i = 0; i < 8; ++i) {
            int j = d - i;
            if (j < 0 || j > 7)
                continue;
            float x = 160 + 20*(i-j), y = 79 + 6*d;
            float z = .92f - .06f*d;
            float top = y - 19 - (i*23 + j*17 + 5*i*j) % 34
                          - 10*sinf(t + .87f*i + 1.36f*j);
            float neon = .5f + .5f*cosf(2*t + i + .6f*j);
            panel(s, vtx(x-17, top, z, .32f, .15f, .62f),
                     vtx(x, top+5, z, .32f, .15f, .62f),
                     vtx(x, y+5, z, .09f, .06f, .20f),
                     vtx(x-17, y, z, .09f, .06f, .20f));
            panel(s, vtx(x, top+5, z, .05f, .29f, .44f),
                     vtx(x+17, top, z, .05f, .29f, .44f),
                     vtx(x+17, y, z, .02f, .06f, .13f),
                     vtx(x, y+5, z, .02f, .06f, .13f));
            panel(s, vtx(x-17, top, z, .28f, .58f, .97f),
                     vtx(x, top-5, z, .24f, .44f, .91f),
                     vtx(x+17, top, z, .15f, .86f, .91f),
                     vtx(x, top+5, z, .58f, .91f, 1));
            float g = .32f + .6f*neon;
            panel(s, vtx(x-15, top+4, z-.01f, 1, g, .54f),
                     vtx(x-2, top+8, z-.01f, 1, g, .54f),
                     vtx(x-2, top+10, z-.01f, 1, g, .54f),
                     vtx(x-15, top+6, z-.01f, 1, g, .54f));
        }
    }
}

/* Rotate a torus and its normals in eye space. Smooth diffuse plus a
 * narrow highlight test interpolation across the two parametric seams. */
void cz_lab_torus(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x1023;
    float t = circle*frame / 360;
    float ct = cosf(t), st = sinf(t);
    nv_t ring[2][10];
    for (int j = 0; j <= 24; ++j) {
        nv_t *cur = ring[j & 1], *prev = ring[1 - (j & 1)];
        float a = circle*(j % 24)/24, ca = cosf(a), sa = sinf(a);
        for (int i = 0; i < 10; ++i) {
            float b = circle*i/10, cb = cosf(b), sb = sinf(b);
            float radius = 58 + 21*cb;
            float x = radius*ca, y = radius*sa*ct - 21*sb*st;
            float z = radius*sa*st + 21*sb*ct;
            float w = 300 / (300 + z);
            float nx = ca*cb, ny = sa*cb*ct - sb*st, nz = sa*cb*st + sb*ct;
            float l = .5f - .5f*(.36f*nx + .48f*ny + .80f*nz);
            float spec = l*l*l*l;
            spec *= spec;
            cur[i] = vtx(160 + x*w, 85 + y*w, .5f + z/180,
                         .06f + .93f*l, .04f + .54f*l + .41f*spec,
                         .08f + .12f*l + .69f*spec);
            cur[i].rhw = w;
        }
        if (j)
            for (int i = 0; i < 10; ++i) {
                int k = (i + 1) % 10;
                panel(s, prev[i], prev[k], cur[k], cur[i]);
            }
    }
}

/* Front to back: moon, photosphere, rays and diffuse corona. */
void cz_lab_eclipse(cz_lab_scene_t *s, unsigned frame)
{
    s->clear = 0x0022;
    float t = circle*frame / 360;
    float mx = 160 + 86*sinf(t), my = 85 + 13*sinf(2*t);
    for (int i = 0; i < 96; ++i) {
        float a = circle*i/96, b = circle*((i+1)%96)/96;
        float ax = cosf(a), ay = sinf(a), bx = cosf(b), by = sinf(b);
        float ray = 74 + 14*sinf(19*a + 3*t) + 10*cosf(37*a - 4*t);
        tri(s, vtx(mx, my, .1f, .01f, .01f, .04f),
               vtx(mx+45*ax, my+45*ay, .1f, .07f, .05f, .15f),
               vtx(mx+45*bx, my+45*by, .1f, .07f, .05f, .15f));
        tri(s, vtx(160, 85, .3f, 1, .37f, .04f),
               vtx(160+47*ax, 85+47*ay, .3f, 1, 1, .73f),
               vtx(160+47*bx, 85+47*by, .3f, 1, 1, .73f));
        tri(s, vtx(160+46*ax, 85+46*ay, .5f, 1, .68f, .27f),
               vtx(160+46*bx, 85+46*by, .5f, 1, .68f, .27f),
               vtx(160+ray*ax, 85+ray*ay, .5f, .08f, .02f, .12f));
        tri(s, vtx(160, 85, .7f, 1, .34f, .17f),
               vtx(160+108*ax, 85+108*ay, .7f, 0, .02f, .07f),
               vtx(160+108*bx, 85+108*by, .7f, 0, .02f, .07f));
    }
}
