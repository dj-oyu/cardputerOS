/* tests/host/v3d/gl_vs_test.h — TinyGL's GL path (vertex work on the QPUs).
 * The same lit and unlit triangles go through the CPU path (NV vertices) and
 * the GL path; the GL frame's coordinate and vertex shaders run on
 * qpu_sim.h with the VPM rows the vertex cache would load, and their outputs
 * must match what the CPU computed.  Also checks the shader records, the
 * cutting into draws (state changes, quads, strips) and the binning list.
 * Included by test_v3d.c (uses its CHECK); after rt_heavy_test.h. */
#include "v3d_vs_shader.h"

static float glvs_f(u32 u) { float f; memcpy(&f, &u, 4); return f; }

/* Runs one shader on up to 16 vertices of draw `di`; returns its rows. */
static int glvs_run(u32 which, u32 di, const cz_v3d_gl_vertex_t *v, u32 nv, qsim_t *s)
{
    memset(s, 0, sizeof(*s));
    u32 words = 0, nu = 0;
    s->code = cz_v3d_gl_code(which, &words);
    s->words = words;
    s->unif = cz_v3d_gl_draw_uniforms(di, &nu);
    s->unif_words = which == 0u ? V3D_GLU_POS_WORDS : nu;
    for (u32 l = 0; l < 16u; l++) {
        const cz_v3d_gl_vertex_t *p = &v[l < nv ? l : 0u];
        const float a[9] = { p->x, p->y, p->z, p->nx, p->ny, p->nz, p->r, p->g, p->b };
        for (u32 k = 0; k < 9u; k++)
            memcpy(&s->vpm[k][l], &a[k], 4);
    }
    return qsim_run(s, 10000);
}

/* The scene both paths draw: a lit triangle, an unlit one under another
 * matrix, and a lit quad. */
static void glvs_scene(bool quads)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0f, 1.0f, -0.75f, 0.75f, 0.5f, 20.0f);
    glViewport(0, 0, 160, 120);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.1f, -0.2f, -4.0f);
    glRotatef(25.0f, 0.3f, 1.0f, 0.2f);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const float amb[3] = { 0.3f, 0.25f, 0.2f };
    const float dif[3] = { 0.8f, 0.7f, 0.9f };
    const float dir[4] = { -0.3f, -0.5f, -0.8f, 0.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glColor3f(1.0f, 0.5f, 0.25f);
    glBegin(GL_TRIANGLES);
    glNormal3f(0.2f, 0.1f, 1.0f);
    glVertex3f(-0.7f, -0.5f, -0.2f);
    glNormal3f(-0.3f, 0.2f, 0.9f);
    glVertex3f(0.6f, -0.4f, 0.1f);
    glNormal3f(0.0f, -0.4f, 0.8f);
    glVertex3f(0.0f, 0.7f, -0.3f);
    glEnd();
    /* a new matrix and no lighting: a second draw */
    glPushMatrix();
    glTranslatef(0.8f, 0.3f, 0.5f);
    glDisable(GL_LIGHTING);
    glColor3f(0.2f, 0.9f, 0.4f);
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.3f, -0.3f, 0.0f);
    glVertex3f(0.3f, -0.2f, 0.0f);
    glVertex3f(0.0f, 0.4f, 0.0f);
    glEnd();
    glPopMatrix();
    /* lit again: a third draw, a quad (two triangles) */
    glEnable(GL_LIGHTING);
    glColor3f(0.6f, 0.6f, 1.0f);
    glNormal3f(0.0f, 0.0f, 1.0f);
    static const float q[4][2] = { { -1.2f, -1.0f }, { -0.6f, -1.0f }, { -0.6f, -0.5f }, { -1.2f, -0.5f } };
    static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
    /* the CPU path keeps one glBegin mode a frame, so it gets the same two
     * triangles spelled out */
    glBegin(quads ? GL_QUADS : GL_TRIANGLES);
    for (int k = 0; k < (quads ? 4 : 6); k++) {
        const int j = quads ? k : tri[k];
        glVertex3f(q[j][0], q[j][1], -0.5f);
    }
    glEnd();
}

