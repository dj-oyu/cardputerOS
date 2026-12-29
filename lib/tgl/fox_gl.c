/* Replay the sketch's animation and pass order through the GL frontend.
 * The controller is the sketch VM, not a JavaScript timing benchmark. */
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
#include "run_priv.h"
#include "fox_gl.h"
#include <cz/mem.h>
#include <cz/kernel.h>
#include <string.h>
#include <stdio.h>

extern const char *tgl_fox_source(tgl_run_t *r, unsigned n);
extern void cz__gl_screen_import(cz_gl_ctx_t *c, unsigned name, int id);

typedef struct {
    unsigned program, samplers, vectors;
    int resolution, loc[SL_MAX_UNIFORMS / 4];
} river_program;
typedef struct {
    unsigned vs, tex[TGL_TARGETS][2], fb[TGL_TARGETS];
    river_program shaders[TGL_SHADERS];
} river_gl;

void tgl_fox_enable(tgl_run_t *r)
{
    if (r && r->gpu && r->w == 304 && r->h == 108) r->fox_gl = true;
}

void tgl_fox_gl_close(tgl_run_t *r)
{
    cz_gl_destroy(r->fox_output);
    cz_free(r->fox_state);
    r->fox_state = NULL;
    r->fox_output = NULL;
}

static unsigned compile(tgl_run_t *r, int type, const char *source)
{
    unsigned shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    int ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    glGetShaderInfoLog(shader, sizeof(r->fox_error), NULL, r->fox_error);
    return 0;
}

static bool screen_init(tgl_run_t *r)
{
    river_gl *s = r->fox_state = cz_calloc(1, sizeof(river_gl));
    if (!s || !(r->fox_output = cz_gl_create(r->w, r->h))) return false;
    cz__gl_screen_import(r->fox_output, 0, 0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    const float quad[] = {-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1};
    unsigned buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, false, 8, NULL);
    glEnableVertexAttribArray(0);
    s->vs = compile(r, GL_VERTEX_SHADER,
        "attribute vec2 pos;void main(){gl_Position=vec4(pos,0.,1.);}");
    return s->vs && !glGetError();
}

/* WebGL 1 has no texelFetch. All diffusion inputs are nearest-filtered
 * 320x128 targets. Supply resolution explicitly and wrap the landscape. */
static unsigned fragment(tgl_run_t *r, const char *src)
{
    size_t len = strlen(src);
    char *text = cz_malloc(len + 1024);
    if (!text) return 0;
    strcpy(text, "precision highp float;\n");
    if (strstr(src, "iResolution")) {
        strcat(text, "vec4 fetchPixel(sampler2D s,ivec2 p,int l){return texture2D(s,(vec2(p)+.5)/vec2(320.,128.));}\n");
        strcat(text, src);
        for (char *q = text; (q = strstr(q, "texelFetch")); q += 10)
            memcpy(q, "fetchPixel", 10);
        for (char *q = text; (q = strstr(q, "iResolution")); q += 11)
            memcpy(q, "uCanvasSize", 11);
        /* Keep existing uniform offsets and declare before main. */
        char *main = strstr(text, "void main(");
        const char *decl = "uniform vec2 uCanvasSize;\n";
        if (!main) { cz_free(text); return 0; }
        memmove(main+strlen(decl), main, strlen(main)+1);
        memcpy(main, decl, strlen(decl));
    } else strcat(text, src);
    if (strstr(src, "void mainImage("))
        strcat(text, "\nvoid main(){mainImage(gl_FragColor,gl_FragCoord.xy);}");
    unsigned fs = compile(r, GL_FRAGMENT_SHADER, text);
    cz_free(text);
    return fs;
}

