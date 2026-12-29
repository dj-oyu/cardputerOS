/* Eighteen scalars: the first sixteen are supplied once per instance,
 * the last two once per vertex. Compare all pixels and both translations. */
static int probe_wide(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    unsigned vs = array_shader(tty, GL_VERTEX_SHADER,
        "attribute mat4 model;attribute vec2 pos;"
        "void main(){gl_Position=model*vec4(pos,0.,1.);}");
    unsigned fs = array_shader(tty, GL_FRAGMENT_SHADER,
        "precision mediump float;void main(){gl_FragColor=vec4(0.,1.,0.,1.);}");
    if (!vs || !fs) return 1;
    unsigned p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 2, "model");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok || glGetAttribLocation(p,"model") != 2) return 2;
    glUseProgram(p);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,1);
    const float pos[] = {-.25f,-.5f, .25f,-.5f, .25f,.5f, -.25f,-.5f, .25f,.5f, -.25f,.5f};
    const float m[] = {1,0,0,0, 0,1,0,0, 0,0,1,0, -.5f,0,0,1,
                       1,0,0,0, 0,1,0,0, 0,0,1,0,  .5f,0,0,1};
    unsigned buf[2];
    glGenBuffers(2, buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,NULL);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, buf[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(m), m, GL_STATIC_DRAW);
    for (unsigned i = 0; i < 4; ++i) {
        glVertexAttribPointer(2+i,4,GL_FLOAT,false,64,(const void *)(uintptr_t)(16*i));
        glEnableVertexAttribArray(2+i);
        glVertexAttribDivisor(2+i,1);
    }
    unsigned times[2][9] = {{0}}, bad = 0, draws = 0, scalar = 0;
    u8 *pixels = cz_malloc(2*64*64*4);
    if (!pixels) return 3;
    for (int run = -1; run < 9; ++run) {
        for (int path = 0; path < 2; ++path) {
            gl_native_stats before = cz_webgl_probe_native(ctx,!path);
            u64 start = cz_time_us();
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawArraysInstanced(GL_TRIANGLES,0,6,2);
            glFinish();
            unsigned dt = cz_time_us()-start;
            gl_native_stats after = cz_webgl_probe_native(ctx,false);
            if (path) {
                draws += after.draws-before.draws;
                scalar += after.scalar_draws-before.scalar_draws;
            }
            if (run >= 0) {
                int k = run;
                while (k && times[path][k-1] > dt) {
                    times[path][k] = times[path][k-1];
                    --k;
                }
                times[path][k] = dt;
            }
            u8 *out = pixels + path*64*64*4;
            glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,out);
            if (glGetError()) { cz_free(pixels); return 4; }
            if (path) for (int i = 0; i < 64*64; ++i) {
                int x = i%32, y = i/64;
                bool green = x >= 8 && x < 24 && y >= 16 && y < 48;
                if (out[4*i+1] != (green ? 255 : 0) || memcmp(out+4*i,pixels+4*i,4)) ++bad;
            }
        }
    }
    /* Make translation vary per vertex. The same link must now read
     * the 18th VPM row rather than broadcast the first translation. */
    float per_vertex[6][16];
    for (int i = 0; i < 6; ++i) {
        memcpy(per_vertex[i], m, 16*sizeof(float));
        per_vertex[i][12] = pos[2*i];
    }
    glBufferData(GL_ARRAY_BUFFER, sizeof(per_vertex), per_vertex, GL_STATIC_DRAW);
    for (unsigned i = 0; i < 4; ++i) glVertexAttribDivisor(2+i,0);
    unsigned full = 0, mismatch = 0;
    for (int path = 0; path < 2; ++path) {
        gl_native_stats before = cz_webgl_probe_native(ctx,!path);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES,0,6);
        glFinish();
        gl_native_stats after = cz_webgl_probe_native(ctx,false);
        if (path) full = after.draws-before.draws;
        u8 *out = pixels + path*64*64*4;
        glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,out);
        if (glGetError()) { cz_free(pixels); return 6; }
        if (path) for (int i = 0; i < 64*64; ++i) {
            int x = i%64, y = i/64;
            bool green = x >= 16 && x < 48 && y >= 16 && y < 48;
            if (out[4*i+1] != (green ? 255 : 0) || memcmp(out+4*i,pixels+4*i,4)) ++mismatch;
        }
    }
    cz_free(pixels);
    cz_tty_printf(tty,"wide vpm18 native=%u bad=%u\n",full,mismatch);
    cz_tty_printf(tty,"wide CPU=%uus candidate=%uus native=%u scalar=%u bad=%u\n",
                  times[0][4],times[1][4],draws,scalar,bad);
    return bad || mismatch || (!cz_is_emulated() && (draws != 20 || scalar || full != 1)) ? 5 : 0;
}
