/* The final tokens lie past both the former 4 KiB byte limit and line
 * 60,000. A failed replacement must leave that source intact. */
static int check_long_source(void)
{
    char pad[1024];
    memset(pad, '\n', sizeof(pad));
    const char *parts[66];
    int lengths[66];
    for (int i = 0; i < 64; ++i) {
        parts[i] = pad;
        lengths[i] = sizeof(pad);
    }
    parts[64] = "void main(){gl_Position=vec4(1.0);}";
    lengths[63] -= (int)strlen(parts[64]);
    lengths[64] = -1;
    parts[65] = " ";
    lengths[65] = 1;
    unsigned v = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(v, 65, parts, lengths);
    int n = 0;
    glGetShaderiv(v, GL_SHADER_SOURCE_LENGTH, &n);
    if (n != 65537 || glGetError()) return 30;
    glShaderSource(v, 66, parts, lengths);
    if (glGetError() != GL_INVALID_VALUE) return 31;
    glCompileShader(v);
    glGetShaderiv(v, GL_COMPILE_STATUS, &n);
    glDeleteShader(v);
    return n ? 0 : 32;
}

/* A boolean uniform shared by both stages must read back as 0 or 1 even
 * though its internal representation is a mask. */
static int check_bool_uniform(cz_tty_t *tty)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 pos; uniform bool on; varying float gain;"
        "void main(){gl_Position=vec4(pos,0.0,1.0);gain=on?1.0:0.0;}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float; uniform bool on; varying float gain;"
        "void main(){gl_FragColor=vec4(gain,on?1.0:0.0,0.0,1.0);}");
    if (!vs || !fs) return 21;
    unsigned p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    int count = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &count);
    if (!count) return 22;
    glUseProgram(p);
    int loc = glGetUniformLocation(p, "on");
    char name[16];
    unsigned type = 0;
    glGetActiveUniform(p, 0, sizeof(name), NULL, &count, &type, name);
    if (loc < 0 || type != GL_BOOL || count != 1 || strcmp(name, "on")) return 23;
    int iv = -1;
    float fv = -1;
    glGetUniformiv(p, loc, &iv);
    if (iv != 0) return 24;
    glUniform1i(loc, -7);
    glGetUniformfv(p, loc, &fv);
    if (fv != 1) return 25;
    glUniform1f(loc, -0.0f);
    glGetUniformiv(p, loc, &iv);
    if (iv != 0) return 26;
    glUniform1f(loc, -.25f);
    glGetUniformiv(p, loc, &iv);
    if (iv != 1 || glGetError()) return 27;
    glUniform2f(loc, 0, 0);
    if (glGetError() != GL_INVALID_OPERATION) return 28;

    const float pos[] = {-1,-1, 1,-1, 0,1};
    unsigned buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    u8 pixel[4] = {0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    return pixel[0] >= 248 && pixel[1] >= 248 && pixel[2] == 0 ? 0 : 29;
}

