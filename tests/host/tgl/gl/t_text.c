#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
static void say(void *f, const char *s) { while (*s) glutBitmapCharacter(f, *s++); }
void setup(void) { glClearColor(0, .1, .2, 1); }
void draw(float t) { glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluOrtho2D(0, 320, 0, 170); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glColor3f(1, 1, 0); glRasterPos2f(10, 150); say(GLUT_BITMAP_HELVETICA_18, "Hello, OpenGL! gjpqy"); glColor3f(0, 1, 1); glRasterPos2f(10, 130); say(GLUT_BITMAP_8_BY_13, "FPS: 60.0 (small)");
    glColor3f(1, .6, .6); glPushMatrix(); glTranslatef(10, 80, 0); glScalef(.2, .2, 1); const char *s = "Stroke Rg&"; while (*s) glutStrokeCharacter(GLUT_STROKE_ROMAN, *s++); glPopMatrix(); glLineWidth(3); glPushMatrix(); glTranslatef(10, 30, 0); glScalef(.3, .3, 1); s = "BIG 0189"; while (*s) glutStrokeCharacter(GLUT_STROKE_MONO_ROMAN, *s++); glPopMatrix(); glLineWidth(1); glRasterPos2f(-5, 10); say(GLUT_BITMAP_9_BY_15, "outside: not drawn"); }
