/* Temporary device probe. Remove this file or omit -D CZ_GL_HW_PROBE.
 * No LCD, filesystem, firmware or persistent settings access. */
#ifdef CZ_GL_HW_PROBE
#include <cz/tty.h>
#include "gl_probe_web.h"

typedef struct {
    u64 setup, run, read;
    unsigned detail;
} sample;

#define VERIFY(cond) do { if (!(cond)) return __LINE__; } while (0)

static void triangle(void)
{
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(0, 1);
    glEnd();
}

static int shaders(cz_gl_ctx_t *c, sample *s)
{
    const char *src[] = {
        "attribute vec2 pos; uniform mat3 transform; uniform vec3 delta; uniform vec2 offset;"
        "varying vec2 uv; void main(){uv=pos+offset;"
        "gl_Position=vec4(transform*vec3(pos,1.0)+delta,1.0);}",
        "varying vec2 uv; uniform sampler2D first; uniform sampler2D mask;"
        "uniform vec4 color; uniform float opacity;"
        "void main(){if(opacity<0.5)discard;gl_FragColor=texture2D(first,uv)*texture2D(mask,uv)*color*opacity;}"
    };
    unsigned p = glCreateProgram(), sh[2], type, tex[2] = {0}, vbo = 0;
    int ok = 0, range[2], n, count;
    char name[32];
    glMaxShaderCompilerThreadsKHR(1);
    u64 t = cz_time_us();
    for (int i = 0; i < 2; ++i) {
        sh[i] = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh[i], 1, &src[i], NULL);
        glCompileShader(sh[i]);
        glGetShaderiv(sh[i], GL_COMPLETION_STATUS_KHR, &ok);
        s->detail += !ok;
        glAttachShader(p, sh[i]);
    }
    glLinkProgram(p);
    s->setup = cz_time_us() - t;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    VERIFY(ok);
    for (int i = 0; i < 2; ++i) {
        glGetShaderiv(sh[i], GL_COMPLETION_STATUS_KHR, &ok);
        VERIFY(ok);
        glDetachShader(p, sh[i]);
        glDeleteShader(sh[i]);
    }
    glValidateProgram(p);
    glGetProgramiv(p, GL_VALIDATE_STATUS, &ok);
    VERIFY(ok);
    glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range, &n);
    VERIFY(n == 23 && range[0] == 127);
    glGetActiveAttrib(p, 0, sizeof(name), &n, &count, &type, name);
    VERIFY(type == GL_FLOAT_VEC2 && count == 1 && !strcmp(name, "pos"));
    glGetActiveUniform(p, 0, sizeof(name), &n, &count, &type, name);
    VERIFY(type == GL_FLOAT_MAT3 && !strcmp(name, "transform"));
    glUseProgram(p);
    glUniform1iv(glGetUniformLocation(p, "mask"), 1, (int[]){2});
    glUniform1fv(glGetUniformLocation(p, "opacity"), 1, (float[]){1});
    glUniform2fv(glGetUniformLocation(p, "offset"), 1, (float[]){0,0});
    glUniform3f(glGetUniformLocation(p, "delta"), 1,0,0);
    glUniform3fv(glGetUniformLocation(p, "delta"), 1, (float[]){0,0,0});
    glUniform4f(glGetUniformLocation(p, "color"), 1,1,1,1);
    glUniformMatrix3fv(glGetUniformLocation(p, "transform"), 1, 0,
                       (float[]){1,0,0,0,1,0,0,0,1});
    glGenTextures(2, tex);
    const u8 colors[][4] = {{255,255,0,255},{0,255,255,255}};
    for (int i = 0; i < 2; i++) {
        glActiveTexture(GL_TEXTURE0 + i*2);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,colors[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    }
    int pos = glGetAttribLocation(p, "pos");
    VERIFY(pos >= 0);
    cz_gl_buffers_only(c);
    glVertexAttrib4f(pos, 0,0,0,1);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    float vertices[] = {-.6f,-.6f,.6f,-.6f,0,.6f};
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(pos,2,GL_FLOAT,false,0,NULL);
    glEnableVertexAttribArray(pos);
    glClear(GL_COLOR_BUFFER_BIT);
    t = cz_time_us();
    glDrawArrays(GL_TRIANGLES,0,3);
    cz_gl_fence_t fence = cz_gl_submit(c);
    VERIFY(fence && !cz_gl_fence_wait(fence, 2500));
    s->run = cz_time_us() - t;
    u8 pixel[4] = {0};
    t = cz_time_us();
    glReadPixels(32,31,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    s->read = cz_time_us() - t;
    VERIFY(!pixel[0] && pixel[1] == 255 && !pixel[2] && cz_gl_triangles_last(c) == 1);
    return 0;
}

static int target(cz_gl_ctx_t *c, sample *s)
{
    unsigned fb = 0, rb = 0;
    u64 t = cz_time_us();
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 512, 512);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    VERIFY(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0,0,512,512);
    glClearColor(61/255.f,117/255.f,203/255.f,79/255.f);
    glClear(GL_COLOR_BUFFER_BIT);
    s->setup = cz_time_us() - t;
    glEnable(GL_BLEND);
    glBlendColor(.25f,.5f,1,1);
    glBlendFuncSeparate(GL_CONSTANT_COLOR,GL_ZERO,GL_ONE,GL_ZERO);
    glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_ADD);
    glColor4f(1,1,1,.5f);
    t = cz_time_us();
    triangle();
    VERIFY(cz_gl_end_frame(c,NULL) == 1);
    s->run = cz_time_us() - t;
    u8 pixel[4] = {0}, edge[4] = {0};
    t = cz_time_us();
    glReadPixels(256,255,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    glReadPixels(511,511,1,1,GL_RGBA,GL_UNSIGNED_BYTE,edge);
    s->read = cz_time_us() - t;
    s->detail = pixel[3];
    VERIFY(!memcmp(edge,(u8[]){61,117,203,79},4));
    VERIFY(!memcmp(pixel,(u8[]){64,128,255,128},4));
    return 0;
}

