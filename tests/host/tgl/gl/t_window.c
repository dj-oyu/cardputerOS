#include <GL/glut.h>
/* no reshape function: a square window of 500 x 500 */
static void display(void) { glClear(GL_COLOR_BUFFER_BIT); glColor3f(1, .6, 0); glutSolidSphere(.6, 30, 4); glColor3f(1, 1, 1); glBegin(GL_LINE_LOOP); glVertex2f(-.98, -.98); glVertex2f(.98, -.98); glVertex2f(.98, .98); glVertex2f(-.98, .98); glEnd(); glutSwapBuffers(); }
int main(int argc, char **argv) { glutInit(&argc, argv); glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB); glutInitWindowSize(500, 500); glutCreateWindow("w"); glClearColor(0, .2, .1, 1); glutDisplayFunc(display); glutMainLoop(); return 0; }
