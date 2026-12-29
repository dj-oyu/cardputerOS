/* Dynamic indexing keeps all 512 vertex inputs live at once. The final
 * word in each stage participates in the rendered pixel. */
static int probe_uniforms(cz_tty_t *tty)
{
    int vertex = 0, fragment = 0;
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_VECTORS, &vertex);
    glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_VECTORS, &fragment);
    if (vertex != 128 || fragment != 16) return 1;
    const char *src[] = {
        "attribute vec3 p; uniform vec4 bank[128]; varying vec4 color;"
        "void main(){gl_Position=vec4(p.xy,0.,1.);color=bank[int(p.z)];}",
        "precision mediump float; varying vec4 color; uniform vec4 tint[16];"
        "void main(){gl_FragColor=color*tint[15];}"
    };
    unsigned program = glCreateProgram();
    for (int i = 0; i < 2; ++i) {
        unsigned sh = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh, 1, &src[i], NULL);
        glCompileShader(sh);
        int ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[128];
            glGetShaderInfoLog(sh, sizeof(log), NULL, log);
            cz_tty_printf(tty, "uniforms stage=%d %s\n", i, log);
            return 2+i;
        }
        glAttachShader(program, sh);
        glDeleteShader(sh);
    }
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    int ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return 4;
    glUseProgram(program);
    int first = glGetUniformLocation(program, "bank");
    int last = glGetUniformLocation(program, "bank[127]");
    int tint = glGetUniformLocation(program, "tint[15]");
    if (first < 0 || last < 0 || tint < 0 || glGetUniformLocation(program, "bank[128]") != -1)
        return 5;
    static const float values[512] = {[508]=1,1,0,1};
    glUniform4fv(first, 128, values);
    glUniform4f(tint, 0,1,1,1);
    float readback[4] = {0};
    glGetUniformfv(program, last, readback);
    if (memcmp(readback, values+508, sizeof(readback))) return 6;
    unsigned buffer = 0;
    const float data[] = {-1,-1,127, 1,-1,127, 0,1,127};
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    u8 pixel[4] = {0};
    glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    if (pixel[0] || pixel[1] != 255 || pixel[2]) return 7;
    glUniform4f(last, 0,0,1,1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    if (pixel[0] || pixel[1] || pixel[2] != 255) return 8;
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    return 0;
}
