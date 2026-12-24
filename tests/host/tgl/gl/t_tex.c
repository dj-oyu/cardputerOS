#include <GL/glut.h>
#include <math.h>
#include <stdlib.h>
static void cam(float d) { glMatrixMode(GL_PROJECTION); glLoadIdentity(); gluPerspective(45, 320.0 / 170, 0.5, 40); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); gluLookAt(0, d * 0.4, d, 0, 0, 0, 0, 1, 0); }
static unsigned char px[64][64][3], pa[32][32][4]; static GLuint id[3];
void setup(void) {
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) { int c = ((x >> 3) ^ (y >> 3)) & 1; px[y][x][0] = c ? 255 : x * 4; px[y][x][1] = c ? y * 4 : 40; px[y][x][2] = c ? 60 : 200; }
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) { pa[y][x][0] = 255; pa[y][x][1] = x * 8; pa[y][x][2] = y * 8; pa[y][x][3] = (x - 16) * (x - 16) + (y - 16) * (y - 16) < 200 ? 255 : 60; }
    glGenTextures(3, id); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glBindTexture(GL_TEXTURE_2D, id[0]); gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGB, 64, 64, GL_RGB, GL_UNSIGNED_BYTE, px); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glBindTexture(GL_TEXTURE_2D, id[1]); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, pa); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glEnable(GL_TEXTURE_2D); glEnable(GL_DEPTH_TEST);
}
static void quad(float x, float y, float s) { glBegin(GL_QUADS); glColor3f(1, 1, 1); glTexCoord2f(-.2, -.2); glVertex2f(x, y); glColor3f(1, .5, 1); glTexCoord2f(1.7, -.2); glVertex2f(x + s, y); glColor3f(.4, 1, .4); glTexCoord2f(1.7, 1.7); glVertex2f(x + s, y + s); glColor3f(1, 1, 0); glTexCoord2f(-.2, 1.7); glVertex2f(x, y + s); glEnd(); }
void draw(float t) {
    glClearColor(.2, .3, .3, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); cam(6);
    glBindTexture(GL_TEXTURE_2D, id[0]); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); glColor3f(1, 1, 1);
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex3f(-12, -1.5, 3); glTexCoord2f(12, 0); glVertex3f(12, -1.5, 3); glTexCoord2f(12, 16); glVertex3f(12, -1.5, -25); glTexCoord2f(0, 16); glVertex3f(-12, -1.5, -25); glEnd();
    glBindTexture(GL_TEXTURE_2D, id[1]); int env[] = {GL_MODULATE, GL_REPLACE, GL_DECAL, GL_BLEND, GL_ADD}; float ec[] = {1, .2, .1, 1}; glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, ec);
    for (int i = 0; i < 5; i++) { glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, env[i]); quad(i * 1.4 - 3.5, -1, 1.2); }
    glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, .5); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); quad(-1.5, .4, 1.2);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); quad(.3, .4, 1.2); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glDisable(GL_ALPHA_TEST);
}
