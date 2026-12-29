/* Raw V3D probes. Coordinates denote pixel edges, including the right and
 * bottom edges of the partial tile row. All colours are opaque. */
#include "lab.h"

static void panel(cz_lab_scene_t *s, int x0, int y0, int x1, int y1,
                  float left, float right, u32 rgb)
{
    float r = (float)(rgb >> 16) / 255.0f;
    float g = (float)((rgb >> 8) & 255u) / 255.0f;
    float b = (float)(rgb & 255u) / 255.0f;
    cz_v3d_nv_vertex_t *v = s->verts + s->count;
    i16 x = (i16)(x0 * 16), y = (i16)(y0 * 16);
    i16 x_end = (i16)(x1 * 16), y_end = (i16)(y1 * 16);
    v[0] = (cz_v3d_nv_vertex_t){x,     y,     left,  1, r, g, b};
    v[1] = (cz_v3d_nv_vertex_t){x_end, y,     right, 1, r, g, b};
    v[2] = (cz_v3d_nv_vertex_t){x_end, y_end, right, 1, r, g, b};
    v[3] = v[0];
    v[4] = v[2];
    v[5] = (cz_v3d_nv_vertex_t){x,     y_end, left,  1, r, g, b};
    s->count += 6;
}

void cz_lab_tiles(cz_lab_scene_t *s, unsigned frame)
{
    /* Each tile carries a four-bit ID. The crosshair spans multiple bins. */
    static const u32 fill[] = {0x155878, 0x203451, 0x236960};
    for (unsigned i = 0; i < 15; i++) {
        int x = (int)(i % 5) * 64;
        int y = (int)(i / 5) * 64;
        panel(s, x, y, x + 64, y == 128 ? 170 : y + 64,
              0.8f, 0.8f, fill[i % 3]);
        for (unsigned j = 0; j < 4; j++) {
            int a = x + 11 + (int)j * 11;
            panel(s, a, y + 14, a + 8, y + 26, 0.5f, 0.5f,
                  ((i + 1) & (8u >> j)) ? 0xffcd52 : 0x09182e);
        }
    }
    frame %= 360;
    int x = (int)(frame * 320 / 360);
    int y = (int)(frame * 170 / 360);
    panel(s, x, 0, x + 1, 170, 0.3f, 0.3f, 0xffffff);
    panel(s, 0, y, 320, y + 1, 0.2f, 0.2f, 0xffffff);
}

void cz_lab_depth(cz_lab_scene_t *s, unsigned frame)
{
    /* Identical panels in opposite submission orders. A constant-depth
     * orange plane intersects a cyan ramp at an integer pixel boundary. */
    int phase = (int)(frame % 360);
    int split = 38 + (phase <= 180 ? phase : 360 - phase);
    float z = 0.25f + (float)split / 512.0f;
    for (int row = 0; row < 2; row++) {
        int y = 18 + 74 * row;
        for (int i = 0; i < 2; i++) {
            if (i == row)
                panel(s, 32, y, 288, y + 60, 0.25f, 0.75f, 0x21cecd);
            else
                panel(s, 32, y, 288, y + 60, z, z, 0xff793e);
        }
        panel(s, 31 + split, y - 6, 33 + split, y, 0.1f, 0.1f, 0xffffff);
    }
}

void cz_lab_overdraw(cz_lab_scene_t *s, unsigned frame)
{
    /* Keep the last layer invariant. Every full-screen layer is closer
     * than its predecessor, so all depth comparisons should pass. */
    unsigned layers = 1u << ((frame % 360) / 72);
    for (unsigned i = layers; i > 0; i--) {
        float z = (float)i / 32.0f;
        panel(s, 0, 0, 320, 170, z, z, i == 1 ? 0x142744 : 0xff0055);
    }
    /* Fixed geometry cost for the five level indicators. */
    for (unsigned j = 0; j < 5; j++) {
        int x = 64 + (int)j * 40;
        panel(s, x, 112 - (int)j * 14, x + 32, 128, 0.01f, 0.01f,
              (1u << j) <= layers ? 0x65efbf : 0x304a67);
    }
}