static bool link_pass(tgl_run_t *r, river_gl *s, unsigned index)
{
    const char *src = tgl_fox_source(r, index);
    if (!src) return false;
    unsigned fs = fragment(r, src);
    if (!fs) return false;
    river_program *p = &s->shaders[index];
    unsigned id = glCreateProgram();
    glAttachShader(id, s->vs);
    glAttachShader(id, fs);
    glDeleteShader(fs);
    glBindAttribLocation(id, 0, "pos");
    glLinkProgram(id);
    int ok = 0, count = 0;
    glGetProgramiv(id, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(id, sizeof(r->fox_error), NULL, r->fox_error);
        return false;
    }
    glUseProgram(id);
    p->program = id;
    p->resolution = -1;
    glGetProgramiv(id, GL_ACTIVE_UNIFORMS, &count);
    for (int i = 0; i < count; ++i) {
        char name[64];
        int n; unsigned type;
        glGetActiveUniform(id, i, sizeof(name), NULL, &n, &type, name);
        int loc = glGetUniformLocation(id, name);
        if (n != 1 || loc < 0) return false;
        if (type == GL_SAMPLER_2D) glUniform1i(loc, p->samplers++);
        else if (type == GL_FLOAT_VEC2 && !strcmp(name,"uCanvasSize")) p->resolution = loc;
        else if (type == GL_FLOAT_VEC4 && p->vectors < CZ_ARRAY_SIZE(p->loc))
            p->loc[p->vectors++] = loc;
        else return false;
    }
    return !glGetError() && p->samplers <= SL_UNITS;
}

/* Distinct sampler states may refer to the same backing (mirror pass).
 * The caller owns these targets until the separate GL context is closed. */
static int texture(tgl_run_t *r, river_gl *s, int id, bool linear)
{
    int j = 0;
    while (j < TGL_TARGETS && r->target[j] != id) ++j;
    if (!id || j == TGL_TARGETS) return -1;
    unsigned *name = &s->tex[j][linear];
    if (*name) {
        glBindTexture(GL_TEXTURE_2D, *name);
        return j;
    }
    u32 w, h;
    cz_v3d_tex_size(id, 0, &w, &h);
    glGenTextures(1, name);
    glBindTexture(GL_TEXTURE_2D, *name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    cz__gl_screen_import(r->fox_output, *name, id);
    return glGetError() ? -1 : j;
}

int tgl_fox_gl_pass(tgl_run_t *r, const sl_prog_t *prog, const u32 *u, const sl_bind_t *bind, int target)
{
    if (!r->fox_state && !screen_init(r)) return -CZ_ENOMEM;
    river_gl *s = r->fox_state;
    cz_gl_begin_frame(r->fox_output);
    unsigned idx = 0;
    while (idx < TGL_SHADERS && r->shaders[idx] != prog) ++idx;
    if (idx == TGL_SHADERS) return -CZ_EINVAL;
    river_program *p = &s->shaders[idx];
    if (!p->program && !link_pass(r,s,idx)) return -CZ_EINVAL;
    if (4*p->vectors != prog->uniforms) return -CZ_EINVAL;
    glUseProgram(p->program);
    u32 w = r->w, h = r->h;
    if (target) {
        cz_v3d_tex_size(target, 0, &w, &h);
        glActiveTexture(GL_TEXTURE0);
        int j = texture(r,s,target,false);
        if (j < 0) return -CZ_EINVAL;
        if (!s->fb[j]) {
            glGenFramebuffers(1, &s->fb[j]);
            glBindFramebuffer(GL_FRAMEBUFFER, s->fb[j]);
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,s->tex[j][0],0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return -CZ_EIO;
        } else glBindFramebuffer(GL_FRAMEBUFFER, s->fb[j]);
    } else glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0,0,w,h);
    if (p->resolution >= 0) glUniform2f(p->resolution, w, h);
    for (unsigned i = 0; i < p->vectors; ++i) {
        float value[4];
        memcpy(value,u+4*i,sizeof(value));
        glUniform4fv(p->loc[i],1,value);
    }
    for (unsigned i = 0; i < p->samplers; ++i) {
        glActiveTexture(GL_TEXTURE0+i);
        if (texture(r,s,bind->tex[i],bind->linear[i]) < 0) return -CZ_EINVAL;
    }
    glDrawArrays(GL_TRIANGLES,0,6);
    int drawn = cz_gl_end_frame(r->fox_output,NULL), error = glGetError();
    if (!error && drawn == 2) return 0;
    snprintf(r->fox_error,sizeof(r->fox_error),"gl=%d drawn=%d",error,drawn);
    return -CZ_EIO;
}
#endif
