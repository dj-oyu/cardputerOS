#include <GL/glut.h>
#include <math.h>

static float day = 0.0f;

static void orbit(float radius)
{
    glDisable(GL_LIGHTING);
    glColor3f(0.3f, 0.3f, 0.3f);
    glBegin(GL_LINE_LOOP);
    for (int i = 0; i < 100; i++) {
        float a = i * 2.0f * 3.14159265f / 100;
        glVertex3f(cosf(a) * radius, 0.0f, sinf(a) * radius);
    }
    glEnd();
    glEnable(GL_LIGHTING);
}

static void planet(float dist, float speed, float size, float r, float g, float b, int moon)
{
    orbit(dist);
    glPushMatrix();
    glRotatef(day * speed, 0, 1, 0);
    glTranslatef(dist, 0, 0);
    glColor3f(r, g, b);
    glutSolidSphere(size, 24, 24);
    if (moon) {
        glRotatef(day * 6.0f, 0, 1, 0);
        glTranslatef(size * 2.5f, 0, 0);
        glColor3f(0.7f, 0.7f, 0.7f);
        glutSolidSphere(size * 0.3f, 12, 12);
    }
    glPopMatrix();
}

static void display(void)
{
    GLfloat lightPos[] = {0, 0, 0, 1};
    GLfloat sunEmit[] = {1.0f, 0.8f, 0.1f, 1.0f};
    GLfloat none[] = {0, 0, 0, 1};

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(0, 9, 14, 0, 0, 0, 0, 1, 0);
    glLightfv(GL_LIGHT0, GL_POSITION, lightPos);

    glMaterialfv(GL_FRONT, GL_EMISSION, sunEmit);
    glColor3f(1.0f, 0.8f, 0.1f);
    glutSolidSphere(1.4, 32, 32);
    glMaterialfv(GL_FRONT, GL_EMISSION, none);

    planet(3.0f, 1.6f, 0.3f, 0.7f, 0.6f, 0.5f, 0);
    planet(5.0f, 1.0f, 0.5f, 0.2f, 0.4f, 0.9f, 1);
    planet(7.0f, 0.6f, 0.4f, 0.9f, 0.3f, 0.1f, 0);
    planet(10.0f, 0.3f, 0.8f, 0.8f, 0.7f, 0.4f, 0);
    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(50.0, (float)w / (h ? h : 1), 1.0, 100.0);
    glMatrixMode(GL_MODELVIEW);
}

static void idle(void)
{
    day = glutGet(GLUT_ELAPSED_TIME) * 0.04f;
    glutPostRedisplay();
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(800, 600);
    glutCreateWindow("Solar System");
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutIdleFunc(idle);
    glutMainLoop();
    return 0;
}
