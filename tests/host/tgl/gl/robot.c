#include <GL/glut.h>
#include <stdio.h>
#include <stdlib.h>

static float base = 0, shoulder = 30, elbow = 45, wrist = 0, grip = 0.3f;

static void box(float sx, float sy, float sz)
{
    glPushMatrix();
    glScalef(sx, sy, sz);
    glutSolidCube(1.0);
    glPopMatrix();
}

static void drawText(const char *s)
{
    glDisable(GL_LIGHTING);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    gluOrtho2D(0, 640, 0, 480);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glColor3f(1, 1, 1);
    glRasterPos2i(10, 10);
    while (*s)
        glutBitmapCharacter(GLUT_BITMAP_HELVETICA_12, *s++);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_LIGHTING);
}

static void display(void)
{
    char info[128];

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(4, 4, 8, 0, 2, 0, 0, 1, 0);

    glColor3f(0.4f, 0.4f, 0.45f);
    box(2.0f, 0.4f, 2.0f);
    glRotatef(base, 0, 1, 0);
    glTranslatef(0, 0.2f, 0);
    glRotatef(shoulder, 0, 0, 1);
    glTranslatef(0, 1.0f, 0);
    glColor3f(0.9f, 0.5f, 0.1f);
    box(0.5f, 2.0f, 0.5f);
    glTranslatef(0, 1.0f, 0);
    glRotatef(elbow, 0, 0, 1);
    glTranslatef(0, 0.75f, 0);
    glColor3f(0.9f, 0.7f, 0.1f);
    box(0.4f, 1.5f, 0.4f);
    glTranslatef(0, 0.75f, 0);
    glRotatef(wrist, 0, 1, 0);
    glColor3f(0.7f, 0.7f, 0.7f);
    box(0.8f, 0.2f, 0.4f);
    for (int s = -1; s <= 1; s += 2) {
        glPushMatrix();
        glTranslatef(s * grip, 0.35f, 0);
        box(0.12f, 0.5f, 0.3f);
        glPopMatrix();
    }

    snprintf(info, sizeof info, "a/d base  w/s shoulder  i/k elbow  j/l wrist  o/p grip   (%.0f %.0f %.0f)",
             base, shoulder, elbow);
    drawText(info);
    glutSwapBuffers();
}

static void keyboard(unsigned char key, int x, int y)
{
    switch (key) {
    case 'a': base -= 5; break;
    case 'd': base += 5; break;
    case 'w': if (shoulder > -90) shoulder -= 5; break;
    case 's': if (shoulder < 90) shoulder += 5; break;
    case 'i': if (elbow > -135) elbow -= 5; break;
    case 'k': if (elbow < 135) elbow += 5; break;
    case 'j': wrist -= 5; break;
    case 'l': wrist += 5; break;
    case 'o': if (grip < 0.35f) grip += 0.03f; break;
    case 'p': if (grip > 0.08f) grip -= 0.03f; break;
    case 27: exit(0);
    }
    glutPostRedisplay();
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, (double)w / (h ? h : 1), 0.5, 50.0);
    glMatrixMode(GL_MODELVIEW);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(640, 480);
    glutCreateWindow("Robot Arm");
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glEnable(GL_NORMALIZE);
    glutDisplayFunc(display);
    glutKeyboardFunc(keyboard);
    glutReshapeFunc(reshape);
    glutMainLoop();
    return 0;
}
