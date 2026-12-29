/* Read back every pixel outside the timed region. At a multisample edge the
 * CPU oracle is single sample, so compare the interior and count resolves. */
static int probe_zs_run(cz_tty_t *tty, cz_gl_ctx_t *ctx, int col, int z, int ms)
{
    unsigned times[2][9] = {{0}};
    u8 *ref = cz_malloc(2*64*64*4);
    if (!ref) return 1;
    gl_native_stats base = cz_webgl_probe_native(ctx,false);
    int bad = 0, edges = 0;
    if (ms) glEnable(GL_MULTISAMPLE);
    for (int run = -1; run < 9; ++run) {
        for (int path = 0; path < 2; ++path) {
            cz_webgl_probe_native(ctx,!path);
            u64 start = cz_time_us();
            glDepthMask(true);
            glStencilMask(255);
            glClearStencil(0x40);
            glClear(GL_COLOR_BUFFER_BIT | (ms ? 0 : GL_STENCIL_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
            if (!ms) {
                glEnable(GL_STENCIL_TEST);
                glStencilMask(0x0f);
                glStencilFunc(GL_ALWAYS,5,255);
                glStencilOp(GL_KEEP,GL_KEEP,GL_REPLACE);
                glUniform1f(z,0);
                glUniform4f(col,1,0,0,1);
                glDrawArrays(GL_TRIANGLES,0,3);
                glEnable(GL_DEPTH_TEST);
                glDepthFunc(GL_LESS);
                glStencilFunc(GL_EQUAL,0x45,255);
                glStencilOp(GL_KEEP,GL_KEEP,GL_INCR);
                glUniform4f(col,0,1,0,1);
                glDrawArrays(GL_TRIANGLES,0,3);
                glDepthFunc(GL_GREATER);
                glDepthMask(false);
                glStencilFunc(GL_EQUAL,0x46,255);
                glUniform1f(z,.75f);
                glUniform4f(col,0,0,1,1);
                glDrawArrays(GL_TRIANGLES,0,3);
                glStencilFunc(GL_EQUAL,0x47,255);
                glUniform1f(z,.5f);
            } else glUniform1f(z,0);
            if (ms == 2) {
                glEnable(GL_SAMPLE_COVERAGE);
                glSampleCoverage(.5f,false);
                glUniform4f(col,1,0,0,1);
                glDrawArrays(GL_TRIANGLES,0,3);
                glSampleCoverage(.5f,true);
                glUniform4f(col,0,1,0,1);
                glDrawArrays(GL_TRIANGLES,0,3);
                glDisable(GL_SAMPLE_COVERAGE);
                glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
                glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
                glEnable(GL_BLEND);
            }
            glUniform4f(col,1,1,1,ms == 2 ? .5f : 1);
            glDrawArrays(GL_TRIANGLES,0,3);
            glFinish();
            unsigned delta = cz_time_us()-start;
            if (ms == 2) {
                glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
                glDisable(GL_BLEND);
            }
            glDisable(GL_STENCIL_TEST);
            glDisable(GL_DEPTH_TEST);
            if (run >= 0) {
                int j = run;
                while (j && times[path][j-1] > delta) {
                    times[path][j] = times[path][j-1]; --j;
                }
                times[path][j] = delta;
            }
            u8 *out = ref + path*64*64*4;
            glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,out);
            if (glGetError()) { cz_free(ref); return 2; }
            const u8 *rgb = out + 4*(8*64+8);
            if (rgb[1] != 255 || rgb[0] != rgb[2] || out[4*(56*64+56)] ||
                (ms == 2 ? (rgb[0] < 127 || rgb[0] > 133) : rgb[0] != 255)) ++bad;
            if (path) {
                for (int i=0; i<4096; ++i) {
                    if (ms && (i%64+i/64 >= 62 && i%64+i/64 <= 64)) {
                        edges += out[4*i] != 0 && out[4*i] != 255;
                    } else if (memcmp(ref+4*i,out+4*i,4)) ++bad;
                }
            }
            cz_yield();
        }
    }
    gl_native_stats st = cz_webgl_probe_native(ctx,false);
    cz_tty_printf(tty,"%s cpu_us=%u auto_us=%u native=%u bad=%d edges=%d rgb=%u/%u/%u rc=%d\n",
                  ms == 2 ? "masked" : ms ? "msaa4" : "stencil",times[0][4],times[1][4],st.draws-base.draws,bad,edges,
                  ref[4*(4096+8*64+8)],ref[4*(4096+8*64+8)+1],ref[4*(4096+8*64+8)+2],st.error);
    cz_free(ref);
    if (bad) return 3;
    if (!cz_is_emulated() && (st.draws-base.draws != (ms == 2 ? 30u : ms ? 10u : 40u) ||
        (ms == 1 && !edges) || (ms == 2 && st.submits-base.submits != 80))) return 4;
    return 0;
}

static int probe_zs(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    unsigned vs = array_shader(tty,GL_VERTEX_SHADER,
        "attribute vec2 p;uniform float z;void main(){gl_Position=vec4(p,z,1.);}");
    unsigned fs = array_shader(tty,GL_FRAGMENT_SHADER,
        "precision mediump float;uniform vec4 colour;void main(){gl_FragColor=colour;}");
    unsigned p = glCreateProgram(), vbo;
    glAttachShader(p,vs);
    glAttachShader(p,fs);
    glBindAttribLocation(p,0,"p");
    glLinkProgram(p);
    glUseProgram(p);
    int z = glGetUniformLocation(p,"z"), col = glGetUniformLocation(p,"colour");
    if (z < 0 || col < 0) return 1;
    const float xy[] = {-1,-1,1,-1,-1,1};
    glGenBuffers(1,&vbo);
    glBindBuffer(GL_ARRAY_BUFFER,vbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof xy,xy,GL_STATIC_DRAW);
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glClearColor(0,0,0,1);
    int a = probe_zs_run(tty,ctx,col,z,false);
    int b = probe_zs_run(tty,ctx,col,z,true);
    int m = probe_zs_run(tty,ctx,col,z,2);
    return a ? 10+a : b ? 20+b : m ? 30+m : 0;
}
