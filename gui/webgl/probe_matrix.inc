/* C40/C41/C43/C44. Warm up one triangle, then time clear through completion.
 * Separate contexts keep the route counters and program state independent. */
#include <cz/mem.h>
#include <cz/v3d.h>

static int matrix_case(cz_tty_t *tty, cz_gl_ctx_t *ctx, int mode)
{
    bool msaa = mode >= 8;
    const int W = msaa ? 512 : 320, H = 300, SHIFT = 8;
    const int columns = msaa ? 33 : 22;
    const char *names[] = {"mat2x4x4", "mat3x4x4", "small-fixed", "small-uniform",
                           "small-indexed", "small-reverse", "small-both", "small-vbo", "msaa-vbo", "msaa-rgba"};
    const char *sources[] = {
        "attribute vec4 p;uniform mat4 A,B;void main(){gl_Position=A*B*p;}",
        "attribute vec4 p;uniform mat4 A,B,C;void main(){gl_Position=A*B*C*p;}",
        "attribute vec4 p;void main(){gl_Position=p;}",
        "attribute vec4 p;uniform mat4 model;void main(){gl_Position=model*p;}"
    };
    bool small = mode >= 2;
    bool objects = mode >= 7;
    bool both = mode == 6 || objects;
    int count = msaa ? 654 : small ? 430 : 1;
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
        float x = records > 1 ? 13 + 14*(i%columns) : W/2;
        float y = records > 1 ? 7.5f + 15*(i/columns) : H/2;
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
    unsigned other = 0, ibo[2] = {0};
    if (objects) {
        /* Only the last triangle in the second VBO is live. Reusing either
         * the old pointer offset or the old indices reads a collapsed face. */
        float padded[36] = {0};
        for (int i = 0; i < 6; ++i) padded[4*i+3] = 1;
        memcpy(padded + 24, v, 12*sizeof(float));
        /* A stale complete binding would otherwise still draw at the centre. */
        for (int i = 6; i < 9; ++i) padded[4*i] += SHIFT*2.f/W;
        glGenBuffers(1, &other);
        glBindBuffer(GL_ARRAY_BUFFER, other);
        glBufferData(GL_ARRAY_BUFFER, sizeof padded, padded, GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, buf);
        const u16 elements[][3] = {{0,1,2}, {3,4,5}};
        glGenBuffers(2, ibo);
        for (int i = 0; i < 2; ++i) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo[i]);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof elements[i], elements[i], GL_STATIC_DRAW);
        }
    }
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
    if (msaa) {
        glEnable(GL_MULTISAMPLE);
        glEnable(GL_DEPTH_TEST);
    }
    glClear(GL_COLOR_BUFFER_BIT | (msaa ? GL_DEPTH_BUFFER_BIT : 0));
    for (int i = 0; i < count; ++i) {
        if (objects && i % 5 == 0) {
            int j = (i / 5) & 1;
            glBindBuffer(GL_ARRAY_BUFFER, j ? other : buf);
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0,
                                  (void *)(uintptr_t)(j*12*sizeof(float)));
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo[j]);
        }
        if (mode == 3 || both) {
            /* Rebind each tint twice in the uniform-only case. */
            int green = (mode == 3 ? i/2 : i) & 1;
            glUniform4f(tint, 1 - green, green, 0, 1);
        }
        if (both) {
            int dx = objects && ((i/5) & 1) ? SHIFT : 0;
            transform[12] = (13 + 14*(i%columns) - dx)*2.f/W - 1;
            transform[13] = (7.5f + 15*(i/columns))*2.f/H - 1;
            glUniformMatrix4fv(model, 1, GL_FALSE, transform);
            if (objects) glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
            else glDrawArrays(GL_TRIANGLES, 0, 3);
        } else if (mode == 4)
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (void *)(uintptr_t)(6*i));
        else
            glDrawArrays(GL_TRIANGLES, (mode == 5 ? count-1-i : i)*3, 3);
    }
    if (both) {
        /* These values belong to the next draw, not the pending tail. */
        transform[12] = objects ? -SHIFT*2.f/W : 0;
        transform[13] = 0;
        glUniformMatrix4fv(model, 1, GL_FALSE, transform);
        glUniform4f(tint, 0, 0, 1, 1);
    }
    if (msaa) glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &(GLenum){GL_DEPTH});
    int n = cz_gl_end_frame(ctx, NULL);
    unsigned us = (unsigned)(cz_time_us() - t);
    gl_native_stats end = cz_webgl_probe_native(ctx, false);
    const u16 *out = cz_gl_output(ctx);
    u16 *converted = NULL;
    unsigned bad = 0;
    if (mode == 9) {
        const u8 *rgba = cz_gl_output_rgba(ctx);
        if (!rgba || !(converted = cz_malloc(W * H * sizeof(*converted)))) return 7;
        for (int i = 0; i < W*H; ++i, rgba += 4) {
            bad += rgba[3] != 255;
            converted[i] = (rgba[0] >> 3 << 11) | (rgba[1] >> 2 << 5) | (rgba[2] >> 3);
        }
        out = converted;
    }
    if (!out) return 7;
    bad += out[0] != 0;
    if (!small) {
        bad += out[W*(H/2) + (mode ? 160 : 200)] != 0xf800;
        bad += out[W*(H/2) + (mode ? 200 : 160)] != 0;
    } else {
        /* 20 rows. The unused cells must remain black.
         * Detect the orientation at a cell occupied only in the first row. */
        bool flip = !out[W*7 + 13 + 14*(columns-1)];
        for (int i = 0; i < columns*20; ++i) {
            int y = 7 + 15*(i/columns);
            int x = 13 + 14*(i%columns);
            bool green = mode == 3 ? (i % 4 >= 2) : both && (i & 1);
            u16 expected = i >= count ? 0 : green ? 0x07e0 : 0xf800;
            bad += out[W*(flip ? H-1-y : y) + x] != expected;
        }
    }
    if (msaa) {
        /* A single-sample fallback would contain only solid primaries. */
        unsigned partial = 0;
        for (int i = 0; i < W*H; ++i)
            partial += out[i] && out[i] != 0xf800 && out[i] != 0x07e0;
        if (converted) cz_free(converted);
        bad += partial < (unsigned)count || !glIsEnabled(GL_MULTISAMPLE);
    } else if (both) {
        /* The pending state survives end_frame. Readback must drain earlier
         * draws without rolling the live program's uniforms back. */
        cz_gl_begin_frame(ctx);
        glClear(GL_COLOR_BUFFER_BIT);
        if (objects) glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
        else glDrawArrays(GL_TRIANGLES, 0, 3);
        glUniform4f(tint, 1, 0, 0, 1);
        u8 pixel[4] = {0};
        glReadPixels(W/2, H/2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        bad += pixel[0] || pixel[1] || pixel[2] != 255;
        if (objects) glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
        else glDrawArrays(GL_TRIANGLES, 0, 3);
        bad += cz_gl_end_frame(ctx, NULL) != 2;
        out = cz_gl_output(ctx);
        bad += !out || out[W*(H/2)+W/2] != 0xf800;
    }
    int error = glGetError();
    cz_tty_printf(tty, "matrix %s us=%u n=%d native=%u scalar=%u submits=%u bad=%u err=%d driver=%d\n",
                  names[mode], us, n, end.draws-start.draws, end.scalar_draws-start.scalar_draws,
                  end.submits-start.submits, bad, error, end.error);
    if (mode == 3 && !cz_is_emulated()) {
        unsigned runs = (count + 1) / 2;
        if (end.submits-start.submits != 1 || !cz_v3d_gl_record(runs-1, NULL) ||
            cz_v3d_gl_record(runs, NULL)) return 10;
    }
    if (objects && !cz_is_emulated() && (end.submits-start.submits != 1 ||
        end.draws-start.draws != (unsigned)count || end.scalar_draws != start.scalar_draws))
        return 9;
    return bad || error || n != count ? 8 : 0;
}

