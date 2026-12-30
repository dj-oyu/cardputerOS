static int probe_budget(cz_gl_ctx_t *c)
{
    unsigned cube;
    glGenTextures(1, &cube);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
    /* A separate live buffer ensures the mip chain crosses the default limit. */
    unsigned vbo;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, 4096, NULL, GL_STATIC_DRAW);
    for (int face = 0; face < 6; ++face)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA,
                     512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    if (glGetError()) return 1;
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    if (glGetError() != GL_OUT_OF_MEMORY) return 2;
    cz_gl_set_limits(c, 64u*1024*1024, ~0u);
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    return glGetError() ? 3 : 0;
}

/* Identical pixel oracle on QEMU and VC4. Require the GPU counters too
 * so a silent software fallback cannot pass on hardware. */
static int probe_passes(cz_tty_t *tty, cz_gl_ctx_t *c)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 p;uniform float z;void main(){gl_Position=vec4(p,z,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;uniform vec4 colour;void main(){gl_FragColor=colour;}");
    unsigned p = glCreateProgram(), vbo, tex, fb;
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glUseProgram(p);
    int z = glGetUniformLocation(p, "z"), col = glGetUniformLocation(p, "colour");
    if (z < 0 || col < 0) return 1;
    const float xy[] = {-1,-1, 1,-1, -1,1};
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof xy, xy, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glViewport(16, 8, 32, 32);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (int i = 0; i < 4; ++i) {
        if (i == 2) {
            glDisable(GL_DEPTH_TEST);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        if (i == 3) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,32,32,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
            glGenFramebuffers(1, &fb);
            glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            glViewport(0,0,32,32);
            glDisable(GL_BLEND);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glUniform1f(z, i ? .5f : -.5f);
        glUniform4f(col, !i, i == 1 || i == 3, i == 2, i >= 2 ? .5f : 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        u8 a[4] = {0}, b[4] = {0};
        glReadPixels(i == 3 ? 4 : 20, i == 3 ? 4 : 12, 1,1,GL_RGBA,GL_UNSIGNED_BYTE,a);
        glReadPixels(4,28,1,1,GL_RGBA,GL_UNSIGNED_BYTE,b);
        gl_native_stats st = cz_webgl_probe_native(c, false);
        cz_tty_printf(tty, "pass=%d rgba=%u,%u,%u,%u native=%u rc=%d\n",
                      i,a[0],a[1],a[2],a[3],st.draws,st.error);
        if (b[0] || b[1] || b[2]) return 10+i;
        if (i <= 1 && (a[0]<245 || a[1] || a[2])) return 20+i;
        if (i == 2 && (a[0]<115 || a[0]>140 || a[1] || a[2]<115 || a[2]>140)) return 22;
        if (i == 3 && (a[0] || a[1]<245 || a[2] || a[3]<126 || a[3]>129)) return 23;
    }
    glDrawBuffers(1, (int[]){GL_NONE});
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform4f(col,1,0,0,1);
    glDrawArrays(GL_TRIANGLES,0,3);
    u8 kept[4] = {0};
    glReadPixels(4,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,kept);
    if (kept[0] || kept[1] < 245 || kept[3] < 126 || kept[3] > 129) return 24;
    return !cz_is_emulated() && cz_webgl_probe_native(c,false).draws != 4 ? 30 : 0;
}
