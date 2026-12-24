#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
static float v[3][3] = {{-1,-.8,0},{1,-.8,0},{0,1,0}};
void setup(void) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glClearColor(1, 1, 1, 1); glEnable(GL_DEPTH_TEST); }
void draw(float t) { glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(5); glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glColor4f(.2, .2, .2, 1); glutSolidCube(.8); glDepthMask(GL_FALSE);
    for (int i = 0; i < 6; i++) { glPushMatrix(); glRotatef(i * 60 + 10, 0, 1, 0); glTranslatef(0, 0, 1); glBegin(GL_TRIANGLES); for (int k = 0; k < 3; k++) { glColor4f(k == 0, k == 1, k == 2, k / 2.0 * .8 + .2); glVertex3fv(v[k]); } glEnd(); glPopMatrix(); } glDepthMask(GL_TRUE);
    glDisable(GL_DEPTH_TEST); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glColor4f(0, 0, 0, .4); glRectf(-1, -1, 1, -.7); glColor4f(1, 0, 0, .5); glEnable(GL_POINT_SMOOTH); glDisable(GL_POINT_SMOOTH); glPointSize(9); glBegin(GL_POINTS); for (int i = 0; i < 9; i++) glVertex2f(i / 5.0 - .8, .8); glEnd(); glLineWidth(5); glBegin(GL_LINES); glVertex2f(-.9, .6); glVertex2f(.9, .7); glEnd(); glLineWidth(1); }