/* Each column reuses the same local grid with a different transform and
 * tint. Rewrite both client arrays in place between calls. A colour seam
 * in the last cell must split the two otherwise shared corners. */
static int matrix_grid_case(cz_tty_t *tty, cz_gl_ctx_t *ctx, int loc, int tint)
{
    gl_native_stats start = cz_webgl_probe_native(ctx, false);
    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    i16 xyz[4][3];
    u16 indices[3];
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, xyz);
    for (int col = 0; col < 8; ++col) {
        glUniform2f(loc, (float)(16*col-56), 0);
        glUniform3f(tint, 1, 1, col & 1);
        for (int row = 0; row < 8; ++row) {
            int y = 8*row - 32 - 3;
            for (int j = 0; j < 4; ++j) {
                xyz[j][0] = j == 0 || j == 3 ? -6 : 6;
                xyz[j][1] = y + (j < 2 ? 0 : 8);
                xyz[j][2] = 3;
            }
            indices[0] = 0; indices[1] = 1; indices[2] = 2;
            glVertexAttrib4Nub(1, 255, 0, 255, 255);
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
            indices[1] = 2; indices[2] = 3;
            if (row == 7) glVertexAttrib4Nub(1, 0, 255, 255, 255);
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
        }
    }
    memset(xyz, 0, sizeof xyz);
    memset(indices, 0, sizeof indices);
    glUniform2f(loc, 0, 48);
    if (cz_gl_end_frame(ctx, NULL) != 128 || glGetError()) return 8;
    const u16 *out = cz_gl_output(ctx);
    if (!out) return 9;
    unsigned bad = 0;
    for (int col = 0; col < 8; ++col) {
        u16 blue = (col & 1) ? 31 : 0;
        for (int row = 0; row < 8; ++row) {
            const u16 *cell = out + (7-row)*8*128 + 16*col;
            bad += cell[2*128 + 4] != ((row == 7 ? 0x07e0 : 0xf800) | blue);
            bad += cell[6*128 + 12] != (0xf800 | blue);
            bad += cell[4*128] != 0;
        }
    }
    gl_native_stats end = cz_webgl_probe_native(ctx, false);
    unsigned elements = end.indexed_elements - start.indexed_elements;
    unsigned vertices = end.indexed_vertices - start.indexed_vertices;
    unsigned submits = end.submits - start.submits;
    cz_tty_printf(tty,"matrix grid submits=%u elements=%u vertices=%u bad=%u\n",
                  submits, elements, vertices, bad);
    if (!cz_is_emulated() && (submits != 1 || end.draws-start.draws != 128 ||
        end.scalar_draws != start.scalar_draws || elements != 384 || !vertices || vertices >= elements))
        return 10;
    return bad ? 11 : 0;
}

