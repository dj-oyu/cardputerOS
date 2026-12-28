/* Equivalent projected geometry via three primitive encodings. */
#include "lab.h"
#include <math.h>

static cz_v3d_nv_vertex_t corner(unsigned i, unsigned frame)
{
    /* One quad with affine colours, independent of the chosen diagonal. */
    float x = i == 0 || i == 3 ? -1 : 1;
    float y = i < 2 ? -1 : 1;
    float t = frame * (6.28318530718f / 360);
    float a = 56 * cosf(t), b = 56 * sinf(t);
    return (cz_v3d_nv_vertex_t){
        (i16)(16*(160 + a*x - b*y)), (i16)(16*(85 + b*x + a*y)),
        .5f, 1, .5f + .45f*x, .5f + .45f*y, .6f - .2f*(x+y)
    };
}

void cz_lab_listquad(cz_lab_scene_t *s, unsigned frame)
{
    static const unsigned idx[] = {0, 1, 2, 0, 2, 3};
    for (unsigned i = 0; i < 6; i++)
        s->verts[s->count++] = corner(idx[i], frame);
}

void cz_lab_strip(cz_lab_scene_t *s, unsigned frame)
{
    static const unsigned idx[] = {1, 2, 0, 3};
    s->mode = CZ_V3D_PRIM_TRIANGLE_STRIP;
    for (unsigned i = 0; i < 4; i++)
        s->verts[s->count++] = corner(idx[i], frame);
}

void cz_lab_fan(cz_lab_scene_t *s, unsigned frame)
{
    s->mode = CZ_V3D_PRIM_TRIANGLE_FAN;
    for (unsigned i = 0; i < 4; i++)
        s->verts[s->count++] = corner(i, frame);
}

void cz_lab_winding(cz_lab_scene_t *s, unsigned frame)
{
    /* The two triangles have opposite winding. Only one should survive. */
    s->cull = true;
    for (unsigned i = 0; i < 6; i++) {
        cz_v3d_nv_vertex_t v = corner(i < 3 ? i : 5-i, frame);
        v.xs += (i < 3 ? -80 : 80) * 16;
        s->verts[s->count++] = v;
    }
}

void cz_lab_reject(cz_lab_scene_t *s, unsigned frame)
{
    /* Same triangles as overdraw, but submit the nearest full layer first. */
    cz_lab_overdraw(s, frame);
    unsigned n = s->count - 30;
    for (unsigned i = 0; i < n/2; i++) {
        unsigned j = n - 6 - 6*(i/6) + i%6;
        cz_v3d_nv_vertex_t tmp = s->verts[i];
        s->verts[i] = s->verts[j];
        s->verts[j] = tmp;
    }
}