static int check_queries(cz_tty_t *tty)
{
    bool flags[4] = {0};
    glClearColor(0, .125f, 0, 1);
    glGetBooleanv(GL_COLOR_CLEAR_VALUE, flags);
    if (flags[0] || !flags[1] || flags[2] || !flags[3]) return 1;
    unsigned b = 0, t = 0, r = 0, f = 0;
    glGenBuffers(1, &b);
    glGenTextures(1, &t);
    glGenRenderbuffers(1, &r);
    glGenFramebuffers(1, &f);
    if (glIsBuffer(b) || glIsTexture(t) || glIsRenderbuffer(r) || glIsFramebuffer(f)) return 2;
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBindTexture(GL_TEXTURE_2D, t);
    glBindRenderbuffer(GL_RENDERBUFFER, r);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    if (!glIsBuffer(b) || !glIsTexture(t) || !glIsRenderbuffer(r) || !glIsFramebuffer(f)) return 3;
    int v = -1, w = -1;
    glBufferData(GL_ARRAY_BUFFER, 48, NULL, GL_DYNAMIC_DRAW);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &v);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_USAGE, &w);
    if (v != 48 || w != GL_DYNAMIC_DRAW) return 4;
    glVertexAttribPointer(2, 2, GL_FLOAT, false, 0, (void *)4);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    void *offset = NULL;
    glGetVertexAttribPointerv(2, GL_VERTEX_ATTRIB_ARRAY_POINTER, &offset);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &v);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &w);
    if (offset != (void *)4 || (unsigned)v != b || w != 0) return 5;
    float vec[4] = {0};
    int ivec[4] = {0};
    glVertexAttrib4Nub(2, 0, 127, 255, 64);
    glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, vec);
    if (memcmp(vec, (float[]){0,127.f/255,1,64.f/255}, sizeof(vec))) return 16;
    glVertexAttrib3fv(2, (float[]){1,2,3});
    glGetVertexAttribfv(2, GL_CURRENT_VERTEX_ATTRIB, vec);
    glVertexAttrib1f(2, -2);
    glGetVertexAttribiv(2, GL_CURRENT_VERTEX_ATTRIB, ivec);
    if (memcmp(vec, (float[]){1,2,3,1}, sizeof(vec)) ||
        memcmp(ivec, (int[]){-2,0,0,1}, sizeof(ivec))) return 6;
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, vec);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &v);
    if (vec[0] != GL_CLAMP_TO_EDGE || v != GL_CLAMP_TO_EDGE) return 7;
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGB565, 16, 8);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &v);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_GREEN_SIZE, &w);
    if (v != 16 || w != 6) return 8;
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, r);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                           GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &v);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                           GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &w);
    if (v != GL_RENDERBUFFER || (unsigned)w != r) return 9;
    unsigned cube = 0;
    glGenTextures(1, &cube);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
    glTexParameterf(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);
    glGetTexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, &v);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &w);
    if (v != GL_MIRRORED_REPEAT || w != GL_CLAMP_TO_EDGE) return 19;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, cube, 0);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                           GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE, &v);
    if (v != GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) return 20;
    glDeleteTextures(1, &cube);
    glDeleteRenderbuffers(1, &r);
    glDeleteFramebuffers(1, &f);
    glDeleteTextures(1, &t);
    glDeleteBuffers(1, &b);
    if (glIsBuffer(b) || glIsTexture(t) || glIsRenderbuffer(r) || glIsFramebuffer(f)) return 10;

    unsigned p = glCreateProgram(), s = glCreateShader(GL_VERTEX_SHADER), attached = 0;
    const char *src = "void main(){gl_Position=vec4(0.0);}";
    char text[5];
    glShaderSource(s, 1, &src, NULL);
    glAttachShader(p, s);
    glDeleteShader(s);
    glGetShaderSource(s, sizeof(text), &v, text);
    glGetAttachedShaders(p, 1, &w, &attached);
    if (!glIsProgram(p) || !glIsShader(s) || attached != s || w != 1 ||
        v != 4 || memcmp(text, "void", 5)) return 11;
    glDeleteProgram(p);
    if (glIsProgram(p) || glIsShader(s)) return 12;
    glHint(GL_GENERATE_MIPMAP_HINT, GL_NICEST);
    glGetIntegerv(GL_GENERATE_MIPMAP_HINT, &w);
    glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &v);
    glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, &w);
    if (v != 0 || w != GL_NICEST || glGetError()) return 13;
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, 0, NULL);
    if (glGetError() != GL_INVALID_ENUM) return 14;
    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, 0, NULL);
    if (glGetError() != GL_INVALID_ENUM) return 15;
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &v);
    if (glGetError() != GL_INVALID_OPERATION) return 16;
    glGetVertexAttribiv(~0u, GL_VERTEX_ATTRIB_ARRAY_SIZE, &v);
    if (glGetError() != GL_INVALID_VALUE) return 17;
    glHint(GL_GENERATE_MIPMAP_HINT, GL_TEXTURE_2D);
    if (glGetError() != GL_INVALID_ENUM) return 18;
    int stage = check_long_source();
    return stage ? stage : check_bool_uniform(tty);
}
