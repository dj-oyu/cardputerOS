#include <GL/glut.h>

static float angle = 0.0f;

static const GLfloat v[8][3] = {
    {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
    {-1,-1, 1}, {1,-1, 1}, {1,1, 1}, {-1,1, 1}
};
static const int faces[6][4] = {
    {0,3,2,1}, {4,5,6,7}, {0,4,7,3},
    {1,2,6,5}, {3,7,6,2}, {0,1,5,4}
};
static const GLfloat colors[6][3] = {
    {1,0,0}, {0,1,0}, {0,0,1}, {1,1,0}, {1,0,1}, {0,1,1}
};

static void display(void)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -6.0f);
    glRotatef(angle, 1.0f, 1.0f, 0.0f);
    glRotatef(angle * 0.5f, 0.0f, 0.0f, 1.0f);

    glBegin(GL_QUADS);
    for (int f = 0; f < 6; f++) {
        glColor3fv(colors[f]);
        for (int i = 0; i < 4; i++)
            glVertex3fv(v[faces[f][i]]);
    }
    glEnd();
    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    if (h == 0) h = 1;
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, (double)w / h, 0.1, 100.0);
    glMatrixMode(GL_MODELVIEW);
}

static void timer(int value)
{
    angle += 1.5f;
    if (angle > 720.0f) angle -= 720.0f;
    glutPostRedisplay();
    glutTimerFunc(16, timer, 0);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(640, 480);
    glutCreateWindow("Spinning Cube");
    glEnable(GL_DEPTH_TEST);
    glClearColor(0.1f, 0.1f, 0.15f, 1.0f);
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutTimerFunc(16, timer, 0);
    glutMainLoop();
    return 0;
}
