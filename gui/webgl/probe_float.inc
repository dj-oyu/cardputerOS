/* Shader math maps negative, >1 and sub-byte inputs into display range.
 * A normalized upload or an RGBA8 round-trip in the VM fails every channel. */
static int probe_float(cz_tty_t *tty)
{
    unsigned v = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}");
    unsigned f = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision highp float;uniform sampler2D field;"
        "void main(){gl_FragColor=texture2D(field,vec2(.5))*vec4(-.25,.25,256.,1.);}");
    unsigned p = glCreateProgram();
    if (!p || !v || !f) return 1;
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return 2;
    glUseProgram(p);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    const float pos[] = {-1,-1,1,-1,1,1, -1,-1,1,1,-1,1};
    unsigned buf, tex;
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    const float full[] = {-1,2,0,1, -3,4,1.f/512,1};
    const u16 half[] = {0xbc00,0x4000,0,0x3c00, 0xc200,0x4400,0x1800,0x3c00};
    for (int i = 0; i < 2; ++i) {
        int type = i ? GL_HALF_FLOAT_OES : GL_FLOAT;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, type, NULL);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, type, i ? (const void *)half : full);
        glGenerateMipmap(GL_TEXTURE_2D);
        if (glGetError()) return 3 + i;
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        u8 pixel[4] = {0};
        glReadPixels(16, 24, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        if (glGetError() || pixel[0] < 118 || pixel[0] > 138 ||
            pixel[1] < 181 || pixel[1] > 201 || pixel[2] < 54 || pixel[2] > 74) {
            cz_tty_printf(tty, "float texture %d rgb=%u,%u,%u\n", type, pixel[0], pixel[1], pixel[2]);
            return 5 + i;
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        if (glGetError() != GL_INVALID_OPERATION) return 7 + i;
    }
    unsigned fb;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ? 0 : 9;
}
