#include <GL/gl.h>
#include <GL/glu.h>

static const GLfloat verts[] = {
     0,  1.2f,  0,    1, 0, 0,    0, 0,  1,   -1, 0, 0,    0, 0, -1,    0, -1.2f, 0
};
static const GLfloat cols[] = {
     1, 0.3f, 0.3f,   0.3f, 1, 0.3f,   0.3f, 0.3f, 1,
     1, 1, 0.3f,      1, 0.3f, 1,      0.3f, 1, 1
};
static const GLubyte idx[] = {
    0, 2, 1,  0, 1, 4,  0, 4, 3,  0, 3, 2,
    5, 1, 2,  5, 4, 1,  5, 3, 4,  5, 2, 3
};

static GLuint model;

void setup(void)
{
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glClearColor(0.12f, 0.12f, 0.12f, 1.0f);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, 4.0 / 3.0, 0.1, 100.0);
    glMatrixMode(GL_MODELVIEW);

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, verts);
    glColorPointer(3, GL_FLOAT, 0, cols);

    model = glGenLists(1);
    glNewList(model, GL_COMPILE);
    glDrawElements(GL_TRIANGLES, sizeof(idx), GL_UNSIGNED_BYTE, idx);
    glEndList();

    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

void draw(float t)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -7);
    glRotatef(20, 1, 0, 0);

    glPushMatrix();
    glRotatef(t * 60.0f, 0, 1, 0);
    glCallList(model);
    glPopMatrix();

    for (int i = 0; i < 6; i++) {
        glPushMatrix();
        glRotatef(t * 25.0f + i * 60.0f, 0, 1, 0);
        glTranslatef(2.5f, 0, 0);
        glRotatef(t * 120.0f, 1, 1, 0);
        glScalef(0.35f, 0.35f, 0.35f);
        glCallList(model);
        glPopMatrix();
    }
}
