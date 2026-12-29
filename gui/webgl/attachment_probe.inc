/* Check both planes of a single WebGL depth/stencil object, then copy
 * between RGBA8 surfaces, including subupdates to a previously used FBO. */
static int check_attachments(cz_tty_t *tty)
{
    (void)tty;
    unsigned fb = 0, rb[2] = {0}, tex = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glGenRenderbuffers(2, rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 8, 8);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_STENCIL, 8, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS) return 1;
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_STENCIL, 8, 8);
    int depth = 0, stencil = 0;
    glGetIntegerv(GL_DEPTH_BITS, &depth);
    glGetIntegerv(GL_STENCIL_BITS, &stencil);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        depth != 24 || stencil != 8 || glGetError()) return 2;
    glViewport(0, 0, 8, 8);
    glClearColor(13.f/255, 27.f/255, 43.f/255, 59.f/255);
    glClearDepthf(0.75f);
    glClearStencil(3);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_STENCIL_TEST);
    glPointSize(4);
    for (int i = 0; i < 3; ++i) {
        /* Only the first draw passes. The second fails depth, the third stencil. */
        glStencilFunc(GL_EQUAL, i == 2 ? 4 : 3, 255);
        glColor4f(i == 0, i == 1, i == 2, 1);
        glBegin(GL_POINTS);
        glVertex3f(0, 0, i == 1 ? .25f : i == 2 ? -.25f : 0);
        glEnd();
    }
    u8 rgba[4] = {0};
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (memcmp(rgba, (u8[]){255,0,0,255}, 4) || glGetError()) return 3;
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    glGetIntegerv(GL_DEPTH_BITS, &depth);
    glGetIntegerv(GL_STENCIL_BITS, &stencil);
    if (depth || stencil) return 4;

    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 5);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, -1, -1, 8, 8, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (memcmp(rgba, (u8[]){0,0,0,0}, 4) || glGetError()) return 5;
    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (memcmp(rgba, (u8[]){13,27,43,59}, 4) || glGetError()) return 6;
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 0, 0, 1, 1);
    if (glGetError() != GL_INVALID_OPERATION) return 7;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 7, 1, 0, 0, 2, 1);
    if (glGetError() != GL_INVALID_VALUE) return 8;
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 2, 1, 0, 0, 1, 1);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (memcmp(rgba, (u8[]){0,255,0,255}, 4) || glGetError()) return 9;
    glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return memcmp(rgba, (u8[]){255,0,0,255}, 4) || glGetError() ? 10 : 0;
}
