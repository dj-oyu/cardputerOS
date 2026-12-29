/* Pixel centres on shared edges must belong to exactly one triangle,
 * including after a winding reversal. */
#include <cz/types.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { struct { i16 xs, ys; } v; } screen_vertex;
#include "../../../gui/webgl/gl_emu.inc"

enum { W = 19, H = 17 };

static void check(screen_vertex a, screen_vertex b, screen_vertex c)
{
    u16 forward[W*H], reverse[W*H];
    emu_coverage((screen_vertex[]){a,b,c}, forward, W, H);
    emu_coverage((screen_vertex[]){a,c,b}, reverse, W, H);
    assert(!memcmp(forward, reverse, sizeof(forward)));
    int x[] = {a.v.xs, b.v.xs, c.v.xs};
    int y[] = {a.v.ys, b.v.ys, c.v.ys};
    i64 area = (i64)(x[1]-x[0]) * (y[2]-y[0]) - (i64)(x[2]-x[0]) * (y[1]-y[0]);
    for (int j = 0; j < H; j++) {
        for (int i = 0; i < W; i++) {
            /* Test exact ties by shifting the sample slightly to the right
             * and even less down. Nonzero integer edge values keep their sign. */
            double px = i*16 + 8 + 1e-5, py = j*16 + 8 + 1e-10;
            bool inside = area != 0;
            for (int k = 0; k < 3; k++) {
                int l = (k+1) % 3;
                double value = (x[l]-x[k]) * (py-y[k]) - (y[l]-y[k]) * (px-x[k]);
                inside &= area > 0 ? value > 0 : value < 0;
            }
            assert(!!forward[j*W+i] == inside);
        }
    }
}

int main(void)
{
    u16 a[W*H], b[W*H];
    for (int k = -9; k < 32; k++) {
        screen_vertex v[] = {{{k,k}}, {{W*16+k,k}}, {{W*16+k,H*16+k}}, {{k,H*16+k}}};
        emu_coverage(v, a, W, H);
        emu_coverage((screen_vertex[]){v[0],v[2],v[3]}, b, W, H);
        for (int j = 0; j < H; j++) {
            for (int i = 0; i < W; i++) {
                int px = i*16+8, py = j*16+8;
                int inside = px >= k && px < W*16+k && py >= k && py < H*16+k;
                assert(!!a[j*W+i] + !!b[j*W+i] == inside);
            }
        }
    }
    check((screen_vertex){{0,0}}, (screen_vertex){{8,8}}, (screen_vertex){{16,16}});
    check((screen_vertex){{-32768,-32768}}, (screen_vertex){{32767,32767}},
          (screen_vertex){{-32768,32767}});
    for (int n = 0; n < 5000; n++) {
        screen_vertex v[3];
        for (int i = 0; i < 3; i++) v[i] = (screen_vertex){{rand()%512-64, rand()%512-64}};
        check(v[0],v[1],v[2]);
    }
    puts("WebGL emulator coverage: winding, shared edges, extremes and 5000 random triangles OK");
}
