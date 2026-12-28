#include <GL/glut.h>
#include <stdlib.h>

#define MAX_PARTICLES 1500

typedef struct {
    float x, y, z;
    float vx, vy, vz;
    float r, g, b;
    float life;
} Particle;

static Particle p[MAX_PARTICLES];

static float frand(void) { return rand() / (float)RAND_MAX; }

static void respawn(Particle *q)
{
    q->x = q->y = q->z = 0.0f;
    q->vx = (frand() - 0.5f) * 1.5f;
    q->vy = 4.0f + frand() * 2.0f;
    q->vz = (frand() - 0.5f) * 1.5f;
    q->r = 0.3f;
    q->g = 0.5f + frand() * 0.4f;
    q->b = 1.0f;
    q->life = 1.0f;
}

static void update(int value)
{
    const float dt = 0.016f;
    for (int i = 0; i < MAX_PARTICLES; i++) {
        Particle *q = &p[i];
        q->vy -= 6.0f * dt;
        q->x += q->vx * dt;
        q->y += q->vy * dt;
        q->z += q->vz * dt;
        q->life -= dt * 0.6f;
        if (q->life <= 0.0f || q->y < 0.0f)
            respawn(q);
    }
    glutPostRedisplay();
    glutTimerFunc(16, update, 0);
}

static void display(void)
{
    glClear(GL_COLOR_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(0, 2, 6, 0, 1.2, 0, 0, 1, 0);

    glBegin(GL_POINTS);
    for (int i = 0; i < MAX_PARTICLES; i++) {
        glColor4f(p[i].r, p[i].g, p[i].b, p[i].life);
        glVertex3f(p[i].x, p[i].y, p[i].z);
    }
    glEnd();
    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(50.0, (double)w / (h ? h : 1), 0.1, 100.0);
    glMatrixMode(GL_MODELVIEW);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGBA);
    glutInitWindowSize(640, 480);
    glutCreateWindow("Particle Fountain");

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glEnable(GL_POINT_SMOOTH);
    glPointSize(4.0f);

    for (int i = 0; i < MAX_PARTICLES; i++) {
        respawn(&p[i]);
        p[i].life = frand();
    }
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutTimerFunc(16, update, 0);
    glutMainLoop();
    return 0;
}
