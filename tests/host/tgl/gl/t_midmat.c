#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_DEPTH_TEST); }
static float m[4][4] = {{1,0,0,1},{0,1,0,1},{0,0,1,1},{1,1,0,1}};
static void one(int mode, float x) { glPushMatrix(); glTranslatef(x, 0, 0); glNormal3f(.2, .2, 1); glBegin(mode); static const float p[8][2] = {{0,0},{0,1},{.5,0},{.5,1},{1,0},{1,1},{1.5,0},{1.5,1}};
    for (int i = 0; i < 8; i++) { if (i % 3 == 0 || mode == GL_TRIANGLES) glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, m[i % 4]); glVertex2fv(p[mode == GL_QUADS ? (int[]){0,2,3,1,4,6,7,5}[i] : i]); } glEnd(); glPopMatrix(); }
void draw(float t) { glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(6); one(GL_TRIANGLE_STRIP, -3.6); one(GL_QUADS, -1.7); one(GL_QUAD_STRIP, .2); one(GL_TRIANGLES, 2.1);
    glNormal3f(0, 0, 1); glBegin(GL_TRIANGLES); for (int i = 0; i < 4; i++) { glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, m[i]); glVertex2f(i * 1.2 - 2.4, -1.5); glVertex2f(i * 1.2 - 1.6, -1.5); glVertex2f(i * 1.2 - 2, -.6); } glEnd(); }
