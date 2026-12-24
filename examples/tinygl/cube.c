// A lit cube. F5 runs it, Tab changes the metrics, Esc comes back here.
#include <GL/gl.h>

const float corner[8][3] = {
    {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
    {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1},
};
const int face[6][4] = {
    {4, 5, 6, 7}, {1, 0, 3, 2}, {0, 4, 7, 3}, {5, 1, 2, 6}, {3, 7, 6, 2}, {0, 1, 5, 4},
};
const float normal[6][3] = {
    {0, 0, 1}, {0, 0, -1}, {-1, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, -1, 0},
};
const float color[6][3] = {
    {0.95, 0.3, 0.3}, {0.2, 0.9, 0.4}, {0.3, 0.5, 1}, {1, 0.85, 0.2}, {0.9, 0.3, 0.9}, {0.2, 0.9, 0.9},
};

void setup(void)
{
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);    // glColor3fv() colours lit faces too
    glClearColor(0.04, 0.06, 0.12, 1);
    glMatrixMode(GL_PROJECTION);
    gluPerspective(45, (float)tglWidth() / tglHeight(), 0.5, 20);
    glMatrixMode(GL_MODELVIEW);
}

void draw(float t)
{
    float light[4] = {0.5, 1, 0.8, 0};
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(0, 1.5, 5, 0, 0, 0, 0, 1, 0);
    glLightfv(GL_LIGHT0, GL_POSITION, light);
    glRotatef(t * 50, 0.4, 1, 0.2);
    glBegin(GL_QUADS);
    for (int f = 0; f < 6; f++) {
        glNormal3fv(normal[f]);
        glColor3fv(color[f]);
        for (int k = 0; k < 4; k++)
            glVertex3fv(corner[face[f][k]]);
    }
    glEnd();
}
