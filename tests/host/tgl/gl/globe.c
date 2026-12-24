#include <GL/gl.h>
#include <GL/glu.h>
#include <math.h>

#define PI 3.14159265f

void setup(void)
{
    glClearColor(0.0f, 0.0f, 0.08f, 1.0f);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LINE_SMOOTH);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, 4.0 / 3.0, 0.1, 20.0);
    glMatrixMode(GL_MODELVIEW);
}

static void point(float lat, float lon)
{
    glVertex3f(cosf(lat) * cosf(lon), sinf(lat), cosf(lat) * sinf(lon));
}

void draw(float t)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -3.2f);
    glRotatef(23.4f, 0, 0, 1);
    glRotatef(t * 30.0f, 0, 1, 0);

    glLineWidth(1.0f);
    glColor4f(0.2f, 0.8f, 1.0f, 0.8f);

    /* parallels */
    for (int i = -75; i <= 75; i += 15) {
        float lat = i * PI / 180.0f;
        glBegin(GL_LINE_LOOP);
        for (int j = 0; j < 72; j++)
            point(lat, j * 2 * PI / 72);
        glEnd();
    }
    /* meridians */
    for (int j = 0; j < 24; j++) {
        float lon = j * 2 * PI / 24;
        glBegin(GL_LINE_STRIP);
        for (int i = -36; i <= 36; i++)
            point(i * PI / 72.0f, lon);
        glEnd();
    }
    /* equator and axis */
    glLineWidth(3.0f);
    glColor3f(1.0f, 0.8f, 0.2f);
    glBegin(GL_LINE_LOOP);
    for (int j = 0; j < 72; j++)
        point(0.0f, j * 2 * PI / 72);
    glEnd();
    glBegin(GL_LINES);
    glVertex3f(0, -1.3f, 0);
    glVertex3f(0, 1.3f, 0);
    glEnd();
}
