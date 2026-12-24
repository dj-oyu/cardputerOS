#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_DEPTH_TEST); glClearColor(0, 0, .2, 1); }
static void shape(void) {
    glBegin(GL_POLYGON); for (int i = 0; i < 7; i++) { glColor3f(i / 6.0, 1 - i / 6.0, .5); glVertex2f(cos(i * 6.2832 / 7), sin(i * 6.2832 / 7)); } glEnd();
}
static void strip(void) { glBegin(GL_QUAD_STRIP); for (int i = 0; i < 5; i++) { glColor3f(1, i / 4.0, 0); glVertex2f(i * .5 - 1, -.4); glColor3f(0, i / 4.0, 1); glVertex2f(i * .5 - 1, .4); } glEnd(); }
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(9); glPointSize(4);
    int m[] = {GL_FILL, GL_LINE, GL_POINT};
    for (int i = 0; i < 3; i++) {
        glPolygonMode(GL_FRONT_AND_BACK, m[i]);
        glPushMatrix(); glTranslatef(i * 2.6 - 4, 1.4, 0); shape(); glPopMatrix();
        glPushMatrix(); glTranslatef(i * 2.6 - 4, -1.4, 0); glRotatef(20, 0, 1, 0); strip(); glPopMatrix();
    }
    glPolygonMode(GL_FRONT, GL_FILL); glPolygonMode(GL_BACK, GL_LINE);
    glPushMatrix(); glTranslatef(3.8, 1.4, 0); shape(); glPopMatrix();
    glPushMatrix(); glTranslatef(3.8, -1.4, 0); glRotatef(180, 0, 1, 0); shape(); glPopMatrix();
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}
