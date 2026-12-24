#include <GL/glut.h>
#include <math.h>

#define PI 3.14159265f

static GLuint gear1, gear2, gear3;
static float angle = 0.0f;

static void gear(float inner, float outer, float width, int teeth, float depth)
{
    float r0 = inner, r1 = outer - depth / 2, r2 = outer + depth / 2;
    float da = 2 * PI / teeth / 4;
    float hw = width * 0.5f;

    glShadeModel(GL_FLAT);
    for (int side = -1; side <= 1; side += 2) {
        glNormal3f(0, 0, (float)side);
        glBegin(GL_QUAD_STRIP);
        for (int i = 0; i <= teeth; i++) {
            float a = i * 2 * PI / teeth;
            glVertex3f(r0 * cosf(a), r0 * sinf(a), side * hw);
            glVertex3f(r1 * cosf(a), r1 * sinf(a), side * hw);
        }
        glEnd();
        glBegin(GL_QUADS);
        for (int i = 0; i < teeth; i++) {
            float a = i * 2 * PI / teeth;
            glVertex3f(r1 * cosf(a), r1 * sinf(a), side * hw);
            glVertex3f(r2 * cosf(a + da), r2 * sinf(a + da), side * hw);
            glVertex3f(r2 * cosf(a + 2 * da), r2 * sinf(a + 2 * da), side * hw);
            glVertex3f(r1 * cosf(a + 3 * da), r1 * sinf(a + 3 * da), side * hw);
        }
        glEnd();
    }
    /* outer teeth surface */
    glBegin(GL_QUADS);
    for (int i = 0; i < teeth; i++) {
        float a = i * 2 * PI / teeth;
        float rad[5] = {r1, r2, r2, r1, r1};
        for (int k = 0; k < 4; k++) {
            float a0 = a + k * da, a1 = a + (k + 1) * da;
            float x0 = rad[k] * cosf(a0), y0 = rad[k] * sinf(a0);
            float x1 = rad[k + 1] * cosf(a1), y1 = rad[k + 1] * sinf(a1);
            glNormal3f(y1 - y0, x0 - x1, 0);
            glVertex3f(x0, y0, hw);
            glVertex3f(x0, y0, -hw);
            glVertex3f(x1, y1, -hw);
            glVertex3f(x1, y1, hw);
        }
    }
    glEnd();
    glShadeModel(GL_SMOOTH);
    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i <= teeth; i++) {
        float a = i * 2 * PI / teeth;
        glNormal3f(-cosf(a), -sinf(a), 0);
        glVertex3f(r0 * cosf(a), r0 * sinf(a), -hw);
        glVertex3f(r0 * cosf(a), r0 * sinf(a), hw);
    }
    glEnd();
}

static GLuint makeGear(const GLfloat *color, float in, float out, float w, int teeth)
{
    GLuint id = glGenLists(1);
    glNewList(id, GL_COMPILE);
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, color);
    gear(in, out, w, teeth, 0.7f);
    glEndList();
    return id;
}

static void place(GLuint id, float x, float y, float rot)
{
    glPushMatrix();
    glTranslatef(x, y, 0);
    glRotatef(rot, 0, 0, 1);
    glCallList(id);
    glPopMatrix();
}

static void display(void)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glPushMatrix();
    glRotatef(20, 1, 0, 0);
    glRotatef(30, 0, 1, 0);
    place(gear1, -3.0f, -2.0f, angle);
    place(gear2, 3.1f, -2.0f, -2 * angle - 9);
    place(gear3, -3.1f, 4.2f, -2 * angle - 25);
    glPopMatrix();
    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    float a = (float)h / w;
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1, 1, -a, a, 5, 60);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, 0, -40);
}

static void idle(void)
{
    angle = fmodf(glutGet(GLUT_ELAPSED_TIME) * 0.07f, 360.0f);
    glutPostRedisplay();
}

int main(int argc, char **argv)
{
    static const GLfloat pos[4] = {5, 5, 10, 0};
    static const GLfloat red[4] = {0.8f, 0.1f, 0, 1};
    static const GLfloat green[4] = {0, 0.8f, 0.2f, 1};
    static const GLfloat blue[4] = {0.2f, 0.2f, 1, 1};

    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(400, 400);
    glutCreateWindow("Gears");
    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_NORMALIZE);
    gear1 = makeGear(red, 1.0f, 4.0f, 1.0f, 20);
    gear2 = makeGear(green, 0.5f, 2.0f, 2.0f, 10);
    gear3 = makeGear(blue, 1.3f, 2.0f, 0.5f, 10);
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutIdleFunc(idle);
    glutMainLoop();
    return 0;
}
