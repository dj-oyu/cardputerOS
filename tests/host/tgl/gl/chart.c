#include <GL/gl.h>
#include <math.h>

#define W 320
#define H 240

void setup(void)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

static void circle(GLenum mode, float cx, float cy, float r)
{
    glBegin(mode);
    for (int i = 0; i < 48; i++) {
        float a = i * 6.2831853f / 48;
        glVertex2f(cx + r * cosf(a), cy + r * sinf(a));
    }
    glEnd();
}

static void hand(float cx, float cy, float turn, float len, float width)
{
    float a = turn * 6.2831853f;
    glLineWidth(width);
    glBegin(GL_LINES);
    glVertex2f(cx, cy);
    glVertex2f(cx + len * sinf(a), cy - len * cosf(a));
    glEnd();
}

void draw(float t)
{
    glClearColor(0.05f, 0.07f, 0.1f, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    /* translucent panel */
    glColor4f(1, 1, 1, 0.08f);
    glRecti(10, 30, 190, 220);

    /* bar chart */
    for (int i = 0; i < 6; i++) {
        float h = 80 + 60 * sinf(t * 1.3f + i * 0.9f);
        float x = 22 + i * 28;
        glBegin(GL_QUADS);
        glColor3f(0.1f, 0.5f, 0.9f);
        glVertex2f(x, 210);
        glVertex2f(x + 20, 210);
        glColor3f(0.3f, 0.95f, 0.8f);
        glVertex2f(x + 20, 210 - h);
        glVertex2f(x, 210 - h);
        glEnd();
    }
    glColor3f(0.8f, 0.8f, 0.8f);
    glLineWidth(1);
    glBegin(GL_LINE_STRIP);
    glVertex2f(16, 40);
    glVertex2f(16, 210);
    glVertex2f(186, 210);
    glEnd();

    /* clock */
    glColor4f(0.2f, 0.25f, 0.35f, 0.9f);
    circle(GL_POLYGON, 255, 90, 52);
    glColor3f(1, 1, 1);
    glLineWidth(2);
    circle(GL_LINE_LOOP, 255, 90, 52);
    for (int i = 0; i < 12; i++) {
        float a = i * 6.2831853f / 12;
        glBegin(GL_LINES);
        glVertex2f(255 + 44 * cosf(a), 90 + 44 * sinf(a));
        glVertex2f(255 + 50 * cosf(a), 90 + 50 * sinf(a));
        glEnd();
    }
    hand(255, 90, t / 43200.0f, 26, 4);
    hand(255, 90, t / 3600.0f, 38, 3);
    glColor3f(1, 0.3f, 0.3f);
    hand(255, 90, t / 60.0f, 46, 1);
    glPointSize(6);
    glBegin(GL_POINTS);
    glVertex2f(255, 90);
    glEnd();
}
