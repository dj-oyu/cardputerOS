#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
static GLuint l; static GLfloat v[] = {0,0,0, 1,0,0, 1,1,0, 0,1,0}; static GLubyte c[] = {255,0,0, 0,255,0, 0,0,255, 255,255,0}; static GLushort ix[] = {0,1,2, 0,2,3}; struct vt { short p[3]; float n[3]; unsigned char c[4]; };
static struct vt a[3] = {{{0,0,0},{0,0,1},{255,128,0,255}},{{1,0,0},{0,.7,.7},{0,128,255,255}},{{0,1,0},{.7,0,.7},{128,255,0,255}}};
void setup(void) {
    l = glGenLists(3); glNewList(l, GL_COMPILE); glBegin(GL_TRIANGLES); glColor3f(1, .5, 0); glVertex2f(0, 0); glVertex2f(.8, 0); glVertex2f(.4, .8); glEnd(); glEndList();
    glNewList(l + 1, GL_COMPILE); for (int i = 0; i < 5; i++) { glPushMatrix(); glRotatef(i * 72, 0, 0, 1); glTranslatef(.4, 0, 0); glCallList(l); glPopMatrix(); } glEndList();
    glNewList(l + 2, GL_COMPILE); glPushAttrib(GL_ALL_ATTRIB_BITS); glDisable(GL_LIGHTING); glLineWidth(3); glColor3f(1, 1, 1); glutWireSphere(.8, 8, 6); glPopAttrib(); glEndList();
}
void draw(float t) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(7); glPushMatrix(); glTranslatef(-2.5, 0, 0); glCallList(l + 1); glPopMatrix(); glPushMatrix(); glTranslatef(0, 1.4, 0); glCallList(l + 2); glPopMatrix(); glutWireCube(.6);
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_COLOR_ARRAY); glVertexPointer(3, GL_FLOAT, 0, v); glColorPointer(3, GL_UNSIGNED_BYTE, 0, c); glPushMatrix(); glTranslatef(1, -.5, 0); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, ix); glTranslatef(1.2, 0, 0); glDrawArrays(GL_LINE_LOOP, 0, 4); glPopMatrix();
    glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_COLOR_MATERIAL); glEnableClientState(GL_NORMAL_ARRAY); glVertexPointer(3, GL_SHORT, sizeof(struct vt), a[0].p); glNormalPointer(GL_FLOAT, sizeof(struct vt), a[0].n); glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct vt), a[0].c); glTranslatef(1, .8, 0); glDrawArrays(GL_TRIANGLES, 0, 3); glDisable(GL_LIGHTING); glDisable(GL_COLOR_MATERIAL);
    glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_NORMAL_ARRAY);
}
