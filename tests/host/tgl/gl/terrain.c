#include <GL/glut.h>
#include <math.h>

#define SIZE 64

static float height[SIZE][SIZE];
static float yaw = 0.0f;
static int wire = 0;

static float h(int x, int z)
{
    if (x < 0) x = 0;
    if (z < 0) z = 0;
    if (x >= SIZE) x = SIZE - 1;
    if (z >= SIZE) z = SIZE - 1;
    return height[z][x];
}

static void generate(void)
{
    for (int z = 0; z < SIZE; z++)
        for (int x = 0; x < SIZE; x++)
            height[z][x] = 3.0f * sinf(x * 0.15f) * cosf(z * 0.12f)
                         + 1.2f * sinf(x * 0.4f + z * 0.3f)
                         + 0.5f * cosf(z * 0.7f);
}

static void vertex(int x, int z)
{
    float y = h(x, z);
    float nx = h(x - 1, z) - h(x + 1, z);
    float nz = h(x, z - 1) - h(x, z + 1);

    if (y < -1.5f)      glColor3f(0.1f, 0.3f, 0.8f);
    else if (y < 1.0f)  glColor3f(0.2f, 0.6f, 0.2f);
    else if (y < 3.0f)  glColor3f(0.5f, 0.4f, 0.25f);
    else                glColor3f(0.95f, 0.95f, 0.95f);

    glNormal3f(nx, 2.0f, nz);
    glVertex3f(x - SIZE / 2.0f, y, z - SIZE / 2.0f);
}

static void display(void)
{
    GLfloat light[] = {0.5f, 1.0f, 0.3f, 0.0f};

    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(0, 30, 55, 0, 0, 0, 0, 1, 0);
    glLightfv(GL_LIGHT0, GL_POSITION, light);
    glRotatef(yaw, 0, 1, 0);

    glPolygonMode(GL_FRONT_AND_BACK, wire ? GL_LINE : GL_FILL);
    for (int z = 0; z < SIZE - 1; z++) {
        glBegin(GL_TRIANGLE_STRIP);
        for (int x = 0; x < SIZE; x++) {
            vertex(x, z);
            vertex(x, z + 1);
        }
        glEnd();
    }
    glutSwapBuffers();
}

static void reshape(int w, int ht)
{
    glViewport(0, 0, w, ht);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(50.0, (double)w / (ht ? ht : 1), 1.0, 200.0);
    glMatrixMode(GL_MODELVIEW);
}

static void keyboard(unsigned char k, int x, int y)
{
    if (k == 'w') wire = !wire;
}

static void timer(int v)
{
    yaw += 0.3f;
    glutPostRedisplay();
    glutTimerFunc(16, timer, 0);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(800, 600);
    glutCreateWindow("Heightmap Terrain");
    generate();
    glClearColor(0.5f, 0.7f, 0.9f, 1.0f);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glEnable(GL_COLOR_MATERIAL);
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutKeyboardFunc(keyboard);
    glutTimerFunc(16, timer, 0);
    glutMainLoop();
    return 0;
}
