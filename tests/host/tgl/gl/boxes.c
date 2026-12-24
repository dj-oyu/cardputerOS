#include <GL/gl.h>
#include <GL/glu.h>
#include <math.h>
#include <stdlib.h>

#define NCUBES 7

typedef struct {
    float x, y, z;
    float r, g, b;
    float depth;
} Cube;

static Cube cubes[NCUBES];

void setup(void)
{
    for (int i = 0; i < NCUBES; i++) {
        float a = i * 6.2831853f / NCUBES;
        cubes[i].x = 3.0f * cosf(a);
        cubes[i].y = (i % 3 - 1) * 0.6f;
        cubes[i].z = 3.0f * sinf(a);
        cubes[i].r = 0.5f + 0.5f * cosf(a);
        cubes[i].g = 0.5f + 0.5f * cosf(a + 2.094f);
        cubes[i].b = 0.5f + 0.5f * cosf(a + 4.188f);
    }
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_CULL_FACE);
    glClearColor(0.9f, 0.9f, 0.92f, 1);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, 4.0 / 3.0, 0.5, 50.0);
    glMatrixMode(GL_MODELVIEW);
}

static void cube(const Cube *c)
{
    static const float n[8][3] = {
        {-.7f,-.7f,-.7f}, {.7f,-.7f,-.7f}, {.7f,.7f,-.7f}, {-.7f,.7f,-.7f},
        {-.7f,-.7f, .7f}, {.7f,-.7f, .7f}, {.7f,.7f, .7f}, {-.7f,.7f, .7f}
    };
    static const int f[6][4] = {
        {4,5,6,7}, {1,0,3,2}, {0,4,7,3}, {5,1,2,6}, {7,6,2,3}, {0,1,5,4}
    };
    glColor4f(c->r, c->g, c->b, 0.45f);
    glBegin(GL_QUADS);
    for (int i = 0; i < 6; i++)
        for (int k = 0; k < 4; k++)
            glVertex3fv(n[f[i][k]]);
    glEnd();
}

static int farthestFirst(const void *a, const void *b)
{
    float da = ((const Cube *)a)->depth, db = ((const Cube *)b)->depth;
    return (da > db) - (da < db);
}

void draw(float t)
{
    GLfloat m[16];

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -10);
    glRotatef(25, 1, 0, 0);
    glRotatef(t * 25.0f, 0, 1, 0);
    glGetFloatv(GL_MODELVIEW_MATRIX, m);

    /* eye-space z of each cube center; most negative is farthest */
    for (int i = 0; i < NCUBES; i++)
        cubes[i].depth = m[2] * cubes[i].x + m[6] * cubes[i].y + m[10] * cubes[i].z + m[14];
    qsort(cubes, NCUBES, sizeof(Cube), farthestFirst);

    glDepthMask(GL_FALSE);
    for (int i = 0; i < NCUBES; i++) {
        glPushMatrix();
        glTranslatef(cubes[i].x, cubes[i].y, cubes[i].z);
        glCullFace(GL_FRONT);
        cube(&cubes[i]);
        glCullFace(GL_BACK);
        cube(&cubes[i]);
        glPopMatrix();
    }
    glDepthMask(GL_TRUE);
}