static int stencil(cz_gl_ctx_t *c, sample *s)
{
    glEnable(GL_STENCIL_TEST);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glColorMask(false,false,false,false);
    glStencilFuncSeparate(GL_FRONT_AND_BACK,GL_ALWAYS,0,255);
    glStencilOpSeparate(GL_FRONT_AND_BACK,GL_KEEP,GL_KEEP,GL_INVERT);
    glStencilMaskSeparate(GL_FRONT_AND_BACK,255);
    u64 t = cz_time_us();
    triangle();
    glFinish();
    s->setup = cz_time_us() - t;
    u32 length = 0;
    if (!cz_is_emulated()) {
        const u8 *record = cz_v3d_shader_record(&length);
        VERIFY(record && length >= 16 && record[1] == 36 && record[3] == 0);
    }
    glColorMask(true,true,true,true);
    glStencilFunc(GL_EQUAL,255,255);
    glStencilOp(GL_KEEP,GL_KEEP,GL_KEEP);
    glColor3f(1,0,0);
    t = cz_time_us();
    glBegin(GL_QUADS);
    glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1);
    glEnd();
    VERIFY(cz_gl_end_frame(c,NULL) == 3);
    s->run = cz_time_us() - t;
    const u16 *out = cz_gl_output(c);
    VERIFY(out);
    for (int i = 0; i < 4096; ++i) s->detail += out[i] == 0xf800;
    VERIFY(out[32*64+32] == 0xf800 && !out[0] && s->detail >= 1984 && s->detail <= 2112);
    return 0;
}

static int msaa(cz_gl_ctx_t *c, sample *s)
{
    glEnable(GL_MULTISAMPLE);
    int samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    VERIFY(samples == 4);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1,1,1);
    u64 t = cz_time_us();
    triangle();
    VERIFY(cz_gl_end_frame(c,NULL) == 1);
    s->run = cz_time_us() - t;
    cz_v3d_stats_t stats;
    VERIFY(cz_v3d_last_stats(&stats) && stats.tile_count == 4);
    const u16 *out = cz_gl_output(c);
    VERIFY(out);
    for (int i = 0; i < 4096; ++i) s->detail += out[i] != 0 && out[i] != 65535;
    VERIFY(s->detail && s->detail <= 256 && !out[0] && out[32*64+32] == 65535);
    return 0;
}

static int premul(cz_gl_ctx_t *c, sample *s)
{
    unsigned id = 0;
    glGenTextures(1,&id);
    glBindTexture(GL_TEXTURE_2D,id);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,(u8[]){128,0,0,128});
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(0,0,1,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(8,8,48,48);
    glColor4f(1,1,1,1);
    u64 t = cz_time_us();
    glBegin(GL_QUADS);
    glTexCoord2f(.5f,.5f);
    glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1);
    glEnd();
    VERIFY(cz_gl_end_frame(c,NULL) == 2);
    s->run = cz_time_us() - t;
    cz_v3d_stats_t stats;
    VERIFY(cz_is_emulated() || (cz_v3d_last_stats(&stats) && stats.vertex_count == 6));
    const u16 *out = cz_gl_output(c);
    VERIFY(out);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            u16 v = out[y*64+x];
            int r = v >> 11, b = v & 31;
            bool inside = x >= 8 && x < 56 && y >= 8 && y < 56;
            s->detail += inside ? (r < 15 || r > 16 || b < 15 || b > 16 || (v & 2016)) : v != 31;
        }
    VERIFY(!s->detail);
    return 0;
}

