/* What a sketch can call: OpenGL 1.x (gl1.c), GLU and GLUT (glut.c), C
 * (clib.c) and, here, a few tgl* functions; the constants, and what to use
 * instead of names that are missing. */
#include <cz/mem.h>
#include "natives.h"
#include "glconst.h"
#include <cz/proc.h>
#include <cz/kernel.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


/* A NaN or an infinity here would reach the GPU's vertex buffer. */
bool tgl_finite(tgl_vm_t *vm, const tgl_cell_t *a, int n)
{
    float s = 0;
    for (int i = 0; i < n; i++) s += a[i].f * 0.f;
    if (s == 0) return true;
    tgl_trap(vm, "an argument is not a finite number");
    return false;
}
/* One compiler per sketch. The VM and this thread are cooperative on core 0.
 * Only the compiler owns the source copy. Publish a program after both passes.
 * No thread or timer remains when the small queue drains. */
typedef struct {
    char *src;
    bool background;
    u32 address;
    size_t len;
    u64 hash;
    tgl_error_t err;
} sl_job_t;

struct tgl_compiler {
    sl_job_t jobs[TGL_SHADERS];
    u32 next, count;
    cz_thread_t *thread;
    bool closing;
};

static void sl_job(void *arg)
{
    tgl_run_t *r = arg;
    struct tgl_compiler *c = r->compiler;
    while (!c->closing && c->next < c->count) {
        const u32 n = c->next;
        sl_job_t *j = &c->jobs[n];
        sl_prog_t *p = sl_compile(j->src, j->len, &j->err);
        if (p && !sl_qpu_build(p, &j->err, j->background)) { sl_free(p); p = NULL; }
        if (p) { p->hash = j->hash; p->len = j->len; }
#if !defined(CZ_FOX_BENCH) && !defined(CZ_FOX_GL)
        cz_free(j->src);
        j->src = NULL;
#endif
        r->shaders[n] = p;
        c->next++;
    }
    c->thread = NULL;
}

#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
/* Retain exact sources, including shaders built in setup before tracing. */
const char *tgl_fox_source(tgl_run_t *r, unsigned n)
{
    return r->compiler && n < r->compiler->next ? r->compiler->jobs[n].src : NULL;
}
#endif

void tgl_compiler_close(tgl_run_t *r)
{
    struct tgl_compiler *c = r->compiler;
    if (!c) return;
    c->closing = true;
    if (c->thread) cz_thread_join(c->thread);
    for (u32 n = 0; n < c->count; n++) cz_free(c->jobs[n].src);
    cz_free(c);
}

static bool ready(tgl_vm_t *vm, u32 n, bool wait)
{
    struct tgl_compiler *c = RUN->compiler;
    if (!c || n >= c->count) { tgl_trap(vm, "no such shader"); return false; }
    if (n >= c->next) {
        if (!wait) return false;
        cz_thread_join(c->thread);
    }
    if (!RUN->shaders[n]) {
        const sl_job_t *j = &c->jobs[n];
        for (u32 i = 0; j->err.line && i < vm->p->nraw; i++) {
            if (vm->p->raw[i].at != j->address) continue;
            tgl_trap(vm, "shader: %s", j->err.msg);      /* at the line of the sketch */
            vm->placed = true;
            vm->err.line = vm->p->raw[i].line + j->err.line - 1;
            vm->err.col = CZ_MAX(j->err.col, 1) + (j->err.line == 1 ? vm->p->raw[i].col - 1 : 0);
            return false;
        }
        if (j->err.line && j->err.col) tgl_trap(vm, "shader line %d:%d: %s", j->err.line, j->err.col, j->err.msg);
        else if (j->err.line) tgl_trap(vm, "shader line %d: %s", j->err.line, j->err.msg);
        else tgl_trap(vm, "shader: %s", j->err.msg);
        return false;
    }
    return true;
}

