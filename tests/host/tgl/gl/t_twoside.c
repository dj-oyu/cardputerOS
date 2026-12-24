#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_DEPTH_TEST); glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glClearColor(.1, .1, .1, 1); }
static void open(float x) { glPushMatrix(); glTranslatef(x, 0, 0); glRotatef(40, 1, 0, 0); GLUquadric *q = gluNewQuadric(); gluCylinder(q, .9, .6, 1.4, 20, 3); gluDeleteQuadric(q); glPopMatrix(); }
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(7);
    float a[] = {.9, .3, .2, 1}, b[] = {.2, .4, .9, 1};
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, a); glMaterialfv(GL_BACK, GL_AMBIENT_AND_DIFFUSE, b);
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, 1); open(-2.4); glFrontFace(GL_CW); open(-.8); glFrontFace(GL_CCW);
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, 0); open(.8);
    glEnable(GL_CULL_FACE); glCullFace(GL_FRONT); open(2.4); glDisable(GL_CULL_FACE);
}
