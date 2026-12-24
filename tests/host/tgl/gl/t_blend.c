#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void draw(float t) {
    glClearColor(.3, .5, .2, 1); glClear(GL_COLOR_BUFFER_BIT); glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluOrtho2D(0, 16, 0, 8.5); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glBegin(GL_QUADS); glColor3f(.9, .1, .1); glVertex2f(0, 3.5); glVertex2f(16, 3.5); glColor3f(.1, .2, .9); glVertex2f(16, 5); glVertex2f(0, 5); glEnd();
    int s[] = {GL_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_ZERO, GL_SRC_ALPHA_SATURATE, GL_ONE}, d[] = {GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO, GL_ONE_MINUS_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ONE_MINUS_SRC_ALPHA};
    glEnable(GL_BLEND);
    for (int i = 0; i < 8; i++) { glBlendFunc(s[i], d[i]); glColor4f(.9, .7, .2, .5); glRectf(i * 2 + .2, 2.5, i * 2 + 1.8, 6); }
    int e[] = {GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX}; glBlendFunc(GL_ONE, GL_ONE);
    for (int i = 0; i < 5; i++) { glBlendEquation(e[i]); glColor4f(.4, .6, .3, .5); glRectf(i * 2 + .2, .5, i * 2 + 1.8, 2); } glBlendEquation(GL_FUNC_ADD);
    glDisable(GL_BLEND); glColorMask(1, 0, 0, 1); glColor3f(1, 1, 1); glRectf(11, .5, 13, 2); glColorMask(0, 1, 1, 1); glRectf(12, 1, 15, 1.6); glColorMask(1, 1, 1, 1);
}
