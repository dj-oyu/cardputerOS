/* Two premultiplied triangles must survive separate native submissions. */
static int check_rgba(cz_tty_t *tty, cz_gl_ctx_t *c)
{
    int alpha = 0;
    glGetIntegerv(GL_ALPHA_BITS, &alpha);
    if (alpha != 8) return 11;
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 p;void main(){gl_Position=vec4(p,0.,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;uniform vec4 colour;void main(){gl_FragColor=colour;}");
    if (!vs || !fs) return 1;
    unsigned p = glCreateProgram(), buffer = 0;
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    glUseProgram(p);
    int loc = glGetUniformLocation(p, "colour");
    if (loc < 0) return 2;
    const float xy[] = {-1,-1, 0,-1, -.5f,1, 0,-1, 1,-1, .5f,1};
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(xy), xy, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glCullFace(GL_BACK);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform4f(loc, .5f, 0, 0, .5f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUniform4f(loc, 0, .25f, 0, .25f);
    glDrawArrays(GL_TRIANGLES, 3, 3);
    if (cz_gl_end_frame(c, NULL) < 0 || glGetError()) return 3;
    const u8 *out = cz_gl_output_rgba(c);
    if (!out || cz_gl_output(c)) return 4;
    u8 pix[4];
    for (int i = 0; i < 2; ++i) {
        int x = 16 + i*32;
        glReadPixels(x, 24, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pix);
        int expected = i ? 64 : 128;
        if (memcmp(pix, out + 4*(39*64+x), 4) || pix[i] < expected-1 ||
            pix[i] > expected+1 || pix[3] != pix[i] || pix[1-i] || pix[2]) {
            cz_tty_printf(tty, "rgba x=%d value=%u,%u,%u,%u native=%u\n",
                          x, pix[0], pix[1], pix[2], pix[3], cz_webgl_probe_native(c, false).draws);
            return 5+i;
        }
    }
    if (out[3] || glGetError()) return 7;
    gl_native_stats stats = cz_webgl_probe_native(c, false);
    if (!cz_is_emulated() && stats.draws != 2) return 8;
    if (cz_gl_resize(c, 15, 9) || !cz_gl_output_rgba(c)) return 9;
    glClearColor(.25f, .5f, 0, .75f);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(14, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    return glGetError() || memcmp(pix, (u8[]){64,128,0,191}, 4) ? 10 : 0;
}

static int rgba_test(cz_tty_t *tty)
{
    cz_gl_ctx_t *c = cz_gl_create_rgba(64, 64);
    if (!c) return 1;
    cz_gl_begin_frame(c);
    int stage = check_rgba(tty, c);
    cz_gl_destroy(c);
    cz_tty_printf(tty, "webgltest rgba %s stage=%d\n", stage ? "FAIL" : "PASS", stage);
    return stage != 0;
}
