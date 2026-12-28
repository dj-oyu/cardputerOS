/* Exercise the public GL interface. In particular, a failed compile must
 * never masquerade as a successful negative linker test. */
static unsigned array_shader(cz_tty_t *tty, unsigned kind, const char *source)
{
    unsigned s = glCreateShader(kind);
    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    int ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (ok) return s;
    char log[160] = {0};
    glGetShaderInfoLog(s, sizeof(log), NULL, log);
    cz_tty_printf(tty, "array compile %x: %s\n", kind, log);
    return 0;
}

static int check_arrays(cz_tty_t *tty)
{
    const char *vs =
        "attribute vec2 pos; uniform mat3 basis[2]; uniform vec2 gain[2];"
        "varying vec2 channel[2]; varying float blue;"
        "void main(){vec3 p=basis[0]*vec3(pos,1.0);"
        "gl_Position=vec4((basis[1]*p).xy,0.0,1.0);"
        "channel[0]=gain[0]*(pos.x*0.5+0.5);"
        "channel[1]=gain[1]*(pos.y*0.5+0.5); blue=0.25;}";
    /* Varying declaration order deliberately differs across the link. */
    const char *fs =
        "precision mediump float; varying float blue; varying vec2 channel[2];"
        "uniform vec2 gain[2];"
        "void main(){gl_FragColor=vec4(channel[0].x,channel[1].y,blue+gain[1].x,1.0);}";
    unsigned v = array_shader(tty, GL_VERTEX_SHADER, vs);
    unsigned f = array_shader(tty, GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 1;
    unsigned p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[160] = {0};
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        cz_tty_printf(tty, "array link: %s\n", log);
        return 2;
    }
    glUseProgram(p);
    int n = 0, longest = 0, seen = 0;
    glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &n);
    glGetProgramiv(p, GL_ACTIVE_UNIFORM_MAX_LENGTH, &longest);
    if (n != 2 || longest != sizeof("basis[0]")) return 3;
    for (int i = 0; i < n; ++i) {
        char name[32] = {0};
        int length = 0, count = 0;
        unsigned type = 0;
        glGetActiveUniform(p, i, sizeof(name), &length, &count, &type, name);
        if (count != 2 || length != (int)strlen(name)) return 4;
        if (!strcmp(name, "gain[0]") && type == GL_FLOAT_VEC2) seen |= 1;
        if (!strcmp(name, "basis[0]") && type == GL_FLOAT_MAT3) seen |= 2;
    }
    int a = glGetUniformLocation(p, "gain"), b = glGetUniformLocation(p, "gain[1]");
    int m = glGetUniformLocation(p, "basis"), tail = glGetUniformLocation(p, "basis[1]");
    if (seen != 3 || a < 0 || b < 0 || a == b || m < 0 || tail < 0 || tail == m ||
        glGetUniformLocation(p, "gain[0]") != a || glGetUniformLocation(p, "gain[2]") != -1 ||
        glGetUniformLocation(p, "gain[-1]") != -1 || glGetUniformLocation(p, "gain[1]x") != -1 ||
        glGetError()) return 5;
    glUniform1f(b, 1);
    if (glGetError() != GL_INVALID_OPERATION) return 6;
    const float gain[] = {1,0, 0,1};
    const float basis[] = {.5f,0,0, 0,1,0, 0,0,1,  2,0,0, 0,1,0, 0,0,1};
    glUniform2fv(a, 2, gain);
    glUniformMatrix3fv(m, 2, GL_FALSE, basis);
    float check[9] = {0};
    glGetUniformfv(p, tail, check);
    if (memcmp(check, basis + 9, sizeof(check)) || glGetError()) return 7;

    const float pos[] = {-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1};
    unsigned buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), NULL, GL_STREAM_DRAW);
    /* Replace an existing stream without exposing its previous contents. */
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STREAM_DRAW);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), NULL, GL_STREAM_DRAW);
    u8 bytes[sizeof(pos)];
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(bytes), bytes);
    for (unsigned i = 0; i < sizeof(bytes); ++i) if (bytes[i]) return 26;
    const unsigned invalid[] = {GL_MAP_READ_BIT | GL_MAP_INVALIDATE_RANGE_BIT,
                                GL_MAP_READ_BIT | GL_MAP_INVALIDATE_BUFFER_BIT,
                                GL_MAP_READ_BIT | GL_MAP_UNSYNCHRONIZED_BIT,
                                GL_MAP_READ_BIT | GL_MAP_FLUSH_EXPLICIT_BIT,
                                GL_MAP_INVALIDATE_BUFFER_BIT};
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(invalid); ++i)
        if (glMapBufferRange(GL_ARRAY_BUFFER, 0, 4, invalid[i]) ||
            glGetError() != GL_INVALID_OPERATION) return 27;
    if (glMapBufferRange(GL_ARRAY_BUFFER, 0, 4, GL_MAP_WRITE_BIT | 0x8000) ||
        glGetError() != GL_INVALID_VALUE) return 28;
    const int flags = GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT |
                      GL_MAP_FLUSH_EXPLICIT_BIT | GL_MAP_UNSYNCHRONIZED_BIT;
    u8 *part = glMapBufferRange(GL_ARRAY_BUFFER, 8, 12, flags);
    if (!part) return 29;
    const int props[] = {GL_BUFFER_MAPPED, GL_BUFFER_MAP_OFFSET, GL_BUFFER_MAP_LENGTH,
                         GL_BUFFER_ACCESS_FLAGS};
    const int values[] = {1,8,12,flags};
    int value;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(props); ++i) {
        glGetBufferParameteriv(GL_ARRAY_BUFFER, props[i], &value);
        if (value != values[i]) return 30;
    }
    memset(part, 0x3c, 12);
    glFlushMappedBufferRange(GL_ARRAY_BUFFER, 4, 9);
    if (glGetError() != GL_INVALID_VALUE) return 31;
    glFlushMappedBufferRange(GL_ARRAY_BUFFER, 0, 12);
    if (!glUnmapBuffer(GL_ARRAY_BUFFER) || glGetError()) return 32;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(props); ++i) {
        glGetBufferParameteriv(GL_ARRAY_BUFFER, props[i], &value);
        if (value) return 33;
    }
    glGetBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(bytes), bytes);
    for (unsigned i = 0; i < sizeof(bytes); ++i)
        if (bytes[i] != (i >= 8 && i < 20 ? 0x3c : 0)) return 34;
    void *mapped = glMapBufferRange(GL_ARRAY_BUFFER, 0, sizeof(pos),
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
    if (!mapped) return 14;
    glFlushMappedBufferRange(GL_ARRAY_BUFFER, 0, 4);
    if (glGetError() != GL_INVALID_OPERATION) return 35;
    memcpy(mapped, pos, sizeof(pos));
    if (glMapBufferRange(GL_ARRAY_BUFFER, 0, 4, GL_MAP_READ_BIT) ||
        glGetError() != GL_INVALID_OPERATION) return 15;
    if (!glUnmapBuffer(GL_ARRAY_BUFFER)) return 16;
    if (glMapBufferRange(GL_ARRAY_BUFFER, sizeof(pos), 4, GL_MAP_WRITE_BIT) ||
        glGetError() != GL_INVALID_VALUE) return 17;
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    /* A deferred clear must preserve its original color across a state
     * change, even when no geometry is submitted before readback. */
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(0, 0, 0, 1);
    u8 clear[4] = {0};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, clear);
    if (clear[0] != 255 || clear[1] || clear[2] || clear[3] != 255) return 18;
    for (int i = 0; i < 2; ++i) {
        /* A single update to element one changes both stages, leaving
         * element zero (red) and both matrices untouched. */
        if (i) glUniform2f(b, .5f, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        u8 rgba[4] = {0};
        glReadPixels(16, 48, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        int green = i ? 0 : 193, blue = i ? 191 : 64;
        if (rgba[0] < 57 || rgba[0] > 74 || rgba[1] < green - 9 || rgba[1] > green + 9 ||
            rgba[2] < blue - 9 || rgba[2] > blue + 9 || rgba[3] != 255) {
            cz_tty_printf(tty, "array draw %d rgba=%u,%u,%u,%u\n", i, rgba[0], rgba[1], rgba[2], rgba[3]);
            return 8 + i;
        }
    }
    /* Reuse the validated layout, then invalidate each of the properties
     * that could otherwise hide an overrun or a mapped VBO on a hot draw. */
    if (!glMapBufferRange(GL_ARRAY_BUFFER, 0, 4, GL_MAP_WRITE_BIT)) return 19;
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError() != GL_INVALID_OPERATION || !glUnmapBuffer(GL_ARRAY_BUFFER)) return 20;
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos) - sizeof(float), pos, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError() != GL_INVALID_OPERATION) return 21;
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError()) return 22;
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, (void *)sizeof(float));
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError() != GL_INVALID_OPERATION) return 23;
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError()) return 24;
    unsigned vao;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, (void *)sizeof(float));
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError() != GL_INVALID_OPERATION) return 25;
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
    const char *bad[] = {
        "precision mediump float; varying vec2 channel[3]; void main(){gl_FragColor=vec4(channel[2],0.0,1.0);}",
        "precision mediump float; uniform vec2 gain[1]; void main(){gl_FragColor=vec4(gain[0],0.0,1.0);}"
    };
    for (int i = 0; i < 2; ++i) {
        unsigned other = glCreateProgram(), s = array_shader(tty, GL_FRAGMENT_SHADER, bad[i]);
        if (!s) return 10 + i;
        glAttachShader(other, v);
        glAttachShader(other, s);
        glLinkProgram(other);
        glGetProgramiv(other, GL_LINK_STATUS, &ok);
        if (ok) return 12 + i;
    }
    return 0;
}
