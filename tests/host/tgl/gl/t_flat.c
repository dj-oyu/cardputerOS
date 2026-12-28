#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glShadeModel(GL_FLAT); }
static float C[8][3] = {{1,0,0},{0,1,0},{0,0,1},{1,1,0},{0,1,1},{1,0,1},{1,1,1},{.5,.5,.5}};
static void run(int mode, float x, float y) {
    static const float P[8][2] = {{0,0},{0,1},{1,0},{1,1},{2,0},{2,1},{3,0},{3,1}};
    static const float R[8][2] = {{0,0},{1,-.2},{2,0},{2.6,.4},{2.4,.9},{1.6,1.1},{.8,1.05},{0,.8}};
    int ring = mode == GL_TRIANGLE_FAN || mode == GL_POLYGON || mode == GL_LINE_LOOP;
    static const int Q[8] = {0,2,3,1,4,6,7,5};
    glBegin(mode);
    for (int i = 0; i < 8; i++) { glColor3fv(C[i]); const float *p = ring ? R[i] : mode == GL_QUADS ? P[Q[i]] : P[i]; glVertex2f(x + p[0], y + p[1]); }
    glEnd();
}
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT); glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluOrtho2D(0, 16, 0, 8.5); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glLineWidth(3); glPointSize(7);
    run(GL_TRIANGLES, .5, .5); run(GL_TRIANGLE_STRIP, 4.5, .5); run(GL_TRIANGLE_FAN, 8.5, .5); run(GL_QUADS, 12.5, .5);
    run(GL_QUAD_STRIP, .5, 3); run(GL_POLYGON, 4.5, 3); run(GL_LINES, 8.5, 3); run(GL_LINE_STRIP, 12.5, 3);
    run(GL_LINE_LOOP, .5, 6); run(GL_POINTS, 4.5, 6); glShadeModel(GL_SMOOTH); run(GL_LINE_LOOP, 8.5, 6); run(GL_POLYGON, 12.5, 6); glShadeModel(GL_FLAT);
}