static void compile_shader(tgl_vm_t *vm, u32 address, tgl_cell_t *ret, bool wait)
{
    const char *src = tgl_text(vm, address);
    if (!src) return;
    const size_t len = strlen(src);
    u64 hash = 14695981039346656037ull;
    for (size_t i = 0; i < len; i++) hash = (hash ^ (u8)src[i]) * 1099511628211ull;
    if (!RUN->compiler) RUN->compiler = cz_calloc(1, sizeof(*RUN->compiler));
    struct tgl_compiler *c = RUN->compiler;
    if (!c) { tgl_trap(vm, "out of memory"); return; }
    u32 n = 0;
    while (n < c->count && (c->jobs[n].hash != hash || c->jobs[n].len != len)) n++;
    if (n == TGL_SHADERS) { tgl_trap(vm, "tglFragmentShader: at most %d shaders", TGL_SHADERS); return; }
    if (n == c->count) {
        sl_job_t *j = &c->jobs[n];
        *j = (sl_job_t){ .src = cz_malloc(len + 1), .background = !wait, .address = address, .len = len, .hash = hash };
        if (!j->src) { tgl_trap(vm, "out of memory"); return; }
        memcpy(j->src, src, len + 1);
        c->count++;
        if (!c->thread) {
            cz_thread_t *th = cz_proc_thread_create("shader", sl_job, RUN, SL_STACK, cz_thread_get_prio(cz_thread_self()));
            if (!th) { tgl_trap(vm, "cannot start shader compiler"); return; }
            /* Host tests can run the entire job inside thread_create. */
            if (c->next < c->count) c->thread = th;
        }
    }
    if (!wait || ready(vm, n, true)) ret->u = CZ_V3D_FS_USER + n;
}

N(tglFragmentShader) { compile_shader(vm, a[0].u, ret, true); }
N(tglCompileAsync) { compile_shader(vm, a[0].u, ret, false); }
N(tglShaderReady) { ret->i = ready(vm, a[0].u - CZ_V3D_FS_USER, false); }

/* The driver's ray tracers, or the sketch's own: the uniforms are checked and
 * kept until the frame ends. */
N(tglShader)
{
    const u32 id = a[0].u, own = id - CZ_V3D_FS_USER;
    const sl_prog_t *p = own < TGL_SHADERS ? RUN->shaders[own] : NULL;
    const u32 want = p ? p->uniforms : id == CZ_V3D_FS_RAYTRACE ? CZ_V3D_RT_UNIF_COUNT : CZ_V3D_RTH_UNIF_COUNT;
    if (RUN->in_begin) { tgl_trap(vm, "not allowed between glBegin and glEnd"); return; }
    if (!p && id != CZ_V3D_FS_RAYTRACE && id != CZ_V3D_FS_RAYTRACE_HEAVY) { tgl_trap(vm, "tglShader: there is no shader %d; tglFragmentShader() makes one", (int)id); return; }
    if (a[2].u != want) { tgl_trap(vm, p ? "tglShader: shader %d declares %d floats of uniforms, count is %d" : "tglShader: shader %d takes %d uniforms, not %d", (int)id, (int)want, a[2].i); return; }
    if (want) {
        const void *q = tgl_mem(vm, a[1].u, want * 4u);
        if (!q) return;
        memcpy(RUN->uniforms, q, want * 4u);
    }
    if (!tgl_finite(vm, RUN->uniforms, (int)want)) return;
    if (id == CZ_V3D_FS_RAYTRACE_HEAVY) {   /* loop counts: they decide whether the GPU comes back */
        static const u8 at[4] = { CZ_V3D_RTH_U_NSPH, CZ_V3D_RTH_U_NSAMP, CZ_V3D_RTH_U_NBOUNCE, CZ_V3D_RTH_U_FOG_STEPS };
        static const u8 most[4] = { CZ_V3D_RTH_MAX_SPHERES, CZ_V3D_RTH_MAX_SAMPLES, CZ_V3D_RTH_MAX_BOUNCES, 64 };
        for (int i = 0; i < 4; i++) {
            const float v = RUN->uniforms[at[i]].f;
            if (v < 1 || v > (float)most[i] || v != floorf(v)) {
                tgl_trap(vm, "tglShader: uniform %d must be 1..%d", at[i], most[i]);
                return;
            }
        }
    }
    if (p && !tgl_textures_there(vm, "tglShader", p, 0)) return;
    RUN->shown_bind = RUN->bind;
    RUN->shader = id;
    ret->i = RUN->gpu || p ? 0 : -CZ_ENODEV;
}

