/* Shared geometry regression. A fresh 64x64 target is required. The host
 * mock injects one covered pixel at LCD (32,32), or GL (32,31). */
#pragma once
#include <cz/webgl.h>

static bool geometry_sample(u16 expected)
{
    u16 value = 0;
    glReadPixels(32, 31, 1, 1, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, &value);
    return glGetError() == GL_NO_ERROR && value == expected;
}

static unsigned probe_geometry(cz_gl_ctx_t *c)
{
    cz_gl_begin_frame(c);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    if (glGetError() != GL_STACK_UNDERFLOW || glGetError() != GL_NO_ERROR)
        return 1;
    glPointSize(0);
    if (glGetError() != GL_INVALID_VALUE)
        return 2;
    glDisable(GL_DEPTH_TEST);
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_DIFFUSE);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, (float[]){0,0,0,1});
    glLightfv(GL_LIGHT0, GL_DIFFUSE, (float[]){1,1,1});
    glLightfv(GL_LIGHT0, GL_POSITION, (float[]){-1,0,0,0});
    glPushMatrix();
    const float scale[16] = {2,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    glLoadMatrixf(scale);
    glMultMatrixf((float[]){1,0,0,0, 0,1,0,0, 0,0,1,0, .0625f,0,0,1});
    float matrix[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, matrix);
    if (matrix[0] != 2 || matrix[12] != .125f || !glIsEnabled(GL_NORMALIZE))
        return 3;

    /* The apex crosses the near plane. A normal of (1,1,0) becomes
     * (1,2,0)/sqrt(5), giving a green intensity of round(63/sqrt(5)). */
    const float v[][8] = {
        {-.375f,-.75f, 0,    1,1,0, 0,0},
        { .375f,-.75f, 0,    1,1,0, 1,0},
        { 0,     .75f,-1.5f, 1,1,0, .5f,1}
    };
    /* Keep the client array valid even for the VBO bounds check. */
    const u8 green[4][3] = {{0,255,0}, {0,255,0}, {0,255,0}, {0,255,0}};
    GLuint buf = 0;
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), NULL, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(v), v);
    glVertexPointer(3, GL_FLOAT, sizeof(v[0]), NULL);
    glNormalPointer(GL_FLOAT, sizeof(v[0]), (const void *)(3 * sizeof(float)));
    glTexCoordPointer(2, GL_FLOAT, sizeof(v[0]), (const void *)(6 * sizeof(float)));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glColorPointer(3, GL_UNSIGNED_BYTE, 0, green);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    if (!buf || glGetError())
        return 4;
    glDrawArrays(GL_TRIANGLES, 0, 4);
    if (glGetError() != GL_INVALID_OPERATION)
        return 5;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDeleteBuffers(1, &buf);
    glPopMatrix();
    if (!geometry_sample(28u << 5))
        return 6;
    if (cz_gl_end_frame(c, NULL) != 2)
        return 7;

    cz_gl_begin_frame(c);
    glDisable(GL_LIGHTING);
    glShadeModel(GL_FLAT);
    glClear(GL_COLOR_BUFFER_BIT);
    glLineWidth(6);
    glBegin(GL_LINES);
    glColor3ub(0, 0, 255);
    glVertex2f(-2, 0);
    glColor4ub(255, 0, 0, 255);
    glVertex2f(2, 0);
    glEnd();
    glFlush();
    if (!geometry_sample(0xf800))
        return 8;

    glEnable(GL_FOG);
    glFogfv(GL_FOG_COLOR, (float[]){0,0,1,1});
    glFogf(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0);
    glFogf(GL_FOG_END, 1);
    glPointSize(8);
    glBegin(GL_POINTS);
    glColor3fv((float[]){1,0,0});
    glVertex3fv((float[]){0,0,.25f});
    glEnd();
    glFinish();
    if (!geometry_sample((23u << 11) | 8u))
        return 9;
    return cz_gl_end_frame(c, NULL) == 4 ? 0u : 10u;
}
