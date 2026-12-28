#pragma once

enum { SG_SHADERS = 64, SG_PROGRAMS = 32 };
typedef struct {
    struct sg_shader *objects[SG_SHADERS];
    struct sg_program *programs[SG_PROGRAMS];
    unsigned current;
    unsigned serial;
    bool async_compile;
#if (defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)) && !defined(CZ_USER_LIB)
    bool fullscreen;
    int target_id[TEX_COUNT + 1];
#endif
} gl_shader_t;

#ifdef CZ_GL_EXTENDED_IMPL
static bool shader_bound(void);
static bool shader_active(void);
static bool shader_graphics(void);
static bool shader_uses_attrib(unsigned index);
static bool shader_array_vertex(unsigned element);
static int shader_sampler(unsigned index);
static bool shader_get(int pname, int *out);
static void shader_init(cz_gl_ctx_t *c);
static void shader_destroy(cz_gl_ctx_t *c);
#endif
