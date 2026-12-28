/* Distance-scaled sprites. Alternate direct and reflected UVs and reverse
 * the unit bindings so neither a single UV nor declaration order suffices. */
static int check_materials(cz_tty_t *tty, cz_gl_ctx_t *ctx)
{
    int units = 0, combined = 0;
    float range[2] = {0};
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combined);
    glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, range);
    if (units != 8 || combined != 8 || range[0] != 1 || range[1] != 64) return 1;
    const char *vs =
        "attribute vec3 pos; void main(){gl_Position=vec4(pos.xy*pos.z,0.0,pos.z);"
        "gl_PointSize=24.0/pos.z;}";
    const char *fs =
        "precision mediump float; uniform sampler2D m0,m1,m2,m3,m4,m5,m6,m7;"
        "void main(){vec2 uv=gl_PointCoord; vec2 d=uv-0.5;"
        "if(dot(d,d)>0.25)discard; vec2 flip=vec2(1.0-uv.x,uv.y);"
        "float light=texture2D(m0,uv).r+texture2D(m1,flip).r+"
        "texture2D(m2,uv).r+texture2D(m3,flip).r+"
        "texture2D(m4,uv).r+texture2D(m5,flip).r+"
        "texture2D(m6,uv).r+texture2D(m7,flip).r;"
        "gl_FragColor=vec4(uv,light,1.0);}";
    unsigned v = array_shader(tty, GL_VERTEX_SHADER, vs);
    unsigned f = array_shader(tty, GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 2;
    unsigned p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    int ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return 3;
    glUseProgram(p);
    unsigned tex[8] = {0};
    glGenTextures(8, tex);
    for (int i = 0; i < 8; ++i) {
        char name[] = "m0";
        name[1] += i;
        int loc = glGetUniformLocation(p, name);
        if (loc < 0) return 4;
        glUniform1i(loc, 7-i);
        glActiveTexture(GL_TEXTURE0 + 7-i);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        u8 pixels[] = {0,0,0,255, 0,0,0,255};
        pixels[(i & 1)*4] = 28;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    unsigned buffer = 0;
    const float pos[] = {-.5f,0,1, .5f,0,2};
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, false, 0, NULL);
    glEnableVertexAttribArray(0);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    unsigned elapsed[2][9] = {{0}};
    for (int run = -1; run < 9; ++run) {
        for (int path = 0; path < 2; ++path) {
            cz_gl_begin_frame(ctx);
            cz_webgl_probe_native(ctx, !path);
            u64 start = cz_time_us();
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawArrays(GL_POINTS, 0, 2);
            if (cz_gl_end_frame(ctx, NULL) != 4) return 16;
            unsigned dt = (unsigned)(cz_time_us() - start);
            if (run >= 0) {
                int k = run;
                while (k && elapsed[path][k-1] > dt) {
                    elapsed[path][k] = elapsed[path][k-1];
                    --k;
                }
                elapsed[path][k] = dt;
            }
            cz_yield();
        }
    }
    cz_tty_printf(tty, "sprites cpu_us=%u auto_us=%u\n", elapsed[0][4], elapsed[1][4]);
    /* Readback origin is lower left, sprite origin upper left. */
    static const int probes[][5] = {
        {12,40,90,37,224}, {19,23,165,218,0}, {46,35,96,53,224},
        { 6,41,0,0,0}, {48,40,0,0,0}, {16,44,0,0,0}
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(probes); ++i) {
        const int *q = probes[i];
        u8 rgba[4] = {0};
        glReadPixels(q[0], q[1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        for (int j = 0; j < 3; ++j)
            if (rgba[j] < q[j+2]-9 || rgba[j] > q[j+2]+9) {
                cz_tty_printf(tty, "sprite %d,%d rgb=%d,%d,%d\n",
                              q[0], q[1], rgba[0], rgba[1], rgba[2]);
                return 5 + i;
            }
    }
    gl_native_stats stats = cz_webgl_probe_native(ctx, false);
    cz_tty_printf(tty, "sprites native=%u cs=%u vs=%u fs=%u rc=%d\n",
                  stats.draws, stats.cs, stats.vs, stats.fs, stats.error);
    if (!cz_is_emulated() && stats.draws != 10) return 15;
    if (glGetError()) return 11;
    glActiveTexture(GL_TEXTURE7 + 1);
    if (glGetError() != GL_INVALID_ENUM) return 12;
    unsigned fb = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[7], 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError()) return 13;
    glDrawArrays(GL_POINTS, 0, 2);
    return glGetError() == GL_INVALID_OPERATION ? 0 : 14;
}