/* Gather independent client meshes whose storage can be reused immediately.
 * The last setter must not affect a pending range. Test both full and
 * partial triangles by checking the interior and a clear gap. */
static int matrix_layer_case(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    cz_gl_begin_frame(ctx);
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec3 pos;attribute vec3 color;uniform vec2 offset;varying vec3 rgb;"
        "void main(){vec2 p=pos.xy+offset;gl_Position=vec4(p.x/64.,(p.y+pos.z)/32.,0.,1.);rgb=color;}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;varying vec3 rgb;uniform vec3 tint;"
        "void main(){gl_FragColor=vec4(tint*rgb,1.);}");
    if (!vs || !fs) return 1;
    unsigned program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "pos");
    glBindAttribLocation(program, 1, "color");
    glLinkProgram(program);
    int ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return 2;
    glUseProgram(program);
    int loc = glGetUniformLocation(program, "offset");
    int tint = glGetUniformLocation(program, "tint");
    if (loc < 0 || tint < 0) return 3;
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    for (int i = 0; i < 8; ++i) {
        i16 xyz[] = {-6,-9,3, 6,-9,3, 0,3,3};
        u16 idx[] = {0,1,2};
        glUniform2f(loc, (float)(16*i-56), 0);
        glUniform3f(tint, !(i&1), i&1, 1);
        glVertexAttribPointer(0, 3, GL_SHORT, false, 6, xyz);
        glVertexAttrib4Nub(1, 255, 255, i&2 ? 255 : 0, 255);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
        memset(xyz, 0, sizeof xyz);
        memset(idx, 0, sizeof idx);
    }
    glUniform2f(loc, 0, 32);
    if (cz_gl_end_frame(ctx, NULL) != 8 || glGetError()) return 4;
    const u16 *out = cz_gl_output(ctx);
    if (!out) return 5;
    unsigned bad = 0;
    for (int i = 0; i < 8; ++i) {
        u16 expected = ((i&1) ? 0x07e0 : 0xf800) | ((i&2) ? 31 : 0);
        bad += out[128*32 + 16*i + 8] != expected;
        bad += out[128*32 + 16*i] != 0;
    }
    gl_native_stats st = cz_webgl_probe_native(ctx, false);
    cz_tty_printf(tty,"matrix layer native=%u scalar=%u submits=%u bad=%u\n",
                  st.draws, st.scalar_draws, st.submits, bad);
    if (!cz_is_emulated() && (st.submits != 1 || st.draws != 8 || st.scalar_draws)) return 6;
    return bad ? 7 : matrix_grid_case(tty, ctx, loc, tint);
}

