#include "tour.h"

/* Copied to the card for zcode: the comments tell what to change. */
const char tour_fire[] = R"SKETCH(// 炎。数字を変えて F5 (Fn+5) を押すと、すぐ動きます。
#include <tgl.h>
int s;

void setup(void)
{
    s = tglFragmentShader(R"(
#define SPEED 1.5       // 炎がのぼる速さ
#define HEIGHT 1.3      // 小さくすると炎が高くなる
#define FINE 4.0        // 大きくすると炎が細かくなる

float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9, 78.2))) * 43758.5); }

float noise(vec2 p)
{
    vec2 i = floor(p), f = fract(p), e = vec2(1.0, 0.0);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + e), f.x),
               mix(hash(i + e.yx), hash(i + 1.0), f.x), f.y);
}

float cloud(vec2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { v += a * noise(p); p *= 2.1; a *= 0.5; }
    return v;
}

void mainImage(out vec4 color, in vec2 at)
{
    vec2 p = at / iResolution.y;
    float n = cloud(vec2(FINE * p.x, 2.5 * p.y - SPEED * iTime));
    float h = clamp(1.9 * n - HEIGHT * p.y, 0.0, 1.0);
    // 赤、緑、青の強さ
    color = vec4(1.6 * h, 1.6 * h * h * h, h * h * h * h * h, 1.0);
}
)");
}

void draw(float t)
{
    tglShader(s, 0, 0);
}
)SKETCH";

const char tour_cube[] = R"SKETCH(#include <GL/gl.h>
const float p[8][3] = { {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1}, {-1,-1,1}, {1,-1,1}, {1,1,1}, {-1,1,1} };
const int face[6][4] = { {4,5,6,7}, {1,0,3,2}, {0,4,7,3}, {5,1,2,6}, {3,7,6,2}, {0,1,5,4} };
const float n[6][3] = { {0,0,1}, {0,0,-1}, {-1,0,0}, {1,0,0}, {0,1,0}, {0,-1,0} };
const float c[6][3] = { {1,.35,.35}, {.3,.9,.5}, {.35,.55,1}, {1,.85,.3}, {.9,.4,.9}, {.3,.9,.9} };
void setup(void)
{
    glEnable(GL_DEPTH_TEST); glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_COLOR_MATERIAL);
    glClearColor(0.04, 0.05, 0.12, 1);
    glMatrixMode(GL_PROJECTION);
    gluPerspective(45, (float)tglWidth() / tglHeight(), 0.5, 40);
    glMatrixMode(GL_MODELVIEW);
}
void draw(float t)
{
    float light[4] = { 0.5, 1, 0.8, 0 };
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (int i = 0; i < 7; i++) {
        float a = i * 60 + t * 30, s = i < 6 ? 0.42 : 0.9;
        glLoadIdentity();
        gluLookAt(0, 2.6, 7, 0, 0, 0, 0, 1, 0);
        glLightfv(GL_LIGHT0, GL_POSITION, light);
        if (i < 6) { glRotatef(a, 0, 1, 0); glTranslatef(3, 0, 0); }
        glRotatef(t * 70 + i * 40, 0.4, 1, 0.2);
        glScalef(s, s, s);
        glBegin(GL_QUADS);
        for (int f = 0; f < 6; f++) {
            glNormal3fv(n[f]); glColor3fv(c[f]);
            for (int k = 0; k < 4; k++) glVertex3fv(p[face[f][k]]);
        }
        glEnd();
    }
}
)SKETCH";

const char tour_mandel[] = R"PY(import time
t = time.ticks_ms()
for y in range(11):
    s = ''
    for x in range(50):
        c = complex(x / 17 - 2.2, y / 4.4 - 1.13)
        z = 0
        n = 0
        while abs(z) < 2 and n < 40:
            z = z * z + c
            n += 1
        s += ' .:-=+*%@#'[n * 9 // 40]
    print(s)
print('550 points in', time.ticks_diff(time.ticks_ms(), t), 'ms')
)PY";
