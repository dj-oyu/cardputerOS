/* Default surface replacement must not touch the attached texture or the
 * caller's viewport. Include the original 150 x 110 tile-store case. */
static int resize_checks(cz_gl_ctx_t *c)
{
    cz_gl_begin_frame(c);
    glViewport(1, 2, 73, 54);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glBegin(GL_POINTS);
    if (cz_gl_resize(c, 80, 80) != -CZ_EBUSY) { glEnd(); return 1; }
    glVertex3f(0, 0, 0);
    glEnd();
    if (cz_gl_end_frame(c, NULL) < 0 || glGetError()) return 2;
    const u16 *old = cz_gl_output(c);
    if (!old || old[150*110-1] != 0xf800 || cz_gl_resize(c, 513, 512) != -CZ_EINVAL ||
        cz_gl_resize(c, 512, 0) != -CZ_EINVAL || old != cz_gl_output(c)) return 3;

    unsigned fb = 0, tex = 0;
    glGenFramebuffers(1, &fb);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 (u8[]){13,27,43,59});
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (cz_gl_resize(c, 512, 512) || cz_gl_width(c) != 512 || cz_gl_height(c) != 512) return 4;
    int viewport[4] = {0};
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (memcmp(viewport, (int[]){1,2,73,54}, sizeof viewport)) return 5;
    u8 pixel[4] = {0};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    if (memcmp(pixel, (u8[]){13,27,43,59}, 4) || glGetError()) return 6;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (cz_gl_output(c)[512*512-1]) return 7;
    cz_gl_begin_frame(c);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    if (cz_gl_end_frame(c, NULL) < 0 || cz_gl_output(c)[512*512-1] != 0xf800 || glGetError()) return 8;
    if (cz_gl_resize(c, 150, 110) || cz_gl_width(c) != 150 || cz_gl_height(c) != 110) return 9;
    cz_gl_begin_frame(c);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    return cz_gl_end_frame(c, NULL) < 0 || cz_gl_output(c)[150*110-1] != 0xf800 || glGetError() ? 10 : 0;
}

static int resize_test(cz_tty_t *tty)
{
    cz_gl_ctx_t *c = cz_gl_create(150, 110);
    int stage = c ? resize_checks(c) : 11;
    cz_gl_destroy(c);
    if (!stage) {
        c = cz_gl_create_cached(150, 110);
        if (!c) stage = 12;
        else {
            const u16 *pixels = cz_gl_output(c);
            if (!pixels || ((uintptr_t)pixels & 63u) || cz_gl_swap_output(c, NULL) ||
                cz_gl_output(c) != pixels) stage = 13;
            if (!stage) {
                int cached = resize_checks(c);
                if (cached) stage = 20 + cached;
            }
        }
        cz_gl_destroy(c);
    }
    cz_tty_printf(tty, "webgltest resize %s stage=%d\n", stage ? "FAIL" : "PASS", stage);
    return stage != 0;
}