/* ---- the device ------------------------------------------------------------------------------ */
N(tglTime) { ret->f = RUN->t; }
N(tglDelta) { ret->f = RUN->dt; }
N(tglFrame) { ret->u = RUN->m.frames; }
N(tglWidth) { ret->i = RUN->w; }
N(tglHeight) { ret->i = RUN->h; }
N(tglKey) { ret->i = (RUN->keys & a[0].u) != 0; }
N(tglFps) { RUN->fps = CZ_CLAMP(I(0), 1, 60); }

N(tglTarget); N(tglTexture); N(tglPass); N(tglTargetPixel);
#define E(name, sig, decl) { #name, sig, decl, tgl_n_##name, NULL, 0 }
#define X(name, sig, decl, direct, inl) N(name);
TGL_C_API(X)
#undef X
#define X(name, sig, decl, direct, inl, does) N(does);
TGL_GL_API(X)
TGL_GLUT_API(X)
N(__event);
#undef X
const tgl_native_t tgl_natives[] = {
#define X(name, sig, decl, direct, inl, does) { #name, sig, decl, tgl_n_##does, (void *)direct, inl },
    TGL_GL_API(X)
    TGL_GLUT_API(X)
#undef X
#define X(name, sig, decl, direct, inl) { #name, sig, decl, tgl_n_##name, (void *)direct, inl },
    TGL_C_API(X)
#undef X
    E(__event, "ii", ""),
    E(tglTime, "f", "float tglTime(void)"),
    E(tglDelta, "f", "float tglDelta(void)"),
    E(tglFrame, "i", "int tglFrame(void)"),
    E(tglWidth, "i", "int tglWidth(void)"),
    E(tglHeight, "i", "int tglHeight(void)"),
    E(tglKey, "ii", "int tglKey(int key)"),
    E(tglCompileAsync, "iw", "int tglCompileAsync(const char *glsl)"),
    E(tglShaderReady, "ii", "int tglShaderReady(int id)"),
    E(tglFragmentShader, "iw", "int tglFragmentShader(const char *glsl)"),
    E(tglShader, "iiwi", "int tglShader(int shader, const void *uniforms, int count)"),
    E(tglTarget, "iii", "int tglTarget(int width, int height)"),
    E(tglTexture, "viii", "void tglTexture(int unit, int target, int filter)"),
    E(tglPass, "viiwi", "void tglPass(int target, int shader, const void *uniforms, int count)"),
    E(tglTargetPixel, "uiii", "unsigned tglTargetPixel(int target, int x, int y)"),
    E(tglFps, "vi", "void tglFps(int frames_per_second)"),
};
const u32 tgl_native_count = CZ_ARRAY_SIZE(tgl_natives);

const tgl_const_t tgl_consts[] = {
#define X(name, value) { #name, value },
    TGL_GL_CONSTS(X)
#undef X
    { "KEY_LEFT", TGL_KEY_LEFT }, { "KEY_RIGHT", TGL_KEY_RIGHT }, { "KEY_UP", TGL_KEY_UP },
    { "KEY_DOWN", TGL_KEY_DOWN }, { "KEY_ENTER", TGL_KEY_ENTER }, { "RAND_MAX", 0x7fffffff }, { "INT_MAX", 0x7fffffff }, { "INT_MIN", INT32_MIN }, { "UINT_MAX", -1 },
    { "CLOCKS_PER_SEC", 1000000 }, { "stdout", 1 }, { "stderr", 2 }, { "EXIT_SUCCESS", 0 }, { "EXIT_FAILURE", 1 },
};
const u32 tgl_const_count = CZ_ARRAY_SIZE(tgl_consts);