/* Reuse the same three indices and uniforms throughout. Old draws must
 * survive changes to both client memory and the captured buffer store. */
static int matrix_projection_storage(cz_gl_ctx_t *ctx, int offset)
{
    const u16 idx[] = {0,1,2};
    i16 xyz[] = {-880,-80,0, -720,-80,0, -800,80,0};
    i16 other[] = {-240,-80,0, -80,-80,0, -160,80,0};
    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform4f(offset, 0,0,0,0);
    gl_native_stats before = cz_webgl_probe_native(ctx, false);
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, xyz);
    glVertexAttrib4Nub(1, 255,0,0,255);
    const void *parts[] = {idx, NULL, idx, idx, idx};
    const int counts[] = {3, 0, 3, 3, 3};
    for (int i = 0; i < 4; ++i)
        glMultiDrawElements(GL_TRIANGLES, counts, GL_UNSIGNED_SHORT, parts, 5);

    /* No setter between the stable run and this in-place edit. */
    for (int j = 0; j < 9; j += 3) xyz[j] += 320;
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, other);
    glVertexAttrib4Nub(1, 0,255,0,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    glVertexAttrib4Nub(1, 0,0,255,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);

    unsigned buf = 0;
    glGenBuffers(1, &buf);
    if (!buf) return 10;
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    for (int j = 0; j < 9; j += 3) other[j] += 320;
    glBufferData(GL_ARRAY_BUFFER, sizeof other, other, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, NULL);
    glVertexAttrib4Nub(1, 255,255,0,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    for (int j = 0; j < 9; j += 3) other[j] += 320;
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof other, other);
    glVertexAttrib4Nub(1, 255,0,255,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    for (int j = 0; j < 9; j += 3) other[j] += 320;
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, other);
    glDeleteBuffers(1, &buf);
    glVertexAttrib4Nub(1, 0,255,255,255);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    if (cz_gl_end_frame(ctx, NULL) < 0 || glGetError()) return 11;
    const u16 *out = cz_gl_output(ctx);
    gl_native_stats after = cz_webgl_probe_native(ctx, false);
    if (!cz_is_emulated() && (after.reuse_hits - before.reuse_hits < 45 ||
        after.projected_triangles - before.projected_triangles != 22)) return 19;
    const u16 expected[] = {0xf800, 0xf800, 0x001f, 0xffe0, 0xf81f, 0x07ff};
    if (!out) return 12;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(expected); ++i)
        if (out[53*320+60+40*i] != expected[i] || out[53*320+80+40*i])
            return 13 + i;
    return 0;
}

