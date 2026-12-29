/* C40/C41. Warm up one triangle, then time clear through completion.
 * Separate contexts keep the route counters and program state independent. */
#include <cz/mem.h>

static int matrix_case(cz_tty_t *tty, cz_gl_ctx_t *ctx, int mode)
{
    enum { W = 320, H = 300 };
    const char *names[] = {"mat2x4x4", "mat3x4x4", "small-fixed", "small-uniform",
                           "small-indexed", "small-reverse", "small-both"};
    const char *sources[] = {
        "attribute vec4 p;uniform mat4 A,B;void main(){gl_Position=A*B*p;}",
        "attribute vec4 p;uniform mat4 A,B,C;void main(){gl_Position=A*B*C*p;}",
        "attribute vec4 p;void main(){gl_Position=p;}",
        "attribute vec4 p;uniform mat4 model;void main(){gl_Position=model*p;}"
    };
    bool small = mode >= 2;
    bool both = mode == 6;
    int count = small ? 430 : 1;
    int records = both ? 1 : count;
    cz_gl_begin_frame(ctx);
    cz_gl_buffers_only(ctx);
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER, sources[both ? 3 : small ? 2 : mode]);
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;uniform vec4 tint;void main(){gl_FragColor=tint;}");
    if (!vs || !fs) return 1;
    unsigned program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    int ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return 2;
    glUseProgram(program);
    int tint = glGetUniformLocation(program, "tint");
    if (tint < 0) return 3;
    glUniform4f(tint, 1, 0, 0, 1);
    int model = -1;
    float transform[] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    if (both) {
        model = glGetUniformLocation(program, "model");
        if (model < 0) return 4;
        glUniformMatrix4fv(model, 1, GL_FALSE, transform);
    }
    if (!small) {
        const char *uniforms[] = {"A", "B", "C"};
        for (int i = 0; i < 2 + mode; ++i) {
            float m[] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
            if (!i) m[0] = .5f;
            else m[12] = i == 1 ? .5f : -.5f;
            int loc = glGetUniformLocation(program, uniforms[i]);
            if (loc < 0) return 4;
            glUniformMatrix4fv(loc, 1, GL_FALSE, m);
        }
    }
    float *v = cz_malloc(records * 12 * sizeof(float));
    if (!v) return 5;
    for (int i = 0; i < records; ++i) {
        float x = records > 1 ? 13 + 14*(i%22) : W/2;
        float y = records > 1 ? 7.5f + 15*(i/22) : H/2;
        float r = small ? 6 : 48;
        for (int k = 0; k < 3; ++k) {
            float *p = v + i*12 + k*4;
            p[0] = (x + (k == 2 ? 0 : k ? r : -r))*2/W - 1;
            p[1] = (y + (k == 2 ? r : -r))*2/H - 1;
            p[2] = 0;
            p[3] = 1;
        }
    }
    unsigned buf = 0;
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, records * 12 * sizeof(float), v, GL_STATIC_DRAW);
    cz_free(v);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);
    if (mode == 4) {
        u16 elements[430 * 3];
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(elements); ++i) elements[i] = (u16)i;
        unsigned ebo = 0;
        glGenBuffers(1, &ebo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(elements), elements, GL_STATIC_DRAW);
    }
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (cz_gl_end_frame(ctx, NULL) != 1 || glGetError()) return 6;
    cz_gl_begin_frame(ctx);
    gl_native_stats start = cz_webgl_probe_native(ctx, false);
    u64 t = cz_time_us();
    glClear(GL_COLOR_BUFFER_BIT);
    for (int i = 0; i < count; ++i) {
        if (mode == 3 || both) glUniform4f(tint, 1 - (i&1), i&1, 0, 1);
        if (both) {
            transform[12] = (13 + 14*(i%22))*2.f/W - 1;
            transform[13] = (7.5f + 15*(i/22))*2.f/H - 1;
            glUniformMatrix4fv(model, 1, GL_FALSE, transform);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        } else if (mode == 4)
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (void *)(uintptr_t)(6*i));
        else
            glDrawArrays(GL_TRIANGLES, (mode == 5 ? count-1-i : i)*3, 3);
    }
    if (both) {
        /* These values belong to the next draw, not the pending tail. */
        transform[12] = transform[13] = 0;
        glUniformMatrix4fv(model, 1, GL_FALSE, transform);
        glUniform4f(tint, 0, 0, 1, 1);
    }
    int n = cz_gl_end_frame(ctx, NULL);
    unsigned us = (unsigned)(cz_time_us() - t);
    gl_native_stats end = cz_webgl_probe_native(ctx, false);
    const u16 *out = cz_gl_output(ctx);
    if (!out) return 7;
    unsigned bad = out[0] != 0;
    if (!small) {
        bad += out[W*(H/2) + (mode ? 160 : 200)] != 0xf800;
        bad += out[W*(H/2) + (mode ? 200 : 160)] != 0;
    } else {
        /* 22 columns, 20 rows. The last ten cells must remain black.
         * Detect the orientation at a cell occupied only in the first row. */
        bool flip = !out[W*7 + 13 + 14*21];
        for (int i = 0; i < 440; ++i) {
            int y = 7 + 15*(i/22);
            int x = 13 + 14*(i%22);
            u16 expected = i >= count ? 0 : ((mode == 3 || both) && (i&1)) ? 0x07e0 : 0xf800;
            bad += out[W*(flip ? H-1-y : y) + x] != expected;
        }
    }
    if (both) {
        /* The pending state survives end_frame. Readback must drain earlier
         * draws without rolling the live program's uniforms back. */
        cz_gl_begin_frame(ctx);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glUniform4f(tint, 1, 0, 0, 1);
        u8 pixel[4] = {0};
        glReadPixels(W/2, H/2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        bad += pixel[0] || pixel[1] || pixel[2] != 255;
        glDrawArrays(GL_TRIANGLES, 0, 3);
        bad += cz_gl_end_frame(ctx, NULL) != 2;
        out = cz_gl_output(ctx);
        bad += !out || out[W*(H/2)+W/2] != 0xf800;
    }
    int error = glGetError();
    cz_tty_printf(tty, "matrix %s us=%u n=%d native=%u scalar=%u submits=%u bad=%u err=%d driver=%d\n",
                  names[mode], us, n, end.draws-start.draws, end.scalar_draws-start.scalar_draws,
                  end.submits-start.submits, bad, error, end.error);
    return bad || error || n != count ? 8 : 0;
}

static int probe_matrix(cz_tty_t *tty)
{
    int failed = 0;
    for (int mode = 0; mode < 7; ++mode) {
        cz_gl_ctx_t *ctx = cz_gl_create(320,300);
        if (!ctx) return 1;
        int stage = matrix_case(tty, ctx, mode);
        cz_gl_destroy(ctx);
        if (stage) {
            cz_tty_printf(tty, "matrix mode=%d stage=%d\n", mode, stage);
            failed = 1;
        }
        cz_yield();
    }
    cz_tty_printf(tty, "webgltest matrix %s\n", failed ? "FAIL" : "PASS");
    return failed;
}