static void test_gl_vs(void)
{
    cz_gl_ctx_t *ctx = cz_gl_create(160, 120);
    CHECK(ctx != NULL, "gl path: context");
    if (!ctx)
        return;
    CHECK(cz_gl_hw_transform(ctx), "vertex work on the QPUs by default");

    /* the CPU path first: its NV vertices are the reference */
    cz_gl_set_hw_transform(ctx, false);
    cz_gl_begin_frame(ctx);
    glvs_scene(false);
    int tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 4, "cpu path: 4 triangles (%d)", tris);
    u32 cap = 0;
    static cz_v3d_nv_vertex_t ref[12];
    memcpy(ref, cz_v3d_vertex_buffer(&cap), sizeof(ref));

    cz_gl_set_hw_transform(ctx, true);
    cz_gl_begin_frame(ctx);
    glvs_scene(true);
    tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 4, "gl path: 4 triangles (%d)", tris);

    /* three draws: lit (3), unlit (3), lit quad (6) */
    static const u32 want_first[3] = { 0, 3, 6 }, want_count[3] = { 3, 3, 6 };
    static const u8 want_lit[3] = { 1, 0, 1 };
    for (u32 i = 0; i < 3u; i++) {
        u32 len = 0;
        const u8 *r = cz_v3d_gl_record(i, &len);
        CHECK(r != NULL, "record %u", i);
        if (!r)
            return;
        CHECK(r[0] == 0x05u, "record %u flags: single-threaded FS + clipping (0x%02x)", i, r[0]);
        CHECK(r[3] == 3u && r[14] == 3u && r[15] == 36u && r[26] == 1u && r[27] == 12u,
              "record %u: 3 varyings, VS arrays 3 / 36 B, CS array 1 / 12 B", i);
        CHECK(r[12] == (want_lit[i] ? V3D_GLU_LIT_WORDS : V3D_GLU_POS_WORDS) && r[24] == V3D_GLU_POS_WORDS,
              "record %u uniforms VS %u CS %u", i, r[12], r[24]);
        CHECK(is_bus(rd_u32(r, 4)) && is_bus(rd_u32(r, 16)) && is_bus(rd_u32(r, 28)) &&
              rd_u32(r, 20) == rd_u32(r, 32), "record %u: bus addresses, one uniform stream", i);
        CHECK(rd_u32(r, 44) == rd_u32(r, 36) + 12u && r[40] == 11u && r[41] == 36u &&
              r[48] == 23u && r[49] == 36u && r[50] == 12u,
              "record %u attribute records (pos, normal+colour)", i);
        u32 words = 0;
        cz_v3d_gl_code(want_lit[i] ? 1u : 2u, &words);
        (void)words;
    }
    CHECK(cz_v3d_gl_record(3, NULL) == NULL, "no fourth draw");

    /* the binning list: per draw a GL shader state and an array of its range */
    u32 blen = 0;
    const u8 *b = cz_v3d_bcl_bytes(&blen);
    u32 seen = 0, shaders = 0, clippers = 0, vpoffs = 0;
    for (u32 p = 0; p < blen && b[p] != 0u;) {
        const u8 code = b[p];
        if (code == 64u) {
            shaders++;
            CHECK((rd_u32(b, p + 1) & 7u) == 2u, "GL shader state: 2 attribute arrays");
        }
        if (code == 105u) {
            clippers++;
            CHECK(fabsf(glvs_f(rd_u32(b, p + 1)) - 1280.0f) < 1e-3f &&
                  fabsf(glvs_f(rd_u32(b, p + 5)) + 960.0f) < 1e-3f, "clipper xy scale");
        }
        if (code == 103u && vpoffs++ > 0u)       /* the first one is the frame's (0, 0) */
            CHECK(rd_u16(b, p + 1) == 80u * 16u && rd_u16(b, p + 3) == 60u * 16u,
                  "viewport offset: the centre in 12.4 (%u, %u)", rd_u16(b, p + 1), rd_u16(b, p + 3));
        if (code == 33u && seen < 3u) {
            CHECK(rd_u8(b, p + 1) == CZ_V3D_PRIM_TRIANGLES && rd_u32(b, p + 2) == want_count[seen] &&
                  rd_u32(b, p + 6) == want_first[seen], "draw %u: array %u..+%u", seen,
                  rd_u32(b, p + 6), rd_u32(b, p + 2));
            seen++;
        }
        u32 sz = code == 64u ? 5u : code == 105u || code == 106u ? 9u : pkt_size(code);
        if (sz == 0u)
            break;
        p += sz;
    }
    CHECK(seen == 3u && shaders == 3u && clippers == 3u, "3 draws in the binning list (%u)", seen);

    /* run the shaders on each draw's vertices and compare with the CPU path */
    const cz_v3d_gl_vertex_t *gv = cz_v3d_gl_vertex_buffer(NULL);
    int bad = 0;
    for (u32 i = 0; i < 3u; i++) {
        qsim_t vs, cs;
        const int rv = glvs_run(want_lit[i] ? 1u : 2u, i, gv + want_first[i], want_count[i], &vs);
        const int rc = glvs_run(0u, i, gv + want_first[i], want_count[i], &cs);
        CHECK(rv == 0 && rc == 0, "draw %u shaders run: %s %s", i, vs.err, cs.err);
        CHECK(vs.vpm_writes == 6 && cs.vpm_writes == 7, "draw %u: VS 6 rows, CS 7 rows (%d %d)", i,
              vs.vpm_writes, cs.vpm_writes);
        for (u32 l = 0; l < want_count[i]; l++) {
            const cz_v3d_nv_vertex_t *e = &ref[want_first[i] + l];
            const u32 xy = vs.vpm[0][l];
            const int xs = (i16)(xy & 0xffffu) + 80 * 16, ys = (i16)(xy >> 16) + 60 * 16;
            const float zs = glvs_f(vs.vpm[1][l]), rhw = glvs_f(vs.vpm[2][l]);
            const float c[3] = { glvs_f(vs.vpm[3][l]), glvs_f(vs.vpm[4][l]), glvs_f(vs.vpm[5][l]) };
            const float ce[3] = { e->r, e->g, e->b };
            int ok = abs(xs - e->xs) <= 1 && abs(ys - e->ys) <= 1 &&
                     fabsf(zs - e->zs) < 1e-5f && fabsf(rhw - e->rhw) < 1e-5f * e->rhw;
            for (int k = 0; k < 3; k++)
                ok &= fabsf(c[k] - ce[k]) < 2e-5f;
            /* the CS gives the same screen point, and clip w = 1 / rhw */
            ok &= cs.vpm[4][l] == xy && cs.vpm[5][l] == vs.vpm[1][l] && cs.vpm[6][l] == vs.vpm[2][l];
            ok &= fabsf(glvs_f(cs.vpm[3][l]) * rhw - 1.0f) < 1e-5f;
            if (!ok && bad++ < 4)
                printf("  gl vs draw %u v%u: xy %d,%d vs %d,%d z %f/%f rhw %f/%f rgb %f %f %f / %f %f %f\n",
                       i, l, xs, ys, e->xs, e->ys, zs, e->zs, rhw, e->rhw, c[0], c[1], c[2],
                       ce[0], ce[1], ce[2]);
        }
    }
    CHECK(bad == 0, "QPU vertex shading matches the CPU path (%d vertices off)", bad);
    u32 w0 = 0, w1 = 0, w2 = 0;
    cz_v3d_gl_code(0, &w0);
    cz_v3d_gl_code(1, &w1);
    cz_v3d_gl_code(2, &w2);
    if (shim_verbose)
        printf("  gl path: coordinate shader %u, vertex shader %u lit / %u unlit instructions\n", w0, w1, w2);

    /* a strip is its own draw; a triangle left unfinished is dropped */
    cz_gl_begin_frame(ctx);
    glBegin(GL_TRIANGLE_STRIP);
    for (int k = 0; k < 5; k++)
        glVertex3f((float)k * 0.2f - 0.5f, (k & 1) ? 0.3f : -0.3f, -0.2f);
    glEnd();
    glBegin(GL_TRIANGLES);
    glVertex3f(0.0f, 0.0f, -0.2f);
    glVertex3f(0.1f, 0.0f, -0.2f);
    glEnd();
    tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 3, "strip of 5 -> 3 triangles, the half triangle dropped (%d)", tris);

    /* behind the near plane: the GPU clips it, so the frame still goes out */
    cz_gl_begin_frame(ctx);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.5f, -0.5f, 1.0f);
    glVertex3f(0.5f, -0.5f, 1.0f);
    glVertex3f(0.0f, 0.5f, -3.0f);
    glEnd();
    tris = cz_gl_end_frame(ctx, NULL);
    CHECK(tris == 1, "a triangle through the near plane goes to the clipper (%d)", tris);
    cz_gl_destroy(ctx);
}
