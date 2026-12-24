#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_DEPTH_TEST); }
static void sq(float x, float y, float z, float s) { glBegin(GL_QUADS); glVertex3f(x, y, z); glVertex3f(x + s, y, z); glVertex3f(x + s, y + s, z); glVertex3f(x, y + s, z); glEnd(); }
void draw(float t) {
    glClearColor(.1, .1, .1, 1); glClearDepth(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 16, 0, 8.5, -5, 5); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    int f[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    for (int i = 0; i < 8; i++) { glDepthFunc(GL_LESS); glColor3f(.8, .2, .2); sq(i * 2 + .1, 3, 0, 1.3); glDepthFunc(f[i]); glColor3f(.2, .8, .2); sq(i * 2 + .4, 3.3, 0, .5); glColor3f(.2, .2, .9); sq(i * 2 + .8, 3.8, 1, .5); glColor3f(.9, .9, .2); sq(i * 2 + 1, 2.8, -1, .6); }
    glDepthFunc(GL_LEQUAL); glDepthMask(GL_FALSE); glColor3f(1, 0, 1); sq(1, 6, 3, 1.5); glDepthMask(GL_TRUE); glColor3f(0, 1, 1); sq(1.5, 6.5, 0, 1.5);
    glEnable(GL_SCISSOR_TEST); glScissor(80, 100, 60, 40); glClearColor(.4, .2, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glScissor(100, 110, 120, 20); glColor3f(1, 1, 1); sq(4, 5.4, 2, 3); glDisable(GL_SCISSOR_TEST);
    glClear(GL_DEPTH_BUFFER_BIT); glColor3f(.5, .5, 1); sq(9, 6, -4, 1.8);
    glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(1, 1); glColor3f(.6, .6, .6); sq(12, 5.5, 0, 2.5); glDisable(GL_POLYGON_OFFSET_FILL); glColor3f(0, 0, 0); glPolygonMode(GL_FRONT_AND_BACK, GL_LINE); sq(12.3, 5.8, 0, 1.9); glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glViewport(200, 5, 100, 40); glColor3f(1, .5, 0); sq(1, 1, 0, 6); glViewport(0, 0, 320, 170);
}
