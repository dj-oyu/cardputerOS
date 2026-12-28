/* One translation unit exercises the public names on both kinds of context. */
#include <cz/gl.h>
#include <cz/tty.h>

static bool check_recording(cz_gl_ctx_t *rec)
{
    cz_gl_frame_info_t frame = {0};
    cz_gl_frame_info(rec, &frame);
    return !cz_gl_output(rec) && cz_gl_hw_transform(rec) &&
           cz_gl_triangles_last(rec) == 1 && frame.num_verts == 3 &&
           frame.num_draws == 1 && !frame.dropped && frame.verts && frame.draws &&
           frame.draws[0].count == 3 && frame.draws[0].mvp[12] == .25f &&
           frame.verts[0].x == -.5f && frame.verts[0].r == 1 && frame.verts[0].g == 0;
}

static int check_bindings(bool destroy_recorder_first)
{
    static const float xy[] = {-.75f, -.75f, .75f, -.75f, 0, .75f};
    cz_gl_ctx_t *rec = cz_gl_create_recorder(32, 32);
    if (!rec) return 1;
    cz_gl_ctx_t *draw = cz_gl_create(64, 64);
    int stage = 2;
    if (!draw) goto done;
    cz_gl_begin_frame(draw);
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(xy), xy, GL_STATIC_DRAW);
    glVertexPointer(2, GL_FLOAT, 0, NULL);
    glEnableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glColor3f(0, 1, 0);
    if (!buffer || glGetError()) goto done;

    stage = 3;
    cz_gl_begin_frame(rec);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(.25f, 0, 0);
    glColor3f(1, 0, 0);
    const float *matrix = cz_gl_matrix(rec, 0);
    if (!matrix || matrix[12] != .25f || !cz_gl_empty(rec)) goto done;

    /* The two open frames have different transform and colour state. */
    cz_gl_bind(draw);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    cz_gl_bind(rec);
    glBegin(GL_TRIANGLES);
    glVertex2f(-.5f, -.5f);
    glVertex2f(.5f, -.5f);
    glVertex3f(0, .5f, 0);
    glEnd();
    stage = 4;
    if (cz_gl_end_frame(rec, NULL) != 1 || !check_recording(rec)) goto done;

    stage = 5;
    cz_gl_bind(draw);
    if (destroy_recorder_first) {
        cz_gl_destroy(rec);
        rec = NULL;
    }
    float x = 0;
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(x), &x);
    if (x != xy[0] || glGetError()) goto done;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    stage = 6;
    if (cz_gl_end_frame(draw, NULL) != 1 || glGetError()) goto done;
    const u16 *pixels = cz_gl_output(draw);
    stage = 7;
    if (!pixels || pixels[0] != 0x001f || pixels[32 * 64 + 32] != 0x07e0) goto done;

    if (rec) {
        stage = 8;
        cz_gl_bind(rec);
        cz_gl_destroy(draw);
        draw = NULL;
        if (!check_recording(rec)) goto done;
        glLoadIdentity();
        if (matrix[12] != 0) goto done;
    }
    stage = 9;
    if (draw) {
        /* A normal context can temporarily record and then use its VBO again. */
        if (cz_gl_begin_frame_wait(draw, 0) || cz_gl_set_recording(draw, true)) goto done;
        cz_gl_begin_frame(draw);
        glBegin(GL_TRIANGLES);
        glVertex2f(-1,-1);
        glVertex2f(1,-1);
        glVertex2f(0,1);
        glEnd();
        if (cz_gl_end_frame(draw, NULL) != 1) goto done;
        cz_gl_frame_info_t f;
        cz_gl_frame_info(draw, &f);
        if (f.num_verts != 3 || f.num_draws != 1 || cz_gl_set_recording(draw, false)) goto done;
        if (cz_gl_begin_frame_wait(draw, 0)) goto done;
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (cz_gl_end_frame(draw, NULL) != 1 || glGetError() ||
            cz_gl_output(draw)[32*64+32] != 0x07e0) goto done;
    }
    stage = 0;
done:
    if (draw) cz_gl_destroy(draw);
    if (rec) cz_gl_destroy(rec);
    return stage;
}

static int glcompat(cz_tty_t *tty, int argc, char **argv)
{
    (void)argv;
    if (argc != 1) return 2;
    for (int round = 0; round < 2; round++) {
        int stage = check_bindings(round == 0);
        if (stage) {
            cz_tty_printf(tty, "glcompat FAIL round=%d stage=%d\n", round, stage);
            return 1;
        }
    }
    cz_tty_printf(tty, "glcompat PASS recorder=2 vbo=2\n");
    return 0;
}
CZ_SHELL_CMD(glcompat, "glcompat - check recorder and VBO context switching", glcompat);
