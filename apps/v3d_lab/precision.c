/* V3D coverage and interpolation tests. XY arguments to corner() are
 * signed sixteenths of a pixel, including deliberate offscreen positions. */
#include "lab.h"

typedef cz_v3d_nv_vertex_t vertex_t;

static vertex_t corner(int x, int y, float z, float rhw, u32 rgb)
{
    return (vertex_t){(i16)x, (i16)y, z, rhw, (rgb >> 16) / 255.0f,
                      ((rgb >> 8) & 255u) / 255.0f, (rgb & 255u) / 255.0f};
}

static void triangle(cz_lab_scene_t *s, vertex_t a, vertex_t b, vertex_t c)
{
    s->verts[s->count++] = a;
    s->verts[s->count++] = b;
    s->verts[s->count++] = c;
}

/* Pixel coordinates with an optional horizontal 12.4 phase. */
static void block(cz_lab_scene_t *s, int x, int y, int w, int h, int phase,
                  float z, u32 rgb)
{
    vertex_t a = corner(x * 16 + phase, y * 16, z, 1, rgb);
    vertex_t b = a, c = a, d = a;
    b.xs = c.xs = (i16)(a.xs + w * 16);
    c.ys = d.ys = (i16)(a.ys + h * 16);
    triangle(s, a, b, c);
    triangle(s, a, c, d);
}

void cz_lab_subpixel(cz_lab_scene_t *s, unsigned frame)
{
    /* A stationary gold reference beside each moving comb. The last row
     * differs from the first by exactly 15/16 px. */
    int offset = (int)(frame % 360) * 16 / 360;
    for (int row = 0; row < 16; row++) {
        int y = 6 + row * 10;
        block(s, 12, y, 8, 8, 0, 0.5f, 0xffbd49);
        for (int col = 0; col < 14; col++)
            block(s, 26 + col * 20, y, 9, 8, row + offset, 0.5f, 0x5adfee);
    }
}

void cz_lab_zfight(cz_lab_scene_t *s, unsigned frame)
{
    /* Starting at 1/4 leaves room for exact 2^-25 float increments.
     * Equal depths under LEQUAL let the second colour win. */
    (void)frame;
    for (int col = 0; col < 9; col++) {
        int x = 9 + col * 34;
        float near_z = 0.25f;
        float far_z = near_z + (col ? (float)(1u << (col - 1)) * 0x1p-25f : 0);
        block(s, x, 16, 30, 65, 0, near_z, 0x20c9ac);
        block(s, x, 16, 30, 65, 0, far_z, 0xff704a);
        block(s, x, 89, 30, 65, 0, far_z, 0xff704a);
        block(s, x, 89, 30, 65, 0, near_z, 0x20c9ac);
    }
}

void cz_lab_seams(cz_lab_scene_t *s, unsigned frame)
{
    /* Two colours per square make double coverage visible when submission
     * order changes. Every other square reverses its diagonal. */
    s->clear = 0xf81f;
    int phase = (int)(frame % 180) * 16 / 180;
    for (int k = 0; k < 128; k++) {
        int i = frame % 360 < 180 ? k : 127 - k;
        int x = (8 + (i % 16) * 19) * 16 + phase;
        int y = (9 + (i / 16) * 19) * 16;
        vertex_t p[4] = {
            corner(x, y, 0.5f, 1, 0x185482),
            corner(x + 304, y, 0.5f, 1, 0x185482),
            corner(x + 304, y + 304, 0.5f, 1, 0x185482),
            corner(x, y + 304, 0.5f, 1, 0x185482),
        };
        int a = (i + i / 16) & 1;
        for (int j = 0; j < 2; j++) {
            int side = frame % 360 < 180 ? j : 1 - j;
            int start = a + 2 * side;
            vertex_t t[3];
            for (int n = 0; n < 3; n++) {
                t[n] = p[(start + n) & 3];
                if (side)
                    t[n].g = 0.84f;
            }
            triangle(s, t[0], t[1], t[2]);
        }
    }
}

void cz_lab_perspective(cz_lab_scene_t *s, unsigned frame)
{
    /* Expected 50% colour at t = rhw_left / (rhw_left + rhw_right). */
    (void)frame;
    static const int half_x[] = {160, 244, 76};
    for (int i = 0; i < 3; i++) {
        int y = 13 + i * 52;
        vertex_t a = corner(20 * 16, y * 16, 0.5f, i == 2 ? 0.25f : 1, 0x002bff);
        vertex_t b = corner(300 * 16, y * 16, 0.5f, i == 1 ? 0.25f : 1, 0xff2b00);
        vertex_t c = b, d = a;
        c.ys = d.ys = (i16)((y + 40) * 16);
        triangle(s, a, b, c);
        triangle(s, a, c, d);
        block(s, half_x[i] - 1, y - 7, 2, 7, 0, 0.25f, 0xffffff);
    }
}

void cz_lab_clip(cz_lab_scene_t *s, unsigned frame)
{
    /* Four rectangles extend over the clip window. Four fully outside
     * magenta rectangles should never contribute a fragment. */
    int t = (int)(frame % 360);
    int width = 8 + (t <= 180 ? t : 360 - t) / 6;
    block(s, -32, -32, 384, 32 + width, 0, 0.5f, 0x22d5ba);
    block(s, -32, 170 - width, 384, 32 + width, 0, 0.5f, 0xf5bd47);
    block(s, -32, width, 32 + width, 170 - 2 * width, 0, 0.5f, 0x459afb);
    block(s, 320 - width, width, 32 + width, 170 - 2 * width, 0, 0.5f, 0xf97053);
    block(s, -32, 0, 32, 170, 0, 0.1f, 0xff00ff);
    block(s, 320, 0, 32, 170, 0, 0.1f, 0xff00ff);
    block(s, 0, -32, 320, 32, 0, 0.1f, 0xff00ff);
    block(s, 0, 170, 320, 32, 0, 0.1f, 0xff00ff);
}
