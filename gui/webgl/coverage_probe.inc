/* Complementary masks must preserve the other samples across flushes.
 * Depth rejects the farther layer only for samples written by the first. */
static void coverage_triangle(float r, float g, float a, float z)
{
    glColor4f(r, g, 0, a);
    glBegin(GL_TRIANGLES);
    glVertex3f(-1, -1, z);
    glVertex3f(1, -1, z);
    glVertex3f(0, 1, z);
    glEnd();
}

static int check_coverage(cz_tty_t *tty)
{
    (void)tty;
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_MULTISAMPLE);
    glEnable(GL_SAMPLE_COVERAGE);
    int samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    if (samples != 4 || !glIsEnabled(GL_SAMPLE_COVERAGE)) return 1;
    glSampleCoverage(2, true);
    float value = 0;
    int invert = 0;
    glGetFloatv(GL_SAMPLE_COVERAGE_VALUE, &value);
    glGetIntegerv(GL_SAMPLE_COVERAGE_INVERT, &invert);
    if (value != 1 || !invert) return 2;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    coverage_triangle(1, 0, 1, -.8f);
    glSampleCoverage(.5f, false);
    coverage_triangle(1, 0, 1, -.5f);
    u8 rgba[4] = {0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (rgba[0] < 120 || rgba[0] > 136 || rgba[1]) return 3;
    glSampleCoverage(.5f, true);
    coverage_triangle(0, 1, 1, 0);
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (rgba[0] < 120 || rgba[0] > 136 || rgba[1] < 120 || rgba[1] > 136) return 4;
    glDisable(GL_SAMPLE_COVERAGE);
    glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    coverage_triangle(1, 0, .25f, -.5f);
    coverage_triangle(0, 1, 1, 0);
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (rgba[0] < 56 || rgba[0] > 72 || rgba[1] < 182 || rgba[1] > 198) return 5;
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_MULTISAMPLE);
    return 0;
}
