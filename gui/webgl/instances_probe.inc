/* Instance offsets change every two draws. The outer two triangles must
 * both survive, with no geometry in the gap between them. */
static int check_instances(cz_tty_t *tty)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 pos; attribute float shift;"
        "void main(){gl_Position=vec4(pos.x+shift,pos.y,0.0,1.0);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float; void main(){gl_FragColor=vec4(0.0,1.0,0.0,1.0);}");
    if (!vs || !fs) return 1;
    unsigned prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "pos");
    glBindAttribLocation(prog, 1, "shift");
    glLinkProgram(prog);
    int linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) return 2;
    glUseProgram(prog);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    unsigned vao = 0, buf[3] = {0};
    glGenVertexArrays(1, &vao);
    if (!vao || glIsVertexArray(vao)) return 3;
    glBindVertexArray(vao);
    if (!glIsVertexArray(vao)) return 4;
    glGenBuffers(3, buf);
    const float pos[] = {-.25f,-.5f, .25f,-.5f, 0,.5f}, shift[] = {-.5f, .5f};
    const u8 idx[] = {0, 1, 2};
    glBindBuffer(GL_ARRAY_BUFFER, buf[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, buf[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(shift), shift, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 1, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 2);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf[2]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
    glBindVertexArray(0);
    int value = -1;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &value);
    if (value) return 5;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &value);
    if ((unsigned)value != buf[1]) return 6;
    /* A deleted name can be reused while an unbound VAO retains storage. */
    glDeleteBuffers(3, buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf[0]);
    glBindVertexArray(vao);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &value);
    if ((unsigned)value != buf[2] || glGetError()) return 7;
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 0);
    glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL, 5);
    if (glGetError() != GL_INVALID_OPERATION) return 8;
    u8 rgba[4] = {0};
    glReadPixels(16, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (rgba[1]) return 9;
    for (int indexed = 0; indexed <= 1; ++indexed) {
        glClear(GL_COLOR_BUFFER_BIT);
        if (indexed) glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL, 3);
        else glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 3);
        for (int x = 16; x <= 48; x += 16) {
            glReadPixels(x, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            if ((x == 32 ? rgba[1] > 8 : rgba[1] < 247) || glGetError()) return 10 + indexed;
        }
    }
    glDeleteVertexArrays(1, &vao);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &value);
    if (value || glIsVertexArray(vao)) return 12;
    glBindVertexArray(vao);
    if (glGetError() != GL_INVALID_OPERATION) return 13;
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, -1);
    return glGetError() == GL_INVALID_VALUE ? 0 : 14;
}
