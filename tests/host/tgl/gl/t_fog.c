#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_DEPTH_TEST); glEnable(GL_FOG); float c[] = {.5, .6, .7, 1}; glFogfv(GL_FOG_COLOR, c); glClearColor(.5, .6, .7, 1); }
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(4); int m[] = {GL_LINEAR, GL_EXP, GL_EXP2}; glFogf(GL_FOG_START, 3); glFogf(GL_FOG_END, 16); glFogf(GL_FOG_DENSITY, .12);
    for (int i = 0; i < 3; i++) { glFogi(GL_FOG_MODE, m[i]); glPushMatrix(); glTranslatef(i * 2.2 - 2.9, 0, 0); glBegin(GL_QUADS); glColor3f(.8, .1, .1); glVertex3f(0, -1, 1); glVertex3f(1.5, -1, 1); glColor3f(.1, .1, .8); glVertex3f(1.5, -1, -20); glVertex3f(0, -1, -20); glEnd();
        glColor3f(1, 1, 0); glBegin(GL_LINES); glVertex3f(.7, .3, 1); glVertex3f(.7, .3, -20); glEnd(); glPopMatrix(); }
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(-4, 4, -2, 2, -10, 20); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glColor3f(.2, 0, 0); glFogi(GL_FOG_MODE, GL_LINEAR);
    for (int i = 0; i < 6; i++) { glBegin(GL_TRIANGLES); glVertex3f(i - 3, 1.2, -i * 3 - 1); glVertex3f(i - 2.2, 1.2, -i * 3 - 1); glVertex3f(i - 2.6, 1.9, -i * 3 - 1); glEnd(); }
}
