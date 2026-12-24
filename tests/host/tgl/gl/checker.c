#include <GL/glut.h>

#define TEX_SIZE 64

static GLuint texture;
static float rx = 0.0f, ry = 0.0f;

static void makeCheckerboard(void)
{
    GLubyte img[TEX_SIZE][TEX_SIZE][3];
    for (int y = 0; y < TEX_SIZE; y++) {
        for (int x = 0; x < TEX_SIZE; x++) {
            int c = (((x & 8) == 0) ^ ((y & 8) == 0)) ? 255 : 60;
            img[y][x][0] = (GLubyte)c;
            img[y][x][1] = (GLubyte)c;
            img[y][x][2] = (GLubyte)c;
        }
    }
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, TEX_SIZE, TEX_SIZE, 0,
                 GL_RGB, GL_UNSIGNED_BYTE, img);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
}

static void face(float r, float g, float b)
{
    glColor3f(r, g, b);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex3f(-1, -1, 1);
    glTexCoord2f(1, 0); glVertex3f( 1, -1, 1);
    glTexCoord2f(1, 1); glVertex3f( 1,  1, 1);
    glTexCoord2f(0, 1); glVertex3f(-1,  1, 1);
    glEnd();
}

static void display(void)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -5);
    glRotatef(rx, 1, 0, 0);
    glRotatef(ry, 0, 1, 0);

    face(1.0f, 0.6f, 0.6f);
    glPushMatrix(); glRotatef( 90, 0, 1, 0); face(0.6f, 1.0f, 0.6f); glPopMatrix();
    glPushMatrix(); glRotatef(180, 0, 1, 0); face(0.6f, 0.6f, 1.0f); glPopMatrix();
    glPushMatrix(); glRotatef(270, 0, 1, 0); face(1.0f, 1.0f, 0.6f); glPopMatrix();
    glPushMatrix(); glRotatef( 90, 1, 0, 0); face(1.0f, 0.6f, 1.0f); glPopMatrix();
    glPushMatrix(); glRotatef(-90, 1, 0, 0); face(0.6f, 1.0f, 1.0f); glPopMatrix();

    glutSwapBuffers();
}

static void reshape(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45.0, (double)w / (h > 0 ? h : 1), 0.1, 50.0);
    glMatrixMode(GL_MODELVIEW);
}

static void timer(int v)
{
    rx += 0.7f;
    ry += 1.1f;
    glutPostRedisplay();
    glutTimerFunc(16, timer, 0);
}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_DOUBLE | GLUT_RGB | GLUT_DEPTH);
    glutInitWindowSize(640, 480);
    glutCreateWindow("Textured Cube");
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_TEXTURE_2D);
    makeCheckerboard();
    glutDisplayFunc(display);
    glutReshapeFunc(reshape);
    glutTimerFunc(16, timer, 0);
    glutMainLoop();
    return 0;
}
