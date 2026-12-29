/* Probe the six signed major axes at s=.25, t=.75. Each face has a
 * different red channel, with only its upper-left texel lit. */
static int check_cube_map(cz_tty_t *tty)
{
    const char *vs = "attribute vec2 p;void main(){gl_Position=vec4(p,0.0,1.0);}";
    const char *fs = "precision mediump float;uniform samplerCube env;uniform vec3 dir;"
                     "void main(){gl_FragColor=textureCube(env,dir);}";
    unsigned v = array_shader(tty, GL_VERTEX_SHADER, vs);
    unsigned f = array_shader(tty, GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 1;
    unsigned p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return 2;
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "env"), 3);
    int dir = glGetUniformLocation(p, "dir");
    unsigned tex = 0;
    glGenTextures(1, &tex);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glBindTexture(GL_TEXTURE_2D, tex);
    if (glGetError() != GL_INVALID_OPERATION) return 3;
    for (int i = 0; i < 6; ++i) {
        u8 pixels[16] = {0};
        pixels[8] = 32*(i+1);
        pixels[9] = pixels[11] = 255;
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+i, 0, GL_RGBA, 2, 2,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (i == 4) {
            glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
            if (glGetError() != GL_INVALID_OPERATION) return 4;
        }
    }
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    if (glGetError()) return 5;

    glViewport(0, 0, 8, 8);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    const float pos[] = {-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1};
    unsigned buf = 0;
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    static const int dirs[6][3] = {
        {2,-1,1}, {-2,-1,-1}, {-1,2,1}, {-1,-2,-1}, {-1,-1,2}, {1,-1,-2}
    };
    u8 rgba[4] = {0};
    for (int i = 0; i < 6; ++i) {
        glUniform3f(dir, dirs[i][0], dirs[i][1], dirs[i][2]);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glReadPixels(3, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        int red = 32*(i+1);
        if (rgba[0] < red-8 || rgba[0] > red+8 || rgba[1] != 255 || glGetError()) {
            cz_tty_printf(tty, "cube face %d rgb=%d,%d,%d\n", i, rgba[0], rgba[1], rgba[2]);
            return 6+i;
        }
    }
    unsigned fb = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 12;
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (glGetError() != GL_INVALID_OPERATION) return 13;
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glReadPixels(3, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return rgba[2] != 255 || glGetError() ? 14 : 0;
}
