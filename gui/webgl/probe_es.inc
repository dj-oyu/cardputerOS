/* A non-symmetric per-instance translation exposes transposed matrices.
 * Read back both the captured clip coordinates and the final pixels. */
static int probe_es(cz_tty_t *tty, cz_gl_ctx_t *c)
{
    const char *src[] = {
        "#version 300 es\nlayout(location=2) in mat4 model; in vec2 pos;"
        "layout(std140) uniform Camera { mat2 view; vec2 offset; } cam;"
        "out vec2 uv; void main(){uv=cam.view*pos+cam.offset;gl_Position=model*vec4(uv,0.,1.);}",
        "#version 300 es\nprecision highp float; in vec2 uv; uniform uint green;"
        "layout(location=0) out vec4 color; void main(){color=vec4(0.,float(green),0.,1.);}"
    };
    unsigned p = glCreateProgram();
    for (unsigned i = 0; i < 2; ++i) {
        unsigned sh = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh, 1, &src[i], NULL);
        glCompileShader(sh);
        int ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) return 1 + i;
        glAttachShader(p, sh);
        glDeleteShader(sh);
    }
    const char *capture[] = {"gl_Position", "uv"};
    glTransformFeedbackVaryings(p, 2, capture, GL_INTERLEAVED_ATTRIBS);
    glBindAttribLocation(p, 1, "model");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok || glGetAttribLocation(p, "model") != 2 || glGetAttribLocation(p, "pos") != 0) return 3;
    unsigned type = 0;
    int count = 0;
    char name[16];
    glGetActiveAttrib(p, 0, sizeof(name), NULL, &count, &type, name);
    if (count != 1 || type != GL_FLOAT_MAT4 || strcmp(name, "model")) return 4;
    glUseProgram(p);
    int loc = glGetUniformLocation(p, "green");
    unsigned value = 0;
    glUniform1ui(loc, 0xf0000001u);
    glGetUniformuiv(p, loc, &value);
    if (loc < 0 || value != 0xf0000001u) return 5;
    glUniform1ui(loc, 1);
    unsigned camera = glGetUniformBlockIndex(p, "Camera");
    if (camera == GL_INVALID_INDEX || glGetUniformLocation(p, "Camera.view") != -1) return 6;
    glUniformBlockBinding(p, camera, 1);
    glGetActiveUniformBlockName(p, camera, sizeof name, NULL, name);
    if (strcmp(name, "Camera")) return 15;
    int bytes = 0, binding = 0, offsets[2] = {0}, strides[2] = {0};
    unsigned members[3];
    glGetUniformIndices(p, 3, (const char *[]){"Camera.view","Camera.offset","missing"}, members);
    if (members[2] != GL_INVALID_INDEX) return 16;
    glGetActiveUniformBlockiv(p, camera, GL_UNIFORM_BLOCK_DATA_SIZE, &bytes);
    glGetActiveUniformBlockiv(p, camera, GL_UNIFORM_BLOCK_BINDING, &binding);
    glGetActiveUniformsiv(p, 2, members, GL_UNIFORM_OFFSET, offsets);
    glGetActiveUniformsiv(p, 2, members, GL_UNIFORM_MATRIX_STRIDE, strides);
    if (bytes != 48 || binding != 1 || offsets[0] || offsets[1] != 32 ||
        strides[0] != 16 || strides[1]) return 17;
    unsigned buffers[4];
    glGenBuffers(4, buffers);
    const float block[] = {1,0,99,99, 0,1,99,99, 0,.125f,99,99};
    glBindBuffer(GL_UNIFORM_BUFFER, buffers[0]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(block), block, GL_STATIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, buffers[0]);
    const float vertices[] = {-.375f,-.5f, .375f,-.5f, 0,.5f};
    glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    const float models[] = {
        1,0,0,0, 0,1,0,0, 0,0,1,0, -.5f,0,0,1,
        1,0,0,0, 0,1,0,0, 0,0,1,0,  .5f,0,0,1
    };
    glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(models), models, GL_STATIC_DRAW);
    for (unsigned j = 0; j < 4; ++j) {
        glVertexAttribPointer(2+j, 4, GL_FLOAT, false, 64, (const void *)(uintptr_t)(16*j));
        glVertexAttribDivisor(2+j, 1);
        glEnableVertexAttribArray(2+j);
    }
    float result[36] = {0};
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffers[3]);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(result), NULL, GL_STATIC_DRAW);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffers[3]);
    glDisable(GL_CULL_FACE);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned paused;
    glGenTransformFeedbacks(1, &paused);
    glBeginTransformFeedback(GL_TRIANGLES);
    glPauseTransformFeedback();
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, paused);
    int active = 1;
    glGetIntegerv(GL_TRANSFORM_FEEDBACK_ACTIVE, &active);
    if (active) return 18;
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
    glResumeTransformFeedback();
    glDeleteTransformFeedbacks(1, &paused);
    cz_webgl_probe_native(c, true);
    u64 start = cz_time_us();
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2);
    glEndTransformFeedback();
    glFinish();
    unsigned cpu = cz_time_us() - start;
    float ref[36];
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(ref), ref);
    memset(result, 0, sizeof(result));
    glBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(result), result);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    cz_webgl_probe_native(c, false);
    glBeginTransformFeedback(GL_TRIANGLES);
    start = cz_time_us();
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2);
    glEndTransformFeedback();
    glFinish();
    gl_native_stats st = cz_webgl_probe_native(c, false);
    cz_tty_printf(tty,"feedback cpu_us=%u auto_us=%u jobs=%u rc=%d\n",
                  cpu, (unsigned)(cz_time_us()-start), st.feedback_jobs, st.error);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(result), result);
    for (unsigned i = 0; i < 36; ++i) if (ref[i] != result[i]) return 18;
    for (int i = 0; i < 6; ++i) {
        float x = vertices[2*(i%3)], y = vertices[2*(i%3)+1] + .125f;
        const float *v = &result[6*i];
        if (v[0] != x + (i < 3 ? -.5f : .5f) || v[1] != y || v[2] != 0 ||
            v[3] != 1 || v[4] != x || v[5] != y) return 7 + i;
    }
    for (int x = 16; x <= 48; x += 16) {
        u8 pixel[4] = {0};
        glReadPixels(x, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        if (pixel[0] || pixel[1] != (x == 32 ? 0 : 255) || pixel[2]) return 13;
    }
    glUseProgram(0);
    glDeleteBuffers(4, buffers);
    /* Conflict on the final column must fail even with an explicit first
     * location. The layout qualifier wins over glBindAttribLocation. */
    glBindAttribLocation(p, 5, "pos");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glDeleteProgram(p);
    return ok ? 14 : 0;
}
