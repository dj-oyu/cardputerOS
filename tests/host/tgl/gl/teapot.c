#include <GL/glut.h>
#include <stdlib.h>

static float spin = 0.0f;
static int showTorus = 0;

static void initLighting(void)
{
    GLfloat ambient[]  = {0.2f, 0.2f, 0.2f, 1.0f};
    GLfloat diffuse[]  = {0.9f, 0.9f, 0.9f, 1.0f};
    GLfloat specular[] = {1.0f, 1.0f, 1.0f, 1.0f};

    glLightfv(GL_LIGHT0, GL_AMBIENT, ambient);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, diffuse);
    glLightfv(GL_LIGHT0, GL_SPECULAR, specular);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_NORMALIZE);
    glShadeModel(GL_SMOOTH);
}

static void setGold(void)
{
    GLfloat amb[]  = {0.247f, 0.199f, 0.074f, 1.0f};
    GLfloat diff[] = {0.751f, 0.606f, 0.226f, 1.0f};
    GLfloat spec[] = {0.628f, 0.555f, 0.366f, 1.0f};
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, amb);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, diff);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 51.2f);
}

static void display(void)
{
    GLfloat pos[] = {3.0f, 4.0f, 5.0f, 0.0f};

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    gluLookAt(0, 2, 5, 0, 0, 0, 0, 1, 0);
    glRotatef(spin, 0, 1, 0);
    setGold();
    if (showTorus)
        glutSolidTorus(0.4, 1.1, 32, 48);
    else
        glutSolidTeapot(1.2);
    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(40.0, h ? (double)w / h : 1.0, 1.0, 50.0);
    glMatrixMode(GL_MODELVIEW);
}

static void keyboard(unsigned char key, int x, int y)
{
    if (key == ' ') showTorus = !showTorus;
    if (key == 27) exit(0);
}

static void idle(void)
{
    spin += 0.4f;
    glutPostRedisplay();
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(600, 600);
    glutCreateWindow("Lit Teapot (space: torus)");
    initLighting();
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutKeyboardFunc(keyboard);
    glutIdleFunc(idle);
    glutMainLoop();
    return 0;
}
