#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
static unsigned char p[16][16]; static GLuint id;
void setup(void) { for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) p[y][x] = (x + y) % 5 * 50 + 30; glGenTextures(1, &id); glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 16, 16, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, p); glEnable(GL_DEPTH_TEST); glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_COLOR_MATERIAL); }
void draw(float t) { glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(7); glEnable(GL_TEXTURE_2D); glEnable(GL_TEXTURE_GEN_S); glEnable(GL_TEXTURE_GEN_T); int m[] = {GL_SPHERE_MAP, GL_OBJECT_LINEAR, GL_EYE_LINEAR}; float ps[] = {1, 0, 0, .1}, pt[] = {0, .7, .7, 0};
    glTexGenfv(GL_S, GL_EYE_PLANE, ps); glTexGenfv(GL_T, GL_EYE_PLANE, pt); glTexGenfv(GL_S, GL_OBJECT_PLANE, ps); glTexGenfv(GL_T, GL_OBJECT_PLANE, pt);
    for (int i = 0; i < 3; i++) { glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, m[i]); glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, m[i]); glColor3f(1, 1 - i * .3, .6); glPushMatrix(); glTranslatef(i * 2.4 - 2.4, 0, 0); glRotatef(35, 1, 1, 0); glutSolidTorus(.35, .75, 20, 30); glPopMatrix(); }
    glDisable(GL_TEXTURE_GEN_S); glDisable(GL_TEXTURE_GEN_T); glMatrixMode(GL_TEXTURE); glLoadIdentity(); glScalef(2, 2, 1); glRotatef(30, 0, 0, 1); glMatrixMode(GL_MODELVIEW); GLUquadric *q = gluNewQuadric(); gluQuadricTexture(q, GL_TRUE); glPushMatrix(); glTranslatef(0, 1.7, 0); gluSphere(q, .6, 20, 20); glTranslatef(1.5, 0, 0); gluDisk(q, .2, .6, 20, 3); glPopMatrix(); glMatrixMode(GL_TEXTURE); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); }
