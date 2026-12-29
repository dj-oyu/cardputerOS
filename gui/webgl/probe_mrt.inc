/* Four distinct RGBA targets, a sparse clear and a read/draw split blit.
 * Depth and stencil are shared by every color output of the invocation. */
static int mrt_compare(cz_tty_t *tty, cz_gl_ctx_t *ctx, const int *slots, bool depth)
{
    gl_native_stats base = cz_webgl_probe_native(ctx,false);
    enum { SIZE = 64*64*4 };
    u8 *ref = cz_malloc(5*SIZE);
    if (!ref) return 16;
    unsigned times[2][9] = {{0}};
    int mismatch = 0;
    for (int run = -1; run < 9; ++run) {
        for (int path = 0; path < 2; ++path) {
            cz_webgl_probe_native(ctx,!path);
            u64 start = cz_time_us();
            glClear(GL_COLOR_BUFFER_BIT | (depth ? GL_DEPTH_BUFFER_BIT : 0));
            glDrawArrays(GL_TRIANGLES,0,3);
            glFinish();
            unsigned dt = cz_time_us()-start;
            if (run >= 0) {
                int i = run;
                while (i && times[path][i-1] > dt) {
                    times[path][i] = times[path][i-1];
                    --i;
                }
                times[path][i] = dt;
            }
            for (int i=0; i<4; ++i) {
                glReadBuffer(slots[i]);
                glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,ref+(path ? 4 : i)*SIZE);
                if (path && memcmp(ref+i*SIZE,ref+4*SIZE,SIZE)) ++mismatch;
            }
            cz_yield();
        }
    }
    cz_free(ref);
    gl_native_stats st = cz_webgl_probe_native(ctx,false);
    st.draws -= base.draws;
    st.submits -= base.submits;
    cz_tty_printf(tty,"MRT %s cpu_us=%u auto_us=%u draws=%u submits=%u mismatch=%d\n",
                  depth ? "depth+blend" : "base", times[0][4],times[1][4],st.draws,st.submits,mismatch);
    if (mismatch || (!cz_is_emulated() && (st.draws != 10 || st.submits != 40))) return 17;
    return 0;
}

static int probe_mrt(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    unsigned fb = 0, tex[4] = {0};
    int slots[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    glGenFramebuffers(1,&fb);
    glBindFramebuffer(GL_FRAMEBUFFER,fb);
    glGenTextures(4,tex);
    for (int i = 0; i < 4; ++i) {
        glBindTexture(GL_TEXTURE_2D,tex[i]);
        glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,64,64);
        glFramebufferTexture2D(GL_FRAMEBUFFER,slots[i],GL_TEXTURE_2D,tex[i],0);
        int name = 0;
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,slots[i],GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,&name);
        if (name != (int)tex[i]) return 1;
    }
    glBindTexture(GL_TEXTURE_2D,0);
    glDrawBuffers(4,slots);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError()) return 2;
    glClearColor(0,0,0,0);
    glClear(GL_COLOR_BUFFER_BIT);
    const char *sources[] = {
        "#version 300 es\nin vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}",
        "#version 300 es\nprecision highp float;"
        "layout(location=2) out vec4 blue;layout(location=0) out vec4 red;"
        "layout(location=3) out vec4 white;layout(location=1) out vec4 green;"
        "void main(){red=vec4(1.,0.,0.,1.);green=vec4(0.,1.,0.,1.);"
        "blue=vec4(0.,0.,1.,1.);white=vec4(1.,1.,1.,.5);}"
    };
    unsigned p = glCreateProgram();
    int ok = 0;
    for (int i = 0; i < 2; ++i) {
        unsigned sh = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh,1,&sources[i],NULL);
        glCompileShader(sh);
        glGetShaderiv(sh,GL_COMPILE_STATUS,&ok);
        if (!ok) {
            char log[192] = {0};
            glGetShaderInfoLog(sh,sizeof(log),NULL,log);
            cz_tty_printf(tty,"MRT shader %d %s\n",i,log);
            return 3+i;
        }
        glAttachShader(p,sh);
        glDeleteShader(sh);
    }
    glBindAttribLocation(p,0,"pos");
    glLinkProgram(p);
    glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if (!ok) return 5;
    glUseProgram(p);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    const float pos[] = {-1,-1,1,-1,-1,1};
    glVertexAttribPointer(0,2,GL_FLOAT,false,0,pos);
    glEnableVertexAttribArray(0);
    int rc = mrt_compare(tty, ctx, slots, false);
    if (rc) return rc;
    const u8 expected[4][4] = {{255,0,0,255},{0,255,0,255},{0,0,255,255},{255,255,255,128}};
    u8 pixel[4] = {0};
    for (int i = 0; i < 4; ++i) {
        glReadBuffer(slots[i]);
        glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
        if (memcmp(pixel,expected[i],4) || glGetError()) {
            cz_tty_printf(tty,"MRT %d rgba=%d/%d/%d/%d\n",i,pixel[0],pixel[1],pixel[2],pixel[3]);
            return 6+i;
        }
    }
    glDrawBuffers(4,(int[]){GL_NONE,slots[1],GL_NONE,slots[3]});
    glClearColor(0,0,0,0);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadBuffer(slots[1]);
    glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    if (memcmp(pixel,(u8[4]){0},4)) return 10;
    glReadBuffer(slots[2]);
    glBlitFramebuffer(0,0,64,64,0,0,64,64,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    for (int i = 0; i < 4; ++i) {
        glReadBuffer(slots[i]);
        glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
        if (memcmp(pixel,expected[i ? 2 : 0],4) || glGetError()) return 11+i;
    }
    unsigned rb;
    glGenRenderbuffers(1,&rb);
    glBindRenderbuffer(GL_RENDERBUFFER,rb);
    glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT16,64,64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,rb);
    glDrawBuffers(4,slots);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
    rc = mrt_compare(tty,ctx,slots,true);
    if (rc || glGetError()) return 18;
    /* The same triangle must now fail LESS in every output. */
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES,0,3);
    for (int i=0; i<4; ++i) {
        glReadBuffer(slots[i]);
        glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
        if (memcmp(pixel,(u8[4]){0},4) || glGetError()) return 19+i;
    }
    glReadBuffer(GL_NONE);
    glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    return glGetError() == GL_INVALID_OPERATION ? 0 : 15;
}
