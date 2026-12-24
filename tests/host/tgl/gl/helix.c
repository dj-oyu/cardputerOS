#include <GL/gl.h>
#include <GL/glu.h>
#include <math.h>

#define PAIRS 20

static GLUquadric *quad;

void setup(void)
{
    GLfloat amb[]   = {0.15f, 0.15f, 0.15f, 1};
    GLfloat white[] = {0.9f, 0.9f, 0.85f, 1};
    GLfloat blue[]  = {0.3f, 0.4f, 0.9f, 1};
    GLfloat spec[]  = {1, 1, 1, 1};

    quad = gluNewQuadric();
    gluQuadricNormals(quad, GLU_SMOOTH);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_NORMALIZE);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, white);
    glLightfv(GL_LIGHT0, GL_SPECULAR, spec);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, blue);
    glLightfv(GL_LIGHT1, GL_SPECULAR, blue);

    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glMaterialfv(GL_FRONT, GL_SPECULAR, spec);
    glMateriali(GL_FRONT, GL_SHININESS, 64);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, 4.0 / 3.0, 0.5, 60.0);
    glMatrixMode(GL_MODELVIEW);
}

/* cylinder from point a to point b */
static void rod(const float a[3], const float b[3], float radius)
{
    float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    float len = sqrtf(dx * dx + dy * dy + dz * dz);

    glPushMatrix();
    glTranslatef(a[0], a[1], a[2]);
    if (len > 0.0001f)
        glRotatef(acosf(dz / len) * 57.29578f, -dy, dx, 0);
    gluCylinder(quad, radius, radius, len, 10, 1);
    glPopMatrix();
}

static void ball(const float p[3])
{
    glPushMatrix();
    glTranslatef(p[0], p[1], p[2]);
    gluSphere(quad, 0.28, 16, 16);
    glPopMatrix();
}

void draw(float t)
{
    GLfloat p0[] = {5, 5, 8, 1};
    GLfloat p1[] = {-8, -2, 3, 1};
    float prevA[3], prevB[3];

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glLightfv(GL_LIGHT0, GL_POSITION, p0);
    glLightfv(GL_LIGHT1, GL_POSITION, p1);
    glTranslatef(0, 0, -15);
    glRotatef(15, 0, 0, 1);
    glRotatef(t * 40.0f, 0, 1, 0);

    for (int i = 0; i < PAIRS; i++) {
        float ang = i * 0.55f;
        float y = (i - PAIRS / 2.0f) * 0.55f;
        float a[3] = { 1.8f * cosf(ang), y, 1.8f * sinf(ang) };
        float b[3] = { -a[0], y, -a[2] };
        float mid[3] = { 0, y, 0 };

        glColor3f(0.9f, 0.2f, 0.2f); ball(a);
        glColor3f(0.2f, 0.7f, 0.3f); ball(b);
        glColor3f(0.9f, 0.8f, 0.2f); rod(a, mid, 0.08f);
        glColor3f(0.3f, 0.6f, 0.9f); rod(mid, b, 0.08f);

        if (i > 0) {
            glColor3f(0.8f, 0.8f, 0.8f);
            rod(prevA, a, 0.12f);
            rod(prevB, b, 0.12f);
        }
        for (int k = 0; k < 3; k++) {
            prevA[k] = a[k];
            prevB[k] = b[k];
        }
    }
}
