#include <GL/glut.h>
#include <stdlib.h>
#include <math.h>

#define N 12
#define BOX 3.0f

typedef struct {
    float pos[3], vel[3], col[3], r;
} Ball;

static Ball balls[N];
static float camAngle = 0.0f;

static float rnd(float a, float b) { return a + (b - a) * rand() / RAND_MAX; }

static void init(void)
{
    for (int i = 0; i < N; i++) {
        balls[i].r = rnd(0.2f, 0.45f);
        for (int k = 0; k < 3; k++) {
            balls[i].pos[k] = rnd(-2.0f, 2.0f);
            balls[i].vel[k] = rnd(-2.5f, 2.5f);
            balls[i].col[k] = rnd(0.2f, 1.0f);
        }
    }
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
}

static void step(float dt)
{
    for (int i = 0; i < N; i++) {
        Ball *b = &balls[i];
        b->vel[1] -= 4.0f * dt;
        for (int k = 0; k < 3; k++) {
            b->pos[k] += b->vel[k] * dt;
            if (b->pos[k] - b->r < -BOX) {
                b->pos[k] = -BOX + b->r;
                b->vel[k] = fabsf(b->vel[k]) * 0.98f;
            } else if (b->pos[k] + b->r > BOX) {
                b->pos[k] = BOX - b->r;
                b->vel[k] = -fabsf(b->vel[k]) * 0.98f;
            }
        }
    }
}

static void display(void)
{
    GLfloat lp[] = {2.0f, 5.0f, 4.0f, 1.0f};

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(10 * sin(camAngle), 3, 10 * cos(camAngle), 0, 0, 0, 0, 1, 0);
    glLightfv(GL_LIGHT0, GL_POSITION, lp);

    glColor3f(0.8f, 0.8f, 0.8f);
    glutWireCube(BOX * 2);

    glEnable(GL_LIGHTING);
    for (int i = 0; i < N; i++) {
        glPushMatrix();
        glTranslatef(balls[i].pos[0], balls[i].pos[1], balls[i].pos[2]);
        glColor3fv(balls[i].col);
        glutSolidSphere(balls[i].r, 20, 20);
        glPopMatrix();
    }
    glDisable(GL_LIGHTING);
    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, (double)w / (h ? h : 1), 0.5, 50.0);
    glMatrixMode(GL_MODELVIEW);
}

static void timer(int v)
{
    step(0.016f);
    camAngle += 0.003f;
    glutPostRedisplay();
    glutTimerFunc(16, timer, 0);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(700, 700);
    glutCreateWindow("Bouncing Balls");
    init();
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutTimerFunc(16, timer, 0);
    glutMainLoop();
    return 0;
}
