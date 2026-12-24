#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
void setup(void) { glEnable(GL_DEPTH_TEST); glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_NORMALIZE); glEnable(GL_CULL_FACE); float p[] = {1, 2, 3, 0}; glLightfv(GL_LIGHT0, GL_POSITION, p); glEnable(GL_COLOR_MATERIAL); glClearColor(.15, .15, .2, 1); }
static int k; static void at(void) { glPopMatrix(); glPushMatrix(); glTranslatef(k % 7 * 1.9 - 5.7, 2.2 - k / 7 * 2.1, 0); glRotatef(-50, 1, .2, 0); glColor3f(.6 + .4 * sin(k), .6 + .4 * sin(k + 2), .6 + .4 * sin(k + 4)); k++; }
void draw(float t) { k = 0; glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(9.5); glPushMatrix(); GLUquadric *q = gluNewQuadric();
    at(); glutSolidCube(1); at(); glutSolidSphere(.7, 16, 12); at(); glutSolidCone(.6, 1.2, 16, 4); at(); glutSolidTorus(.2, .5, 12, 20); at(); glutSolidTetrahedron(); at(); glutSolidOctahedron(); at(); glScalef(.45, .45, .45); glutSolidDodecahedron();
    at(); glScalef(.8, .8, .8); glutSolidIcosahedron(); at(); glRotatef(70, 1, 0, 0); glutSolidTeapot(.6); at(); glutSolidCylinder(.5, 1, 16, 2); at(); gluCylinder(q, .6, .2, 1, 16, 4); at(); gluDisk(q, .3, .7, 20, 2); at(); gluPartialDisk(q, .2, .7, 16, 2, 30, 250); at(); gluQuadricNormals(q, GLU_FLAT); gluSphere(q, .7, 10, 8);
    at(); glutWireTeapot(.6); at(); glutWireIcosahedron(); at(); glutWireCone(.6, 1.2, 12, 4); at(); glutWireTorus(.2, .5, 8, 14); at(); gluQuadricDrawStyle(q, GLU_LINE); gluDisk(q, .2, .7, 16, 3); at(); gluQuadricDrawStyle(q, GLU_SILHOUETTE); gluCylinder(q, .5, .5, 1, 8, 4); at(); gluQuadricDrawStyle(q, GLU_POINT); gluSphere(q, .7, 16, 12); glPopMatrix(); }