/* A fully rejected middle range must not poison the next translation.
 * The last two draws also reuse the same client pointer with new data. */
static int matrix_projection_case(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    cz_gl_begin_frame(ctx);
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec3 pos;attribute vec3 color;"
        "uniform vec3 camera;uniform vec4 offset;varying vec3 rgb;"
        "void main(){vec2 p=pos.xy+offset.xy;"
        "vec2 r=vec2(p.x*camera.x-p.y*camera.y,p.x*camera.y+p.y*camera.x);"
        "vec2 h=trunc(pos.zz*vec2(.1666667,.5));"
        "vec2 d=trunc((trunc(r)+h-offset.zw)*camera.z);"
        "gl_Position=vec4(d*vec2(.00625,.01886792453),0.,1.);rgb=color;}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;varying vec3 rgb;void main(){gl_FragColor=vec4(rgb,1.);}");
    if (!vs || !fs) return 1;
    unsigned program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "pos");
    glBindAttribLocation(program, 1, "color");
    glLinkProgram(program);
    int ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return 2;
    glUseProgram(program);
    int offset = glGetUniformLocation(program, "offset");
    int camera = glGetUniformLocation(program, "camera");
    if (offset < 0 || camera < 0) return 3;
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,0);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform3f(camera, 1, 0, .125f);
    i16 xyz[] = {-80,-80,0, 80,-80,0, 0,80,0};
    const u16 idx[] = {0,1,2};
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, xyz);
    gl_native_stats start = cz_webgl_probe_native(ctx, false);
    for (int i = 0; i < 5; ++i) {
        if (i < 3) glUniform4f(offset, i == 0 ? -320 : i == 1 ? 2048 : 320, 0,0,0);
        if (i == 3) xyz[3] = -79;
        if (i == 4) xyz[3] = 80;
        glVertexAttrib4Nub(1, i ? 0 : 255, i == 4 ? 255 : 0, i == 2 ? 255 : 0, 255);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    }
    int n = cz_gl_end_frame(ctx, NULL);
    if (n < 0 || glGetError()) return 4;
    const u16 *out = cz_gl_output(ctx);
    if (!out) return 5;
    unsigned bad = (out[53*320+120] != 0xf800) + (out[53*320+200] != 0x07e0) +
                   (out[53*320+160] != 0);
    gl_native_stats end = cz_webgl_probe_native(ctx, false);
    unsigned rejected = end.rejected_triangles - start.rejected_triangles;
    unsigned projected = end.projected_triangles - start.projected_triangles;
    cz_tty_printf(tty, "matrix projection rejected=%u bad=%u projected=%u\n",
                  rejected, bad, projected);
    if (!cz_is_emulated() && (rejected != 2 || projected != 3 || n != 5 ||
                              end.scalar_draws != start.scalar_draws))
        return 6;
    if (bad) return 7;
    /* A fractional translation in the middle must drain the projected
     * vertices before the original shader consumes its own attributes. */
    cz_gl_begin_frame(ctx);
    glClear(GL_COLOR_BUFFER_BIT);
    for (int i = 0; i < 3; ++i) {
        glUniform4f(offset, i == 0 ? -320 : i == 1 ? .5f : 320, 0,0,0);
        glVertexAttrib4Nub(1, i == 0 ? 255 : 0, i == 1 ? 255 : 0, i == 2 ? 255 : 0, 255);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    }
    if (cz_gl_end_frame(ctx, NULL) < 0 || glGetError()) return 8;
    out = cz_gl_output(ctx);
    if (!out || out[53*320+120] != 0xf800 || out[53*320+160] != 0x07e0 ||
        out[53*320+200] != 0x001f) return 9;
    /* Alternating colours prevent vertex sharing. Cross both the original
     * 6144-vertex slab and the 16384-index limit. The first frame grows
     * after draining, the second must fit without changing draw order. */
    if (!cz_is_emulated()) {
        i16 small[] = {-24,-24,0, 24,-24,0, 0,24,0};
        for (int pass = 0; pass < 2; ++pass) {
            cz_gl_begin_frame(ctx);
            glClear(GL_COLOR_BUFFER_BIT);
            glUniform4f(offset, 0,0,0,0);
            glVertexAttribPointer(0, 3, GL_SHORT, false, 6, small);
            start = cz_webgl_probe_native(ctx, false);
            for (unsigned i = 0; i < 5500; ++i) {
                glVertexAttrib4Nub(1, (i & 1) ? 0 : 255, (i & 1) ? 255 : 0, 0, 255);
                glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
            }
            if (cz_gl_end_frame(ctx, NULL) < 0 || glGetError()) return 20;
            end = cz_webgl_probe_native(ctx, false);
            out = cz_gl_output(ctx);
            if (!out || out[53*320+160] != 0x07e0 || end.scalar_draws != start.scalar_draws ||
                end.projected_triangles - start.projected_triangles != 5500 ||
                (pass && end.submits - start.submits != 1)) return 21;
        }
    }
    /* Current colour remains observable even if a degenerate draw
     * consumed no vertices. A float setter must override a pending byte. */
    cz_gl_begin_frame(ctx);
    glVertexAttribPointer(0, 3, GL_SHORT, false, 6, xyz);
    glUniform4f(offset, 0,0,0,0);
    const u16 flat[] = {0,0,2};
    float rgba[4] = {0};
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < 3; ++i)
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
        glVertexAttrib4Nub(1, 17,51,255,255);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, flat);
        if (pass) glVertexAttrib4f(1, .25f, .5f, .75f, 1.f);
        glGetVertexAttribfv(1, GL_CURRENT_VERTEX_ATTRIB, rgba);
        if (pass ? (rgba[0] != .25f || rgba[1] != .5f || rgba[2] != .75f) :
                   (fabsf(rgba[0] - 17.f/255) > 1e-6f || fabsf(rgba[1] - .2f) > 1e-6f ||
                    rgba[2] != 1.f || rgba[3] != 1.f)) return 22;
    }
    if (cz_gl_end_frame(ctx, NULL) < 0 || glGetError()) return 23;
    glMultiDrawElements(GL_TRIANGLES, NULL, GL_UNSIGNED_SHORT, NULL, 0);
    if (glGetError()) return 24;
    const int invalid[] = {3, -1};
    const void *lists[] = {idx, idx};
    glMultiDrawElements(GL_TRIANGLES, invalid, GL_UNSIGNED_SHORT, lists, 2);
    if (glGetError() != GL_INVALID_VALUE) return 25;
    return matrix_projection_storage(ctx, offset);
}

static int probe_matrix(cz_tty_t *tty)
{
    cz_gl_ctx_t *layer = cz_gl_create_layer(128,64);
    if (!layer) return 1;
    int failed = matrix_layer_case(tty, layer);
    cz_gl_destroy(layer);
    if (failed) cz_tty_printf(tty, "matrix layer stage=%d\n", failed);
    layer = cz_gl_create_layer(320,106);
    if (!layer) return 1;
    int projection = matrix_projection_case(tty, layer);
    cz_gl_destroy(layer);
    if (projection) {
        cz_tty_printf(tty, "matrix projection stage=%d\n", projection);
        failed = 1;
    }
    for (int mode = 0; mode < (cz_is_emulated() ? 8 : 10); ++mode) {
        cz_gl_ctx_t *ctx = mode == 9 ? cz_gl_create_rgba(512,300) : cz_gl_create(mode == 8 ? 512 : 320,300);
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
