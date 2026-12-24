#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 320, 0, 170, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    for (int w = 1; w <= 6; w++) { glLineWidth(w); glColor3f(1, 1 - w / 7.0, w / 6.0); glBegin(GL_LINES); glVertex2f(10.5, w * 12 + .5); glVertex2f(100.5, w * 12 + 20.5); glVertex2f(w * 14 + 100.5, 5.5); glVertex2f(w * 14 + 110.5, 80.5); glEnd(); }
    glEnable(GL_LINE_STIPPLE); glLineWidth(2); int pat[] = {0x00FF, 0x0F0F, 0x5555, 0x1C47, 0xAAAA};
    for (int i = 0; i < 5; i++) { glLineStipple(i % 3 + 1, pat[i]); glColor3f(0, 1, i / 4.0); glBegin(GL_LINES); glVertex2f(10.5, 100.5 + i * 12); glVertex2f(150.5, 100.5 + i * 12); glEnd(); }
    glDisable(GL_LINE_STIPPLE);
    for (int s = 1; s < 9; s++) { glPointSize(s); glColor3f(1, s / 8.0, 0); glBegin(GL_POINTS); glVertex2f(200 + s * 12, 20); glVertex2f(200.5 + s * 12, 40.5); glVertex2f(200.3 + s * 12, 60.7); glEnd(); }
    glEnable(GL_POINT_SMOOTH); glDisable(GL_POINT_SMOOTH);
    cam(3); glColor3f(1, 1, 1); glLineWidth(1); glTranslatef(1.2, .6, 0); glRotatef(30, 1, 1, 0); glutWireCube(.8);
}