static int tiles(cz_gl_ctx_t *c, sample *s)
{
    unsigned ids[64] = {0}, buffers[128] = {0};
    cz_gl_set_limits(c, 8u*1024*1024, 224);
    glGenBuffers(128,buffers);
    glGenTextures(64,ids);
    VERIFY(ids[63] && buffers[127]);
    for (int i = 0; i < 32; ++i) VERIFY(glCreateProgram());
    unsigned extra = 0;
    glGenFramebuffers(1,&extra);
    VERIFY(!extra && glGetError() == GL_OUT_OF_MEMORY);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 4);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 1);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 1);
    u16 src[8] = {0};
    u64 t = cz_time_us();
    for (int i = 0; i < 8; ++i) {
        glBindTexture(GL_TEXTURE_2D,ids[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGB,320,1024,0,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,NULL);
        VERIFY(!glGetError());
        cz_yield();
    }
    s->setup = cz_time_us() - t;
    t = cz_time_us();
    for (int i = 0; i < 8; ++i) {
        src[5] = i+1;
        glBindTexture(GL_TEXTURE_2D,ids[i]);
        glTexSubImage2D(GL_TEXTURE_2D,0,319,1023,1,1,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,src);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    s->run = cz_time_us() - t;
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glTexCoord2f(319.5f/320,1023.5f/1024);
    t = cz_time_us();
    for (int i = 0; i < 8; ++i) {
        glBindTexture(GL_TEXTURE_2D,ids[i]);
        glClear(GL_COLOR_BUFFER_BIT);
        triangle();
        glFinish();
        const u16 *out = cz_gl_output(c);
        VERIFY(out && out[32*64+32] == i+1);
        s->detail++;
    }
    s->read = cz_time_us() - t;
    return 0;
}

static const struct {
    const char *name;
    int (*fn)(cz_gl_ctx_t *, sample *);
} cases[] = {
    {"shader", shaders}, {"rgba", target}, {"tiles", tiles}, {"premul", premul},
    {"stencil", stencil}, {"msaa", msaa}, {"glyph", NULL}
};

static int cmd_glcheck(cz_tty_t *tty, int argc, char **argv)
{
    const char *which = argc > 1 ? argv[1] : "all";
    unsigned reps = 1;
    if (argc > 3) goto usage;
    if (argc == 3) {
        reps = 0;
        for (const char *p = argv[2]; *p; ++p) {
            if (*p < '0' || *p > '9') goto usage;
            reps = reps*10 + (*p-'0');
            if (reps > 20) goto usage;
        }
        if (!reps) goto usage;
    }
    bool all = !strcmp(which,"all"), valid = all;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(cases); ++i)
        if (!strcmp(which,cases[i].name)) valid = true;
    if (!valid) goto usage;
    if (cz_is_emulated())
        cz_tty_printf(tty, "glcheck: CPU reference only, no GPU timings or MSAA\n");
    else if (cz_v3d_init() < 0 || !cz_v3d_available()) {
        cz_tty_printf(tty,"glcheck: no V3D hardware\n");
        return 1;
    }
    unsigned failed = 0, ran = 0;
    cz_tty_printf(tty,"glcheck,case,round,rc,gl_error,setup_us,run_us,read_us,total_us,detail,heap_free,dma_free\n");
    for (unsigned k = 1; k <= reps; ++k) {
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(cases); ++i) {
            if (!all && strcmp(which,cases[i].name)) continue;
            if (cz_is_emulated() && cases[i].fn == msaa) {
                cz_tty_printf(tty, "glcheck: skipped msaa (requires V3D)\n");
                if (!all) return 1;
                continue;
            }
            sample s = {0};
            int rc, err = 0;
            bool lost = false;
            u64 t = cz_time_us();
            if (!cases[i].fn) {
                web_times w;
                rc = probe_web(&w);
                s = (sample){w.upload_us, w.frame_us, w.cpu_us, w.wrong};
            } else {
                cz_gl_ctx_t *c = cz_gl_create(64,64);
                rc = c ? cz_gl_begin_frame_wait(c,100) : -CZ_ENOMEM;
                if (!rc) {
                    glClearColor(0,0,0,1);
                    glDisable(GL_DEPTH_TEST);
                    glDisable(GL_CULL_FACE);
                    rc = cases[i].fn(c,&s);
                    err = glGetError();
                    lost = cz_gl_context_lost(c);
                    if (!rc && (err || lost)) rc = -CZ_EIO;
                }
                if (c) cz_gl_destroy(c);
            }
            u64 total = cz_time_us() - t;
            cz_heap_stats_t heap, dma;
            cz_heap_stats(&heap);
            cz_dma_stats(&dma);
            cz_tty_printf(tty,"glcheck,%s,%u,%d,%d,%llu,%llu,%llu,%llu,%u,%u,%u\n",
                cases[i].name,k,rc,err,(unsigned long long)s.setup,(unsigned long long)s.run,
                (unsigned long long)s.read,(unsigned long long)total,s.detail,
                (unsigned)heap.free,(unsigned)dma.free);
            ran++;
            failed += rc != 0;
            if (lost || rc == -CZ_ETIMEDOUT || rc == -CZ_EIO || rc == -CZ_EBUSY) goto finish;
            cz_yield();
        }
    }
finish:
    cz_tty_printf(tty,"glcheck ran=%u failed=%u\n",ran,failed);
    return failed != 0;
usage:
    cz_tty_printf(tty,"usage: glcheck [all|shader|rgba|tiles|premul|stencil|msaa|glyph [1..20]]\n");
    return 2;
}
CZ_SHELL_CMD(glcheck,"glcheck [case [1..20]] - temporary offscreen TinyGL checks",cmd_glcheck);
#endif