const tgl_api_t *tgl_api(int i)
{
    static tgl_api_t e;
    if (i < 0) return NULL;
    if ((u32)i < tgl_native_count) { e = (tgl_api_t){ tgl_natives[i].name, tgl_natives[i].decl }; return &e; }
    i -= (int)tgl_native_count;
    if ((u32)i < tgl_const_count) { e = (tgl_api_t){ tgl_consts[i].name, tgl_consts[i].name }; return &e; }
    return NULL;
}

const char *tgl_const_name(u32 value)
{
    static char number[12];
    for (u32 i = 0; value >= 0x100 && i < tgl_const_count; i++) if ((u32)tgl_consts[i].value == value) return tgl_consts[i].name;
    snprintf(number, sizeof(number), "0x%x", value);
    return number;
}

/* Well-known names that are missing, by how they begin. */
const char *tgl_hint(const char *name)
{
    #define MODERN "only OpenGL 1.x, or tglShader(tglFragmentShader(glsl), uniforms, count)"
    #define FRAMES "use tglTarget(w, h), tglPass(target, shader, uniforms, count) and tglTexture(unit, target, GL_NEAREST)"
    #define BUFFERS "there are no buffer objects: pass the array itself to glVertexPointer and glDrawArrays"
    static const struct { const char *start, *text; } hints[] = {
        { "glCreateShader", MODERN }, { "glShaderSource", MODERN }, { "glCompileShader", MODERN }, { "glCreateProgram", MODERN }, { "glUseProgram", MODERN },
        { "glLinkProgram", MODERN }, { "glAttachShader", MODERN }, { "glUniform", MODERN }, { "glGetUniform", MODERN }, { "glVertexAttrib", MODERN },
        { "glEnableVertexAttrib", MODERN }, { "glGetAttrib", MODERN }, { "glBindAttrib", MODERN }, { "glGenVertexArrays", MODERN }, { "glBindVertexArray", MODERN },
        { "GL_VERTEX_SHADER", MODERN }, { "GL_FRAGMENT_SHADER", MODERN }, { "glGetShader", MODERN }, { "glGetProgram", MODERN }, { "glDeleteShader", MODERN },
        { "glew", "GLEW is not needed: the functions of OpenGL 1.x are there" }, { "glad", "GLAD is not needed: the functions of OpenGL 1.x are there" },
        { "glfw", "GLFW is not available: use GLUT (glutInit, glutDisplayFunc, glutMainLoop), or setup() and draw(float t)" },
        { "GLFW", "GLFW is not available: use GLUT (glutInit, glutDisplayFunc, glutMainLoop), or setup() and draw(float t)" },
        { "SDL_", "SDL is not available: use GLUT, or setup() and draw(float t)" }, { "glX", "there is no X11: use GLUT, or setup() and draw(float t)" },
        { "glGenBuffers", BUFFERS }, { "glBindBuffer", BUFFERS }, { "glBufferData", BUFFERS }, { "glBufferSub", BUFFERS }, { "glDeleteBuffers", BUFFERS },
        { "GL_ARRAY_BUFFER", BUFFERS }, { "GL_ELEMENT_ARRAY_BUFFER", BUFFERS }, { "GL_STATIC_DRAW", BUFFERS }, { "GL_DYNAMIC_DRAW", BUFFERS },
        { "glStencil", "there is no stencil buffer: use glScissor, or blending for shadows" }, { "glClearStencil", "there is no stencil buffer" },
        { "glAccum", "there is no accumulation buffer: blend several passes instead" }, { "glClearAccum", "there is no accumulation buffer" },
        { "glDrawPixels", "draw a textured quad instead (glTexImage2D)" }, { "glBitmap", "use glutBitmapCharacter for text, or a texture" },
        { "glReadPixels", "the picture cannot be read back: keep the values in your own arrays" }, { "glCopy", "the picture cannot be copied: draw into an array and use glTexSubImage2D" },
        { "glRenderMode", "selection and feedback are not available: use gluProject or gluUnProject" }, { "glSelectBuffer", "selection is not available: use gluProject or gluUnProject" },
        { "glInitNames", "selection is not available: use gluProject or gluUnProject" }, { "glPushName", "selection is not available: use gluProject" }, { "glLoadName", "selection is not available: use gluProject" },
        { "gluPickMatrix", "selection is not available: use gluProject or gluUnProject" },
        { "glMap", "evaluators are not available: compute the curve's points and draw them" }, { "glEval", "evaluators are not available: compute the curve's points and draw them" },
        { "gluNewNurbs", "NURBS are not available: compute the points and draw them" }, { "gluNurbs", "NURBS are not available: compute the points and draw them" },
        { "gluNewTess", "there is no tessellator: split the polygon into triangles" }, { "gluTess", "there is no tessellator: split the polygon into triangles" },
        { "glClipPlane", "there are no extra clip planes: use glScissor or the near and far planes" },
        { "glTexImage1D", "use glTexImage2D with height 1" }, { "glTexImage3D", "only 2D textures" }, { "glMultiTexCoord", "there is one texture at a time: draw the object twice with blending" },
        { "glActiveTexture", "there is one texture at a time: draw the object twice with blending" }, { "glTexCoord3", "only 2D textures: use glTexCoord2f" }, { "glTexCoord4", "only 2D textures: use glTexCoord2f" },
        { "glGenFramebuffers", FRAMES }, { "glBindFramebuffer", FRAMES }, { "glFramebuffer", FRAMES }, { "GL_FRAMEBUFFER", FRAMES },
        { "glBlendFuncSeparate", "use glBlendFunc" }, { "glDepthRange", "the depth range is always 0 to 1" }, { "glIndex", "there are no indexed colours: use glColor3f" },
        { "glPolygonStipple", "there are no polygon patterns: use blending or a texture" }, { "glInterleavedArrays", "use glVertexPointer, glNormalPointer, glColorPointer and glTexCoordPointer with a stride" },
        { "glLogicOp", "use blending" }, { "GL_BUFFER", BUFFERS }, { "glutGameMode", "the window is always the full screen" }, { "glutEnterGameMode", "the window is always the full screen" },
        { "scanf", "there is no input to read: use glutKeyboardFunc or tglKey()" }, { "getchar", "there is no input to read: use glutKeyboardFunc or tglKey()" },
        { "fopen", "a sketch has no files: put the data into arrays" }, { "fread", "a sketch has no files: put the data into arrays" }, { "fgets", "a sketch has no files or input: put the data into arrays" },
        { "usleep", "a frame must not wait: use glutTimerFunc, or the time t of draw(float t)" }, { "sleep", "a frame must not wait: use glutTimerFunc, or the time t of draw(float t)" }, { "Sleep", "a frame must not wait: use glutTimerFunc, or the time t of draw(float t)" },
        { "gettimeofday", "use glutGet(GLUT_ELAPSED_TIME), clock() or tglTime()" }, { "clock_gettime", "use glutGet(GLUT_ELAPSED_TIME), clock() or tglTime()" },
        { "std", "this is C, not C++" }, { "cout", "this is C, not C++: use printf" }, { "new", "this is C, not C++: use malloc" }, { "class", "this is C, not C++: use struct" }, { "glm", "GLM is C++: use glRotatef, glTranslatef and gluLookAt" },
    };
    for (u32 i = 0; i < CZ_ARRAY_SIZE(hints); i++) {
        const char *k = hints[i].start;
        const bool family = !strncmp(k, "gl", 2) || !strncmp(k, "GL", 2) || !strncmp(k, "SDL", 3);
        if (family ? !strncmp(name, k, strlen(k)) : !strcmp(name, k)) return hints[i].text;
    }
    return NULL;
}
