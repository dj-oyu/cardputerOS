/* Exact integer boundaries give the two rasterizers identical coverage. */
static int probe_lines(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;void main(){gl_FragColor=vec4(0.,1.,0.,1.);}");
    if (!vs || !fs) return 1;
    unsigned p = glCreateProgram(), buf;
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    glUseProgram(p);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,1);
    const float pos[] = {-.5f,-.5f, .5f,-.5f, .5f,.5f, -.5f,.5f};
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,NULL);
    glEnableVertexAttribArray(0);
    const int mode[] = {GL_LINES, GL_LINE_STRIP, GL_LINE_LOOP};
    u8 *pixels = cz_malloc(2*64*64*4);
    if (!pixels) return 2;
    unsigned bad = 0, time[2] = {0};
    for (unsigned j = 0; j < 3; ++j) {
        glLineWidth(2.f+j*2.f);
        for (unsigned k = 0; k < 2; ++k) {
            cz_webgl_probe_native(ctx, !k);
            glClear(GL_COLOR_BUFFER_BIT);
            u64 start = cz_time_us();
            glDrawArrays(mode[j],0,4);
            glFinish();
            time[k] += cz_time_us()-start;
            glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,pixels+k*64*64*4);
        }
        if (pixels[4*(16*64+32)+1] != 255) ++bad;
        for (unsigned i = 0; i < 64*64*4; ++i)
            if (pixels[i] != pixels[i+64*64*4]) ++bad;
    }
    cz_free(pixels);
    gl_native_stats st = cz_webgl_probe_native(ctx,false);
    cz_tty_printf(tty,"lines cpu_us=%u auto_us=%u bad=%u rc=%d\n",time[0],time[1],bad,st.error);
    return bad || (!cz_is_emulated() && st.draws != 3) ? 3 : 0;
}
