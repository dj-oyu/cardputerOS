/* Distinguish word-accurate unsigned evaluation from float conversion:
 * x and x+1 round to the same binary32 value, but drive different colors. */
static int probe_uint(cz_tty_t *tty)
{
    const char *src[] = {
        "#version 300 es\nlayout(location=0) in vec2 p;"
        "uniform uint seed;out float vsOK;"
        "void main(){vsOK=float((seed+1u)==0u);gl_Position=vec4(p,0.,1.);}",
        "#version 300 es\nprecision highp float;precision highp int;"
        "layout(std140) uniform Words { uvec2 base; uint shift; } words;"
        "uniform uvec2 data; in float vsOK; out vec4 color;"
        "void main(){uint x=data.x;uint y=data.y;"
        "bool a=(x==words.base.x)&&((x>>words.shift)==15u)&&((x&255u)==1u);"
        "bool b=(y>0x7fffffffu)&&((y*3u)==0x80000009u)&&"
        "((y/3u)*3u+y%3u==y)&&(x!=words.base.y);"
        "color=vec4(float(a),float(b),vsOK,uintBitsToFloat(0x3f800000u));}"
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
            cz_tty_printf(tty, "uint stage=%d %s\n", i, log);
            return 1+i;
        }
        glAttachShader(program, sh);
        glDeleteShader(sh);
    }
    glLinkProgram(program);
    int ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return 3;
    glUseProgram(program);
    unsigned words = glGetUniformBlockIndex(program, "Words");
    int seed = glGetUniformLocation(program, "seed");
    int data = glGetUniformLocation(program, "data");
    if (words == GL_INVALID_INDEX || seed < 0 || data < 0) return 4;
    glUniform1ui(seed, ~0u);
    unsigned buffers[2];
    glGenBuffers(2, buffers);
    const u32 block[] = {0xf0000001u, 0xf0000002u, 28, 0};
    glBindBuffer(GL_UNIFORM_BUFFER, buffers[0]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(block), block, GL_STATIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, buffers[0]);
    glUniformBlockBinding(program, words, 2);
    const float vertices[] = {-1,-1, 1,-1, 0,1};
    glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,1);
    for (int i = 0; i < 2; ++i) {
        unsigned value[] = {block[i], 0x80000003u}, readback[2] = {0};
        glUniform2uiv(data, 1, value);
        glGetUniformuiv(program, data, readback);
        if (memcmp(readback, value, sizeof(value))) return 5;
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        u8 pixel[4] = {0};
        glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
        if (pixel[0] != (i ? 0 : 255) || pixel[1] != pixel[0] || pixel[2] != 255) {
            cz_tty_printf(tty, "uint pass=%d rgb=%u,%u,%u\n", i,pixel[0],pixel[1],pixel[2]);
            return 6+i;
        }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(2, buffers);
    return 0;
}
