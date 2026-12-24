#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_DEPTH_TEST); glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_NORMALIZE); glEnable(GL_LIGHT1); glEnable(GL_LIGHT2); }
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(8);
    float p0[] = {3, 3, 3, 1}, c0[] = {1, .5, .2, 1}, p1[] = {-4, 1, 2, 0}, c1[] = {.1, .2, .9, 1}, p2[] = {0, 5, 0, 1}, d2[] = {0, -1, 0}, w[] = {1, 1, 1, 1};
    glLightfv(GL_LIGHT0, GL_POSITION, p0); glLightfv(GL_LIGHT0, GL_DIFFUSE, c0); glLightfv(GL_LIGHT0, GL_SPECULAR, w);
    glLightf(GL_LIGHT0, GL_LINEAR_ATTENUATION, .1); glLightf(GL_LIGHT0, GL_QUADRATIC_ATTENUATION, .02);
    glLightfv(GL_LIGHT1, GL_POSITION, p1); glLightfv(GL_LIGHT1, GL_DIFFUSE, c1);
    glLightfv(GL_LIGHT2, GL_POSITION, p2); glLightfv(GL_LIGHT2, GL_SPOT_DIRECTION, d2); glLightf(GL_LIGHT2, GL_SPOT_CUTOFF, 25); glLightf(GL_LIGHT2, GL_SPOT_EXPONENT, 4); glLightfv(GL_LIGHT2, GL_DIFFUSE, w);
    glLightModeli(GL_LIGHT_MODEL_LOCAL_VIEWER, 1);
    float g[] = {.7, .7, .7, 1}, e[] = {.1, 0, .1, 1};
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, g); glMaterialfv(GL_FRONT, GL_SPECULAR, w); glMaterialf(GL_FRONT, GL_SHININESS, 40); glMaterialfv(GL_FRONT, GL_EMISSION, e);
    glPushMatrix(); glTranslatef(-2, 0, 0); glutSolidSphere(1.2, 24, 24); glPopMatrix();
    glPushMatrix(); glTranslatef(2, 0, 0); glRotatef(60, 1, 0, 0); glScalef(1, 2, .5); glutSolidTorus(.4, .9, 16, 24); glPopMatrix();
    glNormal3f(0, 1, 0); glBegin(GL_QUADS);
    for (int i = -8; i < 8; i++) for (int j = -8; j < 8; j++) { glVertex3f(i * .5, -1.4, j * .5); glVertex3f(i * .5, -1.4, j * .5 + .5); glVertex3f(i * .5 + .5, -1.4, j * .5 + .5); glVertex3f(i * .5 + .5, -1.4, j * .5); }
    glEnd();
}
