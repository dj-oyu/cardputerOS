/* Shared hardware and host probe. The caller supplies a fresh 64x64
 * context and releases it on all exits, including a failed stage. */
#pragma once
#include <cz/webgl.h>

static void probe_surface_triangle(float z)
{
    glBegin(GL_TRIANGLES);
    glVertex3f(-1, -1, z);
    glVertex3f(1, -1, z);
    glVertex3f(0, 1, z);
    glEnd();
}

static bool probe_surface_pixel(int y, u16 expected)
{
    u16 pixel = (u16)~expected;
    glReadPixels(32, y, 1, 1, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, &pixel);
    return glGetError() == GL_NO_ERROR && pixel == expected;
}

static unsigned probe_surfaces(cz_gl_ctx_t *c)
{
    unsigned tex = 0, fbo = 0, rb[2] = {0};
    cz_gl_begin_frame(c);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glGenRenderbuffers(2, rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 64, 64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb[0]);
    glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_STENCIL_INDEX8, 64, 64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError())
        return 1;

    /* GL row 31 corresponds to top-down row 32. Limit coverage to that
     * single texel so a vertical flip is visible in the second pass. */
    glClearColor(0, 0, 0, 1);
    glClearDepthf(1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glStencilFunc(GL_ALWAYS, 5, 255);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glScissor(32, 32, 1, 1);
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 1, 1);
    probe_surface_triangle(0);
    if (!probe_surface_pixel(31, 0) || !probe_surface_pixel(32, 0xffff))
        return 2;
    glScissor(32, 31, 1, 1);
    glColor3f(1, 0, 0);
    probe_surface_triangle(0);
    if (!probe_surface_pixel(31, 0xf800))
        return 3;

    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 5, 255);
    glColor3f(0, 1, 0);
    probe_surface_triangle(.5f);
    if (!probe_surface_pixel(31, 0xf800))
        return 4;
    glStencilFunc(GL_EQUAL, 4, 255);
    probe_surface_triangle(-.75f);
    if (!probe_surface_pixel(31, 0xf800))
        return 5;
    glStencilFunc(GL_EQUAL, 5, 255);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0, 0, 1, .5f);
    probe_surface_triangle(-.5f);
    if (!probe_surface_pixel(31, 0x8010))
        return 6;

    glDisable(GL_BLEND);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glTexCoord2f(32.5f / 64, 31.5f / 64);
    probe_surface_triangle(0);
    if (!probe_surface_pixel(31, 0x8010))
        return 7;
    glTexCoord2f(32.5f / 64, 32.5f / 64);
    probe_surface_triangle(0);
    if (!probe_surface_pixel(31, 0xffff))
        return 8;
    glDeleteRenderbuffers(2, rb);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    if (cz_gl_end_frame(c, NULL) != 7 || glGetError())
        return 9;
    return 0;
}
