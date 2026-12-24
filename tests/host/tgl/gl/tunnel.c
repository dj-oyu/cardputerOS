#include <GL/gl.h>
#include <GL/glu.h>
#include <math.h>

#define SEGMENTS 24
#define SIDES 16
#define SEG_LEN 2.0f

void setup(void)
{
    GLfloat fogColor[] = {0.05f, 0.05f, 0.1f, 1.0f};

    glClearColor(fogColor[0], fogColor[1], fogColor[2], 1.0f);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogfv(GL_FOG_COLOR, fogColor);
    glFogf(GL_FOG_START, 2.0f);
    glFogf(GL_FOG_END, 36.0f);
    glHint(GL_FOG_HINT, GL_NICEST);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(70.0, 4.0 / 3.0, 0.1, 60.0);
    glMatrixMode(GL_MODELVIEW);
}

void draw(float t)
{
    float offset = fmodf(t * 6.0f, SEG_LEN * 2);
    int i, j;

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glRotatef(sinf(t * 0.5f) * 20.0f, 0, 0, 1);
    glTranslatef(0, 0, offset);

    for (i = -2; i < SEGMENTS; i++) {
        float z0 = -i * SEG_LEN;
        float z1 = z0 - SEG_LEN;
        glBegin(GL_QUADS);
        for (j = 0; j < SIDES; j++) {
            float a0 = j * 6.2831853f / SIDES;
            float a1 = (j + 1) * 6.2831853f / SIDES;
            if ((i + j) & 1)
                glColor3f(0.9f, 0.5f, 0.2f);
            else
                glColor3f(0.2f, 0.4f, 0.8f);
            glVertex3f(2 * cosf(a0), 2 * sinf(a0), z0);
            glVertex3f(2 * cosf(a1), 2 * sinf(a1), z0);
            glVertex3f(2 * cosf(a1), 2 * sinf(a1), z1);
            glVertex3f(2 * cosf(a0), 2 * sinf(a0), z1);
        }
        glEnd();
    }
}
