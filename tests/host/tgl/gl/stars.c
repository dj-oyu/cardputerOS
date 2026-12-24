#include <GL/glut.h>
#include <stdlib.h>

#define NUM_STARS 2000

static float stars[NUM_STARS][3];
static float speed = 0.4f;

static void resetStar(int i, float z)
{
    stars[i][0] = (rand() % 2000 - 1000) / 10.0f;
    stars[i][1] = (rand() % 2000 - 1000) / 10.0f;
    stars[i][2] = z;
}

static void display(void)
{
    glClear(GL_COLOR_BUFFER_BIT);
    glLoadIdentity();

    /* draw in several size buckets so near stars look bigger */
    for (int bucket = 0; bucket < 3; bucket++) {
        glPointSize(1.0f + bucket);
        glBegin(GL_POINTS);
        for (int i = 0; i < NUM_STARS; i++) {
            float depth = -stars[i][2];
            int b = depth < 60 ? 2 : depth < 130 ? 1 : 0;
            if (b != bucket) continue;
            float c = 1.0f - depth / 220.0f;
            glColor3f(c, c, c);
            glVertex3fv(stars[i]);
        }
        glEnd();
    }
    glutSwapBuffers();
}

static void update(int v)
{
    for (int i = 0; i < NUM_STARS; i++) {
        stars[i][2] += speed * 2.0f;
        if (stars[i][2] > -1.0f)
            resetStar(i, -200.0f);
    }
    glutPostRedisplay();
    glutTimerFunc(16, update, 0);
}

static void special(int key, int x, int y)
{
    if (key == GLUT_KEY_UP) speed += 0.1f;
    if (key == GLUT_KEY_DOWN && speed > 0.1f) speed -= 0.1f;
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60.0, (double)w / (h ? h : 1), 1.0, 250.0);
    glMatrixMode(GL_MODELVIEW);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB);
    glutInitWindowSize(800, 600);
    glutCreateWindow("Starfield");
    for (int i = 0; i < NUM_STARS; i++)
        resetStar(i, -(float)(rand() % 200) - 1.0f);
    glClearColor(0, 0, 0.02f, 1);
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutSpecialFunc(special);
    glutTimerFunc(16, update, 0);
    glutMainLoop();
    return 0;
}
