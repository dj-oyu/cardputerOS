/* GL objects own references to immutable graphics stages compiled by
 * lib/tgl. Only compute kernels use the separate SSBO pattern parser. */
#include <stdlib.h>
#include <cz/vc_vadd.h>

enum { SG_NAME = 64, SG_SYMBOLS = 56, SG_SOURCE = 64 * 1024, SG_PARTS = 4096, SG_ATTRS = 8 };
enum { SG_ATTR = 1, SG_VARY, SG_UNIFORM, SG_LOCAL };
enum { SG_INT = 5, SG_IVEC2, SG_IVEC3, SG_IVEC4, SG_MAT3, SG_SAMPLER, SG_CUBE, SG_MAT2, SG_BOOL, SG_MATRIX = 16, SG_VOLUME, SG_ARRAY, SG_UINT, SG_UVEC2, SG_UVEC3, SG_UVEC4, SG_BVEC2, SG_BVEC3, SG_BVEC4 };
enum { SG_LOCATIONS = SL_VERTEX_UNIFORMS + SL_MAX_UNIFORMS + SL_STAGE_UNITS };

static bool sg_sampler(int type) { return type == SG_SAMPLER || type == SG_CUBE || type == SG_VOLUME || type == SG_ARRAY; }
static bool sg_boolean(int type) { return type == SG_BOOL || (type >= SG_BVEC2 && type <= SG_BVEC4); }
static bool sg_unsigned(int type) { return type >= SG_UINT && type <= SG_UVEC4; }
static bool sg_integer(int type) { return (type >= SG_INT && type <= SG_IVEC4) || sg_unsigned(type); }
static int sg_columns(int type)
{
    return type == SG_MAT2 ? 2 : type == SG_MAT3 ? 3 : type == SG_MATRIX ? 4 : 1;
}

static int sg_width(int type)
{
    if (type >= SG_BVEC2 && type <= SG_BVEC4) return type - SG_BVEC2 + 2;
    if (sg_unsigned(type)) return type - SG_UINT + 1;
    if (sg_integer(type)) return type - SG_INT + 1;
    if (sg_sampler(type) || type == SG_BOOL) return 1;
    return type == SG_MAT2 ? 4 : type;
}
typedef struct {
    unsigned refs;
    sl_stage_t layout;
    sl_prog_t *program;
#if (defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)) && !defined(CZ_USER_LIB)
    sl_prog_t *screen;
#endif
    size_t charge;
    cz_gl_ctx_t *owner;
} sg_stage;
typedef struct {
    char name[SG_NAME];
    int kind, type, location, result, block;
    bool used, is_array;
    int count;
} sg_symbol;
typedef struct {
    sg_symbol symbols[SG_SYMBOLS];
    int symbols_n;
    sg_stage *stage;
    unsigned group, bindings[3];
    vc_vec_op compute_op;
    float scale;
} sg_ir;
typedef struct sg_shader {
    int stage, refs;
    bool deleted, compiled, pending, source_current;
    struct sg_shader *next_job;
    const char *log;
    char *source;
    char diagnostic[192];
    sg_ir ir;
} sg_shader;
typedef struct {
    const sg_symbol *decl;      /* belongs to the linked copy of this stage */
    char active[SG_NAME + 3];   /* array reflection includes the [0] suffix */
    int first, offset[2];       /* locations are per element, offsets per word */
} sg_uniform;
#ifndef CZ_USER_LIB
typedef struct {
    unsigned pos, normal, model, projection, rotation, ambient, colour, direction, lights;
} pre_layout;
#endif
typedef struct {
    sg_ir vs, fs;
    gl_tf_layout_t tf;
    unsigned nblock;
    struct { const sl_block_t *decl; unsigned binding; } block[8];
    u8 block_map[2][8];
    sg_uniform uniforms[2 * SG_SYMBOLS];
    /* Uniform locations are dense even when block members have no location. */
    u8 location_index[SG_LOCATIONS];
    int base, count, locations, attrs;
    u32 *scratch;
    u32 *values[2];
    int *integers[2]; /* exact glGetUniformiv, including values beyond FP32 */
    unsigned units[SL_STAGE_UNITS];
    u8 from[32];
    sl_native_t *native, *sprite;
#ifndef CZ_USER_LIB
    sl_native_t *mrt[3], *hdr, *sample_mask, *shared_vertex;
    unsigned mrt_failed;
    pre_layout pre;
    bool pre_checked, pre_match;
#endif
    bool sprite_tried;
#ifdef CZ_USER_LIB
    char *linked_sources; /* immutable until relink, even after shader detach */
    u32 handle;
    bool unsupported;
#endif
} sg_binary;
typedef struct sg_program {
    gl_tf_request_t tf;
    sg_shader *attached[3];
    bool deleted, linked, validated;
    const char *log;
    sg_symbol bindings[SG_SYMBOLS];
    int bindings_n;
    sg_binary *exe;
} sg_program;
typedef struct {
    const char *next, *error;
    char token[SG_NAME];
    sg_ir *ir;
    int stage;
} sg_parser;

static bool sg_fail(sg_parser *p, const char *why)
{
    if (!p->error) p->error = why;
    return false;
}

static bool sg_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool sg_digit(char c) { return c >= '0' && c <= '9'; }

static void sg_next(sg_parser *p)
{
    const char *s = p->next;
    p->token[0] = 0;
    if (p->error) return;
    for (;;) {
        while (*s && (unsigned char)*s <= ' ') ++s;
        if (*s != '/') break;
        if (s[1] == '/') {
            while (*s && *s != '\n') ++s;
        } else if (s[1] == '*') {
            s += 2;
            while (*s && !(s[0] == '*' && s[1] == '/')) ++s;
            if (!*s) { sg_fail(p, "unterminated comment"); return; }
            s += 2;
        } else break;
    }
    const char *start = s;
    if (sg_letter(*s)) {
        while (sg_letter(*s) || sg_digit(*s)) ++s;
    } else if (sg_digit(*s) || (*s == '.' && sg_digit(s[1]))) {
        while (sg_digit(*s)) ++s;
        if (*s == '.') { ++s; while (sg_digit(*s)) ++s; }
        if (*s == 'e' || *s == 'E') {
            ++s;
            if (*s == '+' || *s == '-') ++s;
            if (!sg_digit(*s)) { sg_fail(p, "invalid exponent"); return; }
            while (sg_digit(*s)) ++s;
        }
    } else if (*s) ++s;
    size_t n = (size_t)(s - start);
    if (n >= SG_NAME) { sg_fail(p, "token exceeds 31 characters"); return; }
    memcpy(p->token, start, n);
    p->token[n] = 0;
    p->next = s;
}

static bool sg_take(sg_parser *p, const char *s)
{
    if (p->error || strcmp(p->token, s)) return false;
    sg_next(p);
    return true;
}

static bool sg_name(sg_parser *p, char *name)
{
    if (!sg_letter(*p->token) || !strncmp(p->token, "gl_", 3))
        return sg_fail(p, "expected non-reserved identifier");
    strcpy(name, p->token);
    sg_next(p);
    return true;
}

static int sg_find(sg_symbol *symbols, int n, const char *name)
{
    for (int i = 0; i < n; ++i) if (!strcmp(symbols[i].name, name)) return i;
    return -1;
}

static bool sg_main(sg_parser *p)
{
    return sg_take(p, "void") && sg_take(p, "main") && sg_take(p, "(") &&
           (sg_take(p, ")") || (sg_take(p, "void") && sg_take(p, ")"))) && sg_take(p, "{");
}

static bool sg_number(sg_parser *p, unsigned max, unsigned *value)
{
    if (!sg_digit(*p->token)) return false;
    unsigned x = 0;
    for (const char *s = p->token; *s; ++s) {
        if (!sg_digit(*s)) return false;
        x = 10 * x + (*s - '0');
        if (x > max) return false;
    }
    *value = x;
    sg_next(p);
    return true;
}

/* Match a full, bounded elementwise kernel. Names and binding numbers are
 * resolved from declarations, never inferred from string fragments. */
static bool sg_compute(sg_parser *p)
{
    sg_ir *ir = p->ir;
    if (!(sg_take(p, "layout") && sg_take(p, "(") && sg_take(p, "local_size_x") &&
          sg_take(p, "=") && sg_number(p, 256, &ir->group) && ir->group && sg_take(p, ")") &&
          sg_take(p, "in") && sg_take(p, ";")))
        return sg_fail(p, "expected layout(local_size_x=1..256) in;");
    char names[3][SG_NAME], block[SG_NAME], idx[SG_NAME];
    unsigned slots[3];
    int access[3];
    bool bits = false;
    ir->scale = 1.0f;
    for (int k = 0; k < 3; ++k) {
        if (!sg_take(p, "layout") || !sg_take(p, "(")) return sg_fail(p, "expected three SSBOs");
        bool first = sg_take(p, "std430");
        if ((first && !sg_take(p, ",")) || !sg_take(p, "binding") || !sg_take(p, "=") ||
            !sg_number(p, 7, &slots[k]) || (!first && !(sg_take(p, ",") && sg_take(p, "std430"))) ||
            !sg_take(p, ")")) return sg_fail(p, "expected layout(std430,binding=0..7)");
        access[k] = sg_take(p, "readonly") ? 1 : sg_take(p, "writeonly") ? 2 : 0;
        if (!(sg_take(p, "buffer") && sg_name(p, block) && sg_take(p, "{")))
            return sg_fail(p, "expected buffer block");
        if (!k) bits = !strcmp(p->token, "uint");
        if (!(sg_take(p, bits ? "uint" : "float") &&
              sg_name(p, names[k]) && sg_take(p, "[") && sg_take(p, "]") && sg_take(p, ";") &&
              sg_take(p, "}") && sg_take(p, ";"))) return sg_fail(p, "expected matching float or uint arrays");
        for (int j = 0; j < k; ++j)
            if (!strcmp(names[k], names[j]) || slots[k] == slots[j]) return sg_fail(p, "duplicate SSBO");
    }
    if (!(sg_main(p) && sg_take(p, "uint") && sg_name(p, idx) && sg_take(p, "=") &&
          sg_take(p, "gl_GlobalInvocationID") && sg_take(p, ".") && sg_take(p, "x") && sg_take(p, ";")))
        return sg_fail(p, "expected uint i=gl_GlobalInvocationID.x;");
    bool call = false;
    for (int k = 0; k < 3; ++k) {
        int j = 0;
        while (j < 3 && strcmp(names[j], p->token)) ++j;
        if (j == 3 || access[j] == (k ? 2 : 1) || !strcmp(names[j], idx))
            return sg_fail(p, "invalid SSBO access");
        ir->bindings[k] = slots[j];
        sg_next(p);
        if (!(sg_take(p, "[") && sg_take(p, idx) && sg_take(p, "]")))
            return sg_fail(p, "expected array indexed by invocation ID");
        if (k == 0) {
            if (!sg_take(p, "=")) return sg_fail(p, "expected output assignment");
            if (!bits && (!strcmp(p->token, "min") || !strcmp(p->token, "max"))) {
                ir->compute_op = !strcmp(p->token, "min") ? VC_VEC_MIN : VC_VEC_MAX;
                sg_next(p);
                if (!sg_take(p, "(")) return sg_fail(p, "expected min/max call");
                call = true;
            }
        } else if (k == 1) {
            if (call) {
                if (!sg_take(p, ",")) return sg_fail(p, "expected second argument");
            } else if (bits) {
                if (sg_take(p, "&")) ir->compute_op = VC_VEC_AND;
                else if (sg_take(p, "|")) ir->compute_op = VC_VEC_OR;
                else if (sg_take(p, "^")) ir->compute_op = VC_VEC_XOR;
                else return sg_fail(p, "expected uint bitwise operator");
            } else if (sg_take(p, "+")) ir->compute_op = VC_VEC_ADD;
            else if (sg_take(p, "-")) ir->compute_op = VC_VEC_SUB;
            else if (sg_take(p, "*")) {
                ir->compute_op = VC_VEC_MUL;
                if (sg_digit(*p->token) || *p->token == '.') {
                    char *end;
                    float scale = strtof(p->token, &end);
                    if (*end || !isfinite(scale)) return sg_fail(p, "invalid scale");
                    ir->scale = scale;
                    ir->compute_op = VC_VEC_ADD;
                    sg_next(p);
                    if (!sg_take(p, "+")) return sg_fail(p, "expected scaled sum");
                }
            } else return sg_fail(p, "expected float operator");
        }
    }
    return ((!call || sg_take(p, ")")) && sg_take(p, ";") && sg_take(p, "}")) ||
           sg_fail(p, "expected one elementwise assignment");
}

static bool sg_ready(void)
{
    if (!g_ctx) return false;
    if (gl_inside()) { gl_error(GL_INVALID_OPERATION); return false; }
    return true;
}

static sg_shader *sg_object(unsigned id)
{
    if (!sg_ready()) return NULL;
    sg_shader *s = id && id <= SG_SHADERS ? g_ctx->shader.objects[id-1] : NULL;
    if (!s) gl_error(GL_INVALID_VALUE);
    return s;
}

static sg_program *sg_lookup_in(cz_gl_ctx_t *c, unsigned id)
{
    unsigned i = id - SG_SHADERS - 1;
    return i < SG_PROGRAMS ? c->shader.programs[i] : NULL;
}

static sg_program *sg_lookup(unsigned id) { return sg_lookup_in(g_ctx, id); }

#ifndef CZ_USER_LIB
/* Use only within a nonblocking operation on an already checked binding. */
static sg_binary *sg_bound_binary(cz_gl_ctx_t *c)
{
    sg_program *p = sg_lookup_in(c, c->shader.current);
    return p ? p->exe : NULL;
}
#endif

static sg_program *sg_prog(unsigned id)
{
    if (!sg_ready()) return NULL;
    sg_program *p = sg_lookup(id);
    if (!p) gl_error(GL_INVALID_VALUE);
    return p;
}

static void shader_init(cz_gl_ctx_t *c) { memset(&c->shader, 0, sizeof(c->shader)); }

/* A single worker is shared across contexts. The source is already a private,
 * charged copy. Freeze it and reserve the shader's IR until completion, so
 * there is no second source allocation or dependence on the current binding.
 * Queue mutations never yield on this cooperative kernel. */
static sg_shader *sg_head, *sg_tail;
static cz_waitq_t sg_events = CZ_WAITQ_INIT(sg_events);

static void sg_wait(sg_shader *s)
{
    if (s && s->pending) cz_wait_event(&sg_events, !s->pending, -1);
}

static void sg_release(sg_stage *stage)
{
    if (!stage || --stage->refs) return;
    stage->owner->used_bytes -= stage->charge;
    sl_free(stage->program);
#if (defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)) && !defined(CZ_USER_LIB)
    sl_free(stage->screen);
#endif
    cz_free(stage);
}

static void sg_free_binary(sg_binary *b)
{
    if (!b) return;
    sg_release(b->vs.stage);
    sg_release(b->fs.stage);
#ifdef CZ_USER_LIB
    cz_free(b->linked_sources);
#else
    for (int i = 0; i < 3; ++i) cz_free(b->mrt[i]);
    cz_free(b->hdr);
    cz_free(b->shared_vertex);
    gl_release(b->sample_mask, false);
#endif
    cz_free(b->native);
    cz_free(b->sprite);
    cz_free(b->scratch);
    cz_free(b);
}

static void sg_free_object(sg_shader *s)
{
    sg_wait(s);
    sg_release(s->ir.stage);
    cz_free(s->source);
    cz_free(s);
}

static void shader_destroy(cz_gl_ctx_t *c)
{
    for (int i = 0; i < SG_SHADERS; ++i)
        if (c->shader.objects[i]) sg_free_object(c->shader.objects[i]);
    for (int i = 0; i < SG_PROGRAMS; ++i) {
        sg_program *p = c->shader.programs[i];
        if (p) { sg_free_binary(p->exe); cz_free(p); }
    }
}

unsigned glCreateShader(int type)
{
    if (!sg_ready()) return 0;
    if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER && type != GL_COMPUTE_SHADER) {
        gl_error(GL_INVALID_ENUM);
        return 0;
    }
    for (int i = 0; i < SG_SHADERS; ++i) {
        if (g_ctx->shader.objects[i]) continue;
        if (!gl_objects_available(1)) { gl_error(GL_OUT_OF_MEMORY); return 0; }
        sg_shader *s = cz_calloc(1, sizeof(*s));
        if (!s) break;
        s->stage = type;
        g_ctx->shader.objects[i] = s;
        return i + 1;
    }
    gl_error(GL_OUT_OF_MEMORY);
    return 0;
}

/* Only charge the actual source length. Validate before replacing the
 * old string, which may still be in use by the compiler worker. */
static bool sg_source_parts(int count, const char *const *src, const int *length,
                            char *dst, size_t limit, size_t *size)
{
    size_t used = 0;
    for (int i = 0; i < count; ++i) {
        if (!src[i]) return false;
        bool sized = length && length[i] >= 0;
        size_t n = sized ? (size_t)length[i] : strnlen(src[i], limit - used + 1);
        if (n > limit - used || (sized && memchr(src[i], 0, n))) return false;
        if (dst) memcpy(dst + used, src[i], n);
        used += n;
    }
    *size = used;
    return true;
}

void glShaderSource(unsigned id, int count, const char *const *src, const int *length)
{
    sg_shader *s = sg_object(id);
    if (!s) return;
    size_t size, used;
    if (count < 0 || count > SG_PARTS || (count && !src) ||
        !sg_source_parts(count, src, length, NULL, SG_SOURCE, &size))
        return gl_error(GL_INVALID_VALUE);
    char *copy = cz_malloc(size + 1);
    if (!copy) return gl_error(GL_OUT_OF_MEMORY);
    if (!sg_source_parts(count, src, length, copy, size, &used)) {
        cz_free(copy);
        return gl_error(GL_INVALID_VALUE);
    }
    copy[used] = 0;
    sg_wait(s);
    cz_free(s->source);
    s->source = copy;
    s->source_current = false;
}

#include "gl_stage.inc"

static void sg_compile(sg_shader *s)
{
    if (s->stage != GL_COMPUTE_SHADER) {
        s->log = stage_compile(s);
        s->source_current = !s->log;
        s->compiled = !s->log;
        return;
    }
    sg_parser p = { .next=s->source ? s->source : "", .stage=s->stage, .ir=&s->ir };
    sg_next(&p);
    if (sg_take(&p, "#") && (!sg_take(&p, "version") || !sg_take(&p, "310") || !sg_take(&p, "es")))
        sg_fail(&p, "expected #version 310 es");
    if (!p.error) sg_compute(&p);
    if (*p.token) sg_fail(&p, "unsupported trailing tokens");
    s->log = p.error;
    s->compiled = !s->log;
}

static void sg_compile_queue(void *arg)
{
    (void)arg;
    u64 start = cz_time_us();
    while (sg_head) {
        sg_shader *s = sg_head;
        sg_compile(s);
        sg_head = s->next_job;
        if (!sg_head) sg_tail = NULL;
        s->next_job = NULL;
        s->pending = false;
        cz_waitq_wake_all(&sg_events);
        if (sg_head && cz_time_us() - start >= 5000) {
            cz_yield();
            start = cz_time_us();
        }
    }
}

void glMaxShaderCompilerThreadsKHR(unsigned count)
{
    if (!sg_ready()) return;
    gl_shader_t *state = &g_ctx->shader;
    state->async_compile = count != 0;
    if (!count)
        for (int i = 0; i < SG_SHADERS; ++i) sg_wait(state->objects[i]);
}

void glCompileShader(unsigned id)
{
    sg_shader *s = sg_object(id);
    if (!s) return;
    sg_wait(s);
    sg_release(s->ir.stage);
    memset(&s->ir, 0, sizeof(s->ir));
    s->compiled = false;
    if (s->stage == GL_COMPUTE_SHADER) {
        sg_compile(s);
        return;
    }
    s->ir.stage = cz_calloc(1, sizeof(sg_stage));
    if (!s->ir.stage) { s->log = "stage allocation failed"; return; }
    s->ir.stage->refs = 1;
    s->ir.stage->owner = g_ctx;
    s->ir.stage->layout.vertex = s->stage == GL_VERTEX_SHADER;
#ifndef CZ_USER_LIB
    /* A warm stage needs no compiler thread, stack allocation or wait.
     * Never run the optional fullscreen compiler on the caller's stack. */
    bool probe = s->source != NULL;
#if defined(CZ_FOX_BENCH) || defined(CZ_FOX_GL)
    if (s->ir.stage->owner->shader.fullscreen && !s->ir.stage->layout.vertex) probe = false;
#endif
    if (probe) {
        sl_prog_t *p = sl_cached_stage(s->source, strlen(s->source), &s->ir.stage->layout);
        if (p) {
            s->log = stage_finish(s, p);
            s->compiled = s->source_current = !s->log;
            return;
        }
    }
#endif
    if (!sg_head && !cz_thread_create("gl.compile", sg_compile_queue, NULL, SL_STACK, CZ_PRIO_NORMAL)) {
        s->log = "compiler stack allocation failed";
        return;
    }
    s->pending = true;
    if (sg_tail) sg_tail->next_job = s;
    else sg_head = s;
    sg_tail = s;
    if (!g_ctx->shader.async_compile) sg_wait(s);
}

static void sg_collect(void)
{
    for (int i = 0; i < SG_SHADERS; ++i) {
        sg_shader *s = g_ctx->shader.objects[i];
        if (s && s->deleted && !s->refs) {
            sg_free_object(s);
            g_ctx->shader.objects[i] = NULL;
        }
    }
}

void glDeleteShader(unsigned id)
{
    sg_shader *s = id ? sg_object(id) : NULL;
    if (s) { s->deleted = true; sg_collect(); }
}

unsigned glCreateProgram(void)
{
    if (!sg_ready()) return 0;
    for (int i = 0; i < SG_PROGRAMS; ++i) {
        if (g_ctx->shader.programs[i]) continue;
        if (!gl_objects_available(1)) { gl_error(GL_OUT_OF_MEMORY); return 0; }
        sg_program *p = cz_calloc(1, sizeof(*p));
        if (!p) break;
        g_ctx->shader.programs[i] = p;
        return SG_SHADERS + 1 + i;
    }
    gl_error(GL_OUT_OF_MEMORY);
    return 0;
}

void glAttachShader(unsigned id, unsigned shader)
{
    sg_program *p = sg_prog(id);
    sg_shader *s = sg_object(shader);
    if (!p || !s) return;
    int i = s->stage == GL_VERTEX_SHADER ? 0 : s->stage == GL_FRAGMENT_SHADER ? 1 : 2;
    if (p->attached[i]) { gl_error(GL_INVALID_OPERATION); return; }
    p->attached[i] = s;
    ++s->refs;
}

void glDetachShader(unsigned id, unsigned shader)
{
    sg_program *p = sg_prog(id);
    sg_shader *s = sg_object(shader);
    if (!p || !s) return;
    for (int i = 0; i < 3; ++i) {
        if (p->attached[i] != s) continue;
        p->attached[i] = NULL;
        --s->refs;
        sg_collect();
        return;
    }
    gl_error(GL_INVALID_OPERATION);
}

static bool sg_samplers_valid(const sg_binary *b)
{
    if (!b->fs.stage) return true;
    const sl_stage_t *s = &b->fs.stage->layout;
    unsigned units[TEX_UNITS] = {0};
    for (unsigned i = 0; i < s->nsampler; ++i) {
        unsigned bit = 1u << i;
        unsigned kind = s->cube_mask & bit ? 2 : s->volume_mask & bit ? 3 : s->array_mask & bit ? 4 : 1;
        unsigned *used = &units[b->units[i]];
        if (*used && *used != kind) return false;
        *used = kind;
    }
    return true;
}

void glValidateProgram(unsigned id)
{
    sg_program *p = sg_prog(id);
    if (!p) return;
    p->validated = p->linked && p->exe && sg_samplers_valid(p->exe);
    p->log = p->validated ? NULL : p->linked ? "conflicting sampler types" : "no linked executable";
}

void glBindAttribLocation(unsigned id, unsigned index, const char *name)
{
    sg_program *p = sg_prog(id);
    if (!p) return;
    if (index >= SG_ATTRS || !name || strnlen(name, SG_NAME) >= SG_NAME) { gl_error(GL_INVALID_VALUE); return; }
    if (!strncmp(name, "gl_", 3)) { gl_error(GL_INVALID_OPERATION); return; }
    int i = sg_find(p->bindings, p->bindings_n, name);
    if (i < 0) {
        if (p->bindings_n == SG_SYMBOLS) { gl_error(GL_OUT_OF_MEMORY); return; }
        i = p->bindings_n++;
        strcpy(p->bindings[i].name, name);
    }
    p->bindings[i].location = index;
}

/* The same named block in both stages must describe exactly the same
 * bytes even if their instance names and packed evaluator slots differ. */
static bool sg_link_blocks(sg_binary *b, int k, const sl_stage_t *s)
{
    for (unsigned i = 0; i < s->nblock; ++i) {
        const sl_block_t *d = &s->block[i];
        unsigned j = 0;
        while (j < b->nblock && strcmp(b->block[j].decl->name, d->name)) ++j;
        if (j == b->nblock) {
            if (j == CZ_ARRAY_SIZE(b->block)) return false;
            b->block[b->nblock++].decl = d;
        } else {
            const sl_block_t *v = b->block[j].decl;
            if (v->count != d->count || v->words != d->words) return false;
            for (unsigned m = 0; m < d->count; ++m) {
                const sl_field_t *a = &b->vs.stage->layout.uniform[v->first + m];
                const sl_field_t *f = &s->uniform[d->first + m];
                if (strcmp(a->name, f->name) || a->type != f->type || a->count != f->count ||
                    a->is_array != f->is_array || a->block_word != f->block_word) return false;
            }
        }
        b->block_map[k][i] = (u8)j;
    }
    return true;
}

/* Place the widest attribute first. Only matrices need backtracking:
 * assigning a single slot can never fragment a later matrix allocation.
 * Recursion depth is bounded by the eight available attribute locations. */
static bool sg_place_attributes(sg_ir *ir, unsigned used)
{
    sg_symbol *next = NULL;
    int width = 0;
    for (int i = 0; i < ir->symbols_n; ++i) {
        sg_symbol *s = &ir->symbols[i];
        if (s->kind != SG_ATTR || !s->used || s->location >= 0) continue;
        int cols = sg_columns(s->type);
        if (cols > width) { next = s; width = cols; }
    }
    if (!next) return true;
    for (int j = 0; j + width <= SG_ATTRS; ++j) {
        unsigned mask = ((1u << width) - 1) << j;
        if (used & mask) continue;
        next->location = j;
        if (sg_place_attributes(ir, used | mask)) return true;
        next->location = -1;
        if (width == 1) return false;
    }
    return false;
}

#include "gl_es_feedback.inc"

static const char *sg_link(sg_program *p, sg_binary *b)
{
    for (int k = 0; k < 3; ++k)
        if (p->attached[k] && !p->attached[k]->compiled) return "attached shader failed to compile";
    if (p->attached[2]) {
        if (p->attached[0] || p->attached[1]) return "compute and graphics stages cannot be mixed";
        b->vs = p->attached[2]->ir;
        return NULL;
    }
    if (!p->attached[0] || !p->attached[1]) return "vertex and fragment shaders required";
    b->vs = p->attached[0]->ir;
    b->fs = p->attached[1]->ir;
    b->vs.stage->refs++;
    b->fs.stage->refs++;
    u32 words = CZ_MAX(b->vs.stage->program->nv, b->fs.stage->program->nv * (b->fs.stage->layout.derivatives ? 3u : 1u));
    /* Keep both native 64-word windows intact. Only wide vertex programs
     * need extra storage. The evaluator clears just the scratch prefix. */
    u32 vs_words = CZ_MAX((u32)SL_MAX_UNIFORMS, b->vs.stage->program->uniforms);
    u32 total = vs_words + SL_MAX_UNIFORMS;
    b->scratch = cz_calloc(words + 2*total, sizeof(u32));
    if (!b->scratch) return "no stage scratch";
    b->values[0] = b->scratch + words;
    b->values[1] = b->values[0] + vs_words;
    b->integers[0] = (int *)(b->values[0] + total);
    b->integers[1] = b->integers[0] + vs_words;
    unsigned used = 0;
    for (int k = 0; k < 2; ++k) {
        sg_ir *ir = k ? &b->fs : &b->vs;
        if (!sg_link_blocks(b, k, &ir->stage->layout)) return "uniform block mismatch or limit";
        for (int i = 0; i < ir->symbols_n; ++i) {
            sg_symbol *s = &ir->symbols[i];
            if (s->kind == SG_LOCAL) continue;
            if (k) {
                int j = sg_find(b->vs.symbols, b->vs.symbols_n, s->name);
                sg_symbol *v = j >= 0 ? &b->vs.symbols[j] : NULL;
                if (v && v->kind == SG_LOCAL) v = NULL;
                if (v && (s->kind != v->kind || s->type != v->type ||
                          s->count != v->count || s->is_array != v->is_array))
                    return "stage declaration mismatch";
                if (s->kind == SG_VARY && s->used) {
                    if (!v || !v->result) return "fragment varying has no vertex output";
                    for (int q = 0; q < s->type * s->count; q++)
                        b->from[s->result - 1 + q] = v->result - 1 + q;
                }
            }
            if (!s->used) continue;
            if (s->kind == SG_ATTR) {
                int j = sg_find(p->bindings, p->bindings_n, s->name);
                if (s->location < 0 && j >= 0) s->location = p->bindings[j].location;
                if (s->location >= 0) {
                    int cols = sg_columns(s->type);
                    if (s->location + cols > SG_ATTRS) return "attribute out of range";
                    unsigned mask = ((1u << cols) - 1) << s->location;
                    if (used & mask) return "attribute binding conflict";
                    used |= mask;
                }
                ++b->attrs;
            } else if (s->kind == SG_UNIFORM) {
                int j = 0;
                while (j < b->count && strcmp(s->name, b->uniforms[j].decl->name)) ++j;
                sg_uniform *u = &b->uniforms[j];
                if (j == b->count) {
                    if (s->count > SG_LOCATIONS - b->locations) return "too many uniform locations";
                    ++b->count;
                    u->decl = s;
                    strcpy(u->active, s->name);
                    if (s->is_array) strcat(u->active, "[0]");
                    u->offset[0] = u->offset[1] = -1;
                    u->first = s->block ? -1 : b->locations;
                    if (!s->block) {
                        _Static_assert(2 * SG_SYMBOLS <= 256, "uniform index fits in a byte");
                        memset(b->location_index + b->locations, j, s->count);
                        b->locations += s->count;
                    }
                }
                u->offset[k] = s->result - 1;
            }
        }
    }
    if (!sg_place_attributes(&b->vs, used)) return "no contiguous attribute locations";
    if (!tf_link(p, b)) return "bad transform feedback varying";
    return NULL;
}

#ifndef CZ_USER_LIB
#include "gl_link_cache.inc"
#endif

void glLinkProgram(unsigned id)
{
    if (g_ctx) for (unsigned i = 0; i <= ARR_VAOS; ++i) {
        const gl_feedback_t *tf = &g_ctx->arrays.feedback[i];
        if (tf->active && tf->program == id) return gl_error(GL_INVALID_OPERATION);
    }
    sg_program *p = sg_prog(id);
    if (!p) return;
    if (g_ctx->shader.current == id && !gl_sync()) return;
    sg_binary *b = cz_calloc(1, sizeof(*b));
    if (!b) { gl_error(GL_OUT_OF_MEMORY); return; }
    p->validated = false;
    for (int k = 0; k < 3; ++k) sg_wait(p->attached[k]);
    p->log = sg_link(p, b);
    p->linked = !p->log;
    if (!p->linked) { sg_free_binary(b); return; }
#ifndef CZ_USER_LIB
    /* A missed optimization must leave a valid CPU executable. */
    if (b->fs.stage &&
        !cz_is_emulated() && b->vs.stage->layout.attr_slots <= 32 &&
        b->vs.stage->layout.vary_slots <= 8 && !b->fs.stage->layout.point_coord) {
        sl_native_t *n = cz_calloc(1, sizeof(*n));
        if (n && sg_build_native(p, b, n)) b->native = n;
        else cz_free(n);
    }
#else
    if (b->fs.stage && !b->vs.stage->layout.integer_ops && !b->fs.stage->layout.integer_ops &&
        b->vs.stage->program->uniforms <= SL_MAX_UNIFORMS &&
        !cz_is_emulated() && b->vs.stage->layout.attr_slots <= 8 &&
        b->vs.stage->layout.vary_slots <= 8 && !b->fs.stage->layout.nsampler &&
        !b->fs.stage->layout.point_coord) {
        sg_shader *vs = p->attached[0], *fs = p->attached[1];
        if (vs->source_current && fs->source_current && vs->source && fs->source) {
            size_t v = strlen(vs->source)+1, f = strlen(fs->source)+1;
            if (v <= 4096 && f <= 4096 && (b->linked_sources = cz_malloc(v + f))) {
                memcpy(b->linked_sources, vs->source, v);
                memcpy(b->linked_sources + v, fs->source, f);
            }
        }
    }
#endif
    g_ctx->arrays.stream.buffer = NULL;
    b->base = (++g_ctx->shader.serial & 0x1fffffu) * SG_LOCATIONS;
    sg_free_binary(p->exe);
    p->exe = b;
}

void glDeleteProgram(unsigned id)
{
    sg_program *p = id ? sg_prog(id) : NULL;
    if (!p) return;
    p->deleted = true;
    if (g_ctx->shader.current == id) return;
    for (int k = 0; k < 3; ++k) if (p->attached[k]) --p->attached[k]->refs;
    sg_free_binary(p->exe);
    cz_free(p);
    g_ctx->shader.programs[id - SG_SHADERS - 1] = NULL;
    sg_collect();
}

#ifndef CZ_USER_LIB
static bool layer_continue_pixels(cz_gl_ctx_t *, sg_binary *);
#endif

void glUseProgram(unsigned id)
{
    if (!sg_ready()) return;
    const gl_feedback_t *tf = &g_ctx->arrays.feedback[g_ctx->arrays.tf_name];
    if (tf->active && !tf->paused) return gl_error(GL_INVALID_OPERATION);
    if (id) {
        sg_program *p = sg_prog(id);
        if (!p) return;
        if (!p->linked) { gl_error(GL_INVALID_OPERATION); return; }
    }
    unsigned old = g_ctx->shader.current;
    if (old != id) {
#ifndef CZ_USER_LIB
        if (old && id && !sg_lookup(old)->deleted &&
            layer_continue_pixels(g_ctx, sg_lookup(id)->exe)) {
            g_ctx->shader.current = id;
            return;
        }
#endif
        if (!gl_sync()) return;
    }
    g_ctx->shader.current = id;
    if (old && old != id && sg_lookup(old)->deleted) glDeleteProgram(old);
}

static int sg_length(const char *s) { return s && *s ? (int)strlen(s) + 1 : 0; }

void glGetShaderPrecisionFormat(int stage, int kind, int range[2], int *precision)
{
    if (!sg_ready()) return;
    if ((stage != GL_VERTEX_SHADER && stage != GL_FRAGMENT_SHADER) ||
        kind < GL_LOW_FLOAT || kind > GL_HIGH_INT) {
        gl_error(GL_INVALID_ENUM);
        return;
    }
    if (!range || !precision) { gl_error(GL_INVALID_VALUE); return; }
    bool fp = kind <= GL_HIGH_FLOAT;
    range[0] = fp ? 127 : 31;
    range[1] = fp ? 127 : 30;
    *precision = fp ? 23 : 0;
}

static const char *sg_active(sg_binary *b, bool uniform, unsigned index, int *type)
{
    if (uniform) {
        if (index >= (unsigned)b->count) return NULL;
        *type = b->uniforms[index].decl->type;
        return b->uniforms[index].active;
    }
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR || !s->used) continue;
        if (!index) { *type = s->type; return s->name; }
        --index;
    }
    return NULL;
}

void glGetShaderiv(unsigned id, int pname, int *out)
{
    sg_shader *s = sg_object(id);
    if (!s) return;
    if (!out) { gl_error(GL_INVALID_VALUE); return; }
    if (pname != GL_COMPLETION_STATUS_KHR) sg_wait(s);
    switch (pname) {
    case GL_COMPLETION_STATUS_KHR: *out = !s->pending; break;
    case GL_SHADER_TYPE: *out = s->stage; break;
    case GL_COMPILE_STATUS: *out = s->compiled; break;
    case GL_DELETE_STATUS: *out = s->deleted; break;
    case GL_INFO_LOG_LENGTH: *out = sg_length(s->log); break;
    case GL_SHADER_SOURCE_LENGTH: *out = sg_length(s->source); break;
    default: gl_error(GL_INVALID_ENUM); break;
    }
}

void glGetProgramiv(unsigned id, int pname, int *out)
{
    sg_program *p = sg_prog(id);
    if (!p) return;
    if (!out) { gl_error(GL_INVALID_VALUE); return; }
    switch (pname) {
    case GL_COMPLETION_STATUS_KHR: *out = GL_TRUE; break;
    case GL_VALIDATE_STATUS: *out = p->validated; break;
    case GL_ACTIVE_UNIFORM_MAX_LENGTH:
    case GL_ACTIVE_ATTRIBUTE_MAX_LENGTH: {
        *out = 0;
        if (!p->linked) break;
        int type;
        for (unsigned i = 0; ; ++i) {
            const char *name = sg_active(p->exe, pname == GL_ACTIVE_UNIFORM_MAX_LENGTH, i, &type);
            if (!name) break;
            int n = sg_length(name);
            if (*out < n) *out = n;
        }
        break;
    }
    case GL_LINK_STATUS: *out = p->linked; break;
    case GL_DELETE_STATUS: *out = p->deleted; break;
    case GL_INFO_LOG_LENGTH: *out = sg_length(p->log); break;
    case GL_ATTACHED_SHADERS: *out = !!p->attached[0] + !!p->attached[1] + !!p->attached[2]; break;
    case GL_ACTIVE_ATTRIBUTES: *out = p->linked ? p->exe->attrs : 0; break;
    case GL_TRANSFORM_FEEDBACK_VARYING_MAX_LENGTH:
        *out = 0;
        if (p->linked) for (int i = 0; i < p->exe->tf.count; ++i)
            *out = CZ_MAX(*out, (int)strlen(p->exe->tf.name[i])+1);
        break;
    case GL_TRANSFORM_FEEDBACK_VARYINGS: *out = p->linked ? p->exe->tf.count : 0; break;
    case GL_TRANSFORM_FEEDBACK_BUFFER_MODE: *out = p->linked ? p->exe->tf.mode : 0; break;
    case GL_ACTIVE_UNIFORM_BLOCK_MAX_NAME_LENGTH:
        *out = 0;
        if (p->linked) for (unsigned i = 0; i < p->exe->nblock; ++i)
            *out = CZ_MAX(*out, (int)strlen(p->exe->block[i].decl->name)+1);
        break;
    case GL_ACTIVE_UNIFORM_BLOCKS: *out = p->linked ? (int)p->exe->nblock : 0; break;
    case GL_ACTIVE_UNIFORMS: *out = p->linked ? p->exe->count : 0; break;
    case GL_COMPUTE_WORK_GROUP_SIZE:
        if (!p->linked || !p->exe->vs.group) { gl_error(GL_INVALID_OPERATION); return; }
        out[0] = p->exe->vs.group;
        out[1] = out[2] = 1;
        break;
    default: gl_error(GL_INVALID_ENUM); break;
    }
}

static void sg_log(const char *msg, int size, int *length, char *out)
{
    if (size < 0 || (size && !out)) { gl_error(GL_INVALID_VALUE); return; }
    int n = msg ? (int)strlen(msg) : 0;
    if (n >= size) n = size ? size - 1 : 0;
    if (n) memcpy(out, msg, n);
    if (size) out[n] = 0;
    if (length) *length = n;
}

static void sg_get_active(unsigned id, bool uniform, unsigned index, int size, int *length,
                          int *count, unsigned *type, char *name)
{
    static const unsigned types[] = {
        [1] = GL_FLOAT, [2] = GL_FLOAT_VEC2, [3] = GL_FLOAT_VEC3, [4] = GL_FLOAT_VEC4,
        [SG_INT] = GL_INT, [SG_IVEC2] = GL_INT_VEC2, [SG_IVEC3] = GL_INT_VEC3,
        [SG_IVEC4] = GL_INT_VEC4, [SG_MAT2] = GL_FLOAT_MAT2,
        [SG_SAMPLER] = GL_SAMPLER_2D, [SG_CUBE] = GL_SAMPLER_CUBE, [SG_MAT3] = GL_FLOAT_MAT3,
        [SG_VOLUME] = GL_SAMPLER_3D, [SG_ARRAY] = GL_SAMPLER_2D_ARRAY,
        [SG_UINT] = GL_UNSIGNED_INT, [SG_UVEC2] = GL_UNSIGNED_INT_VEC2,
        [SG_UVEC3] = GL_UNSIGNED_INT_VEC3, [SG_UVEC4] = GL_UNSIGNED_INT_VEC4,
        [SG_BOOL] = GL_BOOL, [SG_BVEC2] = GL_BOOL_VEC2,
        [SG_BVEC3] = GL_BOOL_VEC3, [SG_BVEC4] = GL_BOOL_VEC4, [SG_MATRIX] = GL_FLOAT_MAT4
    };
    sg_program *p = sg_prog(id);
    if (!p) return;
    int kind;
    const char *symbol = p->linked ? sg_active(p->exe, uniform, index, &kind) : NULL;
    if (!symbol || !count || !type || size < 0 || (size && !name)) {
        gl_error(GL_INVALID_VALUE);
        return;
    }
    *count = uniform ? p->exe->uniforms[index].decl->count : 1;
    *type = types[kind];
    sg_log(symbol, size, length, name);
}

void glGetActiveUniform(unsigned id, unsigned index, int size, int *length,
                        int *count, unsigned *type, char *name)
{
    sg_get_active(id, true, index, size, length, count, type, name);
}

void glGetActiveAttrib(unsigned id, unsigned index, int size, int *length,
                       int *count, unsigned *type, char *name)
{
    sg_get_active(id, false, index, size, length, count, type, name);
}

void glGetProgramInfoLog(unsigned id, int size, int *length, char *out)
{
    sg_program *p = sg_prog(id);
    if (p) sg_log(p->log, size, length, out);
}

void glGetShaderInfoLog(unsigned id, int size, int *length, char *out)
{
    sg_shader *s = sg_object(id);
    if (s) {
        sg_wait(s);
        sg_log(s->log, size, length, out);
    }
}

static sg_binary *sg_query(unsigned id, const char *name)
{
    sg_program *p = sg_prog(id);
    if (!p) return NULL;
    if (!name) { gl_error(GL_INVALID_VALUE); return NULL; }
    if (!p->linked) { gl_error(GL_INVALID_OPERATION); return NULL; }
    return p->exe;
}

int glGetAttribLocation(unsigned id, const char *name)
{
    sg_binary *b = sg_query(id, name);
    if (!b) return -1;
    int i = sg_find(b->vs.symbols, b->vs.symbols_n, name);
    if (i < 0) return -1;
    sg_symbol *s = &b->vs.symbols[i];
    return s->kind == SG_ATTR && s->used ? s->location : -1;
}

unsigned glGetUniformBlockIndex(unsigned id, const char *name)
{
    sg_binary *b = sg_query(id, name);
    if (b) for (unsigned i = 0; i < b->nblock; ++i)
        if (!strcmp(name, b->block[i].decl->name)) return i;
    return GL_INVALID_INDEX;
}

void glUniformBlockBinding(unsigned id, unsigned block, unsigned binding)
{
    sg_program *p = sg_prog(id);
    if (!p) return;
    if (!p->linked || block >= p->exe->nblock || binding >= ARR_SSBO)
        return gl_error(GL_INVALID_VALUE);
    if (gl_sync()) p->exe->block[block].binding = binding;
}

int glGetUniformLocation(unsigned id, const char *name)
{
    sg_binary *b = sg_query(id, name);
    if (!b) return -1;
    for (int i = 0; i < b->count; ++i) {
        const sg_uniform *u = &b->uniforms[i];
        const sg_symbol *s = u->decl;
        if (s->block) continue;
        size_t n = strlen(s->name);
        if (strncmp(name, s->name, n)) continue;
        const char *at = name + n;
        if (!*at) return b->base + u->first;
        if (!s->is_array || *at++ != '[' || !sg_digit(*at)) continue;
        if (*at == '0' && at[1] != ']') return -1;
        int element = 0;
        while (sg_digit(*at)) {
            element = 10 * element + (*at++ - '0');
            if (element >= s->count) return -1;
        }
        if (*at == ']' && !at[1]) return b->base + u->first + element;
    }
    return -1;
}

static bool shader_bound(void) { return g_ctx && g_ctx->shader.current; }
static bool shader_active(void) { return shader_bound(); }
static sg_binary *sg_current(void)
{
    return shader_bound() ? sg_lookup(g_ctx->shader.current)->exe : NULL;
}

static bool shader_get(int pname, int *out)
{
    if (pname == GL_MAX_VERTEX_UNIFORM_VECTORS) { *out = SL_VERTEX_UNIFORMS / 4; return true; }
    if (pname == GL_MAX_FRAGMENT_UNIFORM_VECTORS) { *out = SL_MAX_UNIFORMS / 4; return true; }
    if (pname == GL_MAX_SHADER_COMPILER_THREADS_KHR) {
        *out = g_ctx->shader.async_compile;
        return true;
    }
    if (pname != GL_CURRENT_PROGRAM) return false;
    *out = g_ctx->shader.current;
    return true;
}

static sg_uniform *sg_location(sg_binary *b, int loc, int *element)
{
    if (b && loc >= b->base && loc - b->base < b->locations) {
        int offset = loc - b->base;
        sg_uniform *u = &b->uniforms[b->location_index[offset]];
        *element = offset - u->first;
        return u;
    }
    gl_error(GL_INVALID_OPERATION);
    return NULL;
}

/* Update both stages at the uniform change, not for every vertex. Keep
 * integers in their original representation, including values beyond 2^24. */
#ifndef CZ_USER_LIB
#include "gl_uniform_runs.inc"
#include "gl_uniform_batch.h"
/* Common single vectors and matrices. Compare raw words even when the
 * source is not naturally aligned. No reads beyond the last component. */
static inline bool same_uniform(const u32 *dst, const void *src, unsigned words)
{
    const u8 *p = src;
    while (words >= 2) {
        u64 a, b;
        __builtin_memcpy(&a, dst, sizeof(a));
        __builtin_memcpy(&b, p, sizeof(b));
        if (a != b) return false;
        words -= 2;
        dst += 2;
        p += 8;
    }
    if (!words) return true;
    u32 tail;
    __builtin_memcpy(&tail, p, sizeof(tail));
    return *dst == tail;
}
#endif

/* The binding and program cannot change between consecutive setters.
 * The first effective change captures all preceding geometry. */
typedef struct {
    cz_gl_ctx_t *ctx;
    sg_binary *binary;
    bool saved;
} sg_updates;

static void sg_write(sg_updates *group, int loc, int type, int count, const void *value)
{
    if (loc == -1) return;
    if (count < 0 || (count && !value)) { gl_error(GL_INVALID_VALUE); return; }
    sg_binary *b = group ? group->binary : sg_current();
    int element;
    sg_uniform *u = sg_location(b, loc, &element);
    if (!u) return;
    const sg_symbol *s = u->decl;
    bool sampler = sg_sampler(s->type);
    bool boolean = sg_boolean(s->type) && sg_width(s->type) == sg_width(type) &&
                   (sg_integer(type) || (type >= 1 && type <= 4));
    if ((!s->is_array && count > 1) || (s->type != type && !boolean && !(type == SG_INT && sampler))) {
        gl_error(GL_INVALID_OPERATION);
        return;
    }
    if (!count) return;
    count = CZ_MIN(count, s->count - element);
    if (sampler) {
        const int *units = value;
        for (int i = 0; i < count; ++i)
            if ((unsigned)units[i] >= TEX_UNITS) return gl_error(GL_INVALID_VALUE);
        if (!gl_sync()) return;
        for (int i = 0; i < count; ++i)
            b->units[u->offset[1] + element + i] = (unsigned)units[i];
        return;
    }
    int width = sg_width(type);
#ifndef CZ_USER_LIB
    /* Rebinding the same matrix or colour must not split a pending draw
     * range. Compare the actual words in both stages, including signed
     * zero and NaN payloads. Integers and booleans use converted storage. */
    cz_gl_ctx_t *c = group ? group->ctx : g_ctx;
    bool pending = !group || !group->saved;
    if (pending && c->batch_count && !boolean && !sg_integer(type)) {
        bool same = true;
        for (int k = 0; k < 2; ++k) {
            if (u->offset[k] < 0) continue;
            const u32 *dst = b->values[k] + u->offset[k] + width * element;
            if (!same_uniform(dst, value, width * count)) {
                same = false;
                break;
            }
        }
        if (same) return;
    }
    if (pending) {
        if (!save_uniform_run(c, b) && !gl_sync()) return;
        if (group) group->saved = true;
    }
#else
    if (!gl_sync()) return;
#endif
    for (int k = 0; k < 2; ++k) {
        if (u->offset[k] < 0) continue;
        int start = u->offset[k] + width * element;
        u32 *dst = b->values[k] + start;
        if (boolean) {
            /* Shared stage IR represents boolean true as a full bit mask. */
            for (int i = 0; i < width * count; ++i) {
                /* The browser command stream need not be float-aligned. */
                u32 word;
                __builtin_memcpy(&word, (const u8 *)value + sizeof(word)*i, sizeof(word));
                bool on = sg_integer(type) ? word != 0 : (word & 0x7fffffffu) != 0;
                dst[i] = on ? ~0u : 0;
            }
            continue;
        }
        if (!sg_integer(type)) {
            switch (width * count) {
            case 3: __builtin_memcpy(dst, value, 12); break;
            case 9: __builtin_memcpy(dst, value, 36); break;
            case 16: __builtin_memcpy(dst, value, 64); break;
            default: memcpy(dst, value, sizeof(u32) * width * count); break;
            }
            continue;
        }
        /* Signed ints use numeric floats in the original IR. Unsigned
         * uniforms retain their complete bit pattern through evaluation. */
        int *raw = b->integers[k] + start;
        memcpy(raw, value, sizeof(int) * width * count);
        for (int i = 0; i < width * count; ++i) {
            if (sg_unsigned(type)) { dst[i] = (u32)raw[i]; continue; }
            float x = (float)raw[i];
            memcpy(dst + i, &x, sizeof x);
        }
    }
}

static void sg_set(int loc, int type, int count, const void *value)
{
    if (sg_ready()) sg_write(NULL, loc, type, count, value);
}

#ifndef CZ_USER_LIB
void cz_webgl_uniform_batch(const cz_webgl_uniform_t *items, unsigned n)
{
    cz_gl_ctx_t *c = g_ctx;
    if (!n || !c) return;
    if (c->in_begin) { gl_error(GL_INVALID_OPERATION); return; }
    sg_updates group = {.ctx=c, .binary=sg_bound_binary(c)};
    for (unsigned i = 0; i < n; ++i) {
        const cz_webgl_uniform_t *v = &items[i];
        int type = v->kind;
        /* Matrix-2 uses 10 in the web command queue, SG_SAMPLER in GL. */
        if (type == 10) type = SG_MAT2;
        else if ((type < 1 || type > 4) && type != SG_MAT3 && type != SG_MATRIX) {
            gl_error(GL_INVALID_VALUE);
            continue;
        }
        sg_write(&group, v->loc, type, v->count, v->data);
    }
}
#endif

static void sg_read(unsigned id, int loc, float *fv, int *iv)
{
    sg_program *p = sg_prog(id);
    if (!p) return;
    if (!fv && !iv) { gl_error(GL_INVALID_VALUE); return; }
    sg_binary *b = p->linked ? p->exe : NULL;
    int element;
    sg_uniform *u = sg_location(b, loc, &element);
    if (!u) return;
    int type = u->decl->type;
    int width = sg_width(type);
    int k = u->offset[0] < 0;
    const u32 *src = sg_sampler(type) ? &b->units[u->offset[1] + element]
                                       : b->values[k] + u->offset[k] + width * element;
    for (int i = 0; i < width; ++i) {
        if (sg_boolean(type)) {
            if (iv) iv[i] = src[i] != 0;
            else fv[i] = src[i] != 0;
        } else if (sg_integer(type) || sg_sampler(type)) {
            int x = sg_sampler(type) ? (int)*src : b->integers[k][u->offset[k] + width * element + i];
            if (iv) iv[i] = x;
            else fv[i] = sg_unsigned(type) ? (float)(u32)x : (float)x;
        } else {
            float x;
            memcpy(&x, src + i, sizeof x);
            if (fv) fv[i] = x;
            else iv[i] = isnan(x) ? 0 : x >= 2147483648.0f ? 2147483647 :
                         x <= -2147483648.0f ? (-2147483647 - 1) : (int)roundf(x);
        }
    }
}

void glGetUniformfv(unsigned id, int loc, float *value) { sg_read(id, loc, value, NULL); }
void glGetUniformuiv(unsigned id, int loc, unsigned *value) { sg_read(id, loc, NULL, (int *)value); }
void glUniform1ui(int loc, unsigned x) { sg_set(loc, SG_UINT, 1, &x); }
void glUniform2ui(int loc, unsigned x, unsigned y) { sg_set(loc, SG_UVEC2, 1, (unsigned[]){x,y}); }
void glUniform3ui(int loc, unsigned x, unsigned y, unsigned z) { sg_set(loc, SG_UVEC3, 1, (unsigned[]){x,y,z}); }
void glUniform4ui(int loc, unsigned x, unsigned y, unsigned z, unsigned w) { sg_set(loc, SG_UVEC4, 1, (unsigned[]){x,y,z,w}); }
void glUniform1uiv(int loc, int count, const unsigned *value) { sg_set(loc, SG_UINT, count, value); }
void glUniform2uiv(int loc, int count, const unsigned *value) { sg_set(loc, SG_UVEC2, count, value); }
void glUniform3uiv(int loc, int count, const unsigned *value) { sg_set(loc, SG_UVEC3, count, value); }
void glUniform4uiv(int loc, int count, const unsigned *value) { sg_set(loc, SG_UVEC4, count, value); }
void glGetUniformiv(unsigned id, int loc, int *value) { sg_read(id, loc, NULL, value); }
void glUniform1f(int loc, float x) { sg_set(loc, 1, 1, &x); }
void glUniform1i(int loc, int x) { sg_set(loc, SG_INT, 1, &x); }
void glUniform2f(int loc, float x, float y) { sg_set(loc, 2, 1, (float[]){x,y}); }
void glUniform1fv(int loc, int count, const float *value) { sg_set(loc, 1, count, value); }
void glUniform2fv(int loc, int count, const float *value) { sg_set(loc, 2, count, value); }
void glUniform3fv(int loc, int count, const float *value) { sg_set(loc, 3, count, value); }
void glUniform2i(int loc, int x, int y) { sg_set(loc, SG_IVEC2, 1, (int[]){x,y}); }
void glUniform3i(int loc, int x, int y, int z) { sg_set(loc, SG_IVEC3, 1, (int[]){x,y,z}); }
void glUniform4i(int loc, int x, int y, int z, int w) { sg_set(loc, SG_IVEC4, 1, (int[]){x,y,z,w}); }
void glUniform1iv(int loc, int count, const int *value) { sg_set(loc, SG_INT, count, value); }
void glUniform2iv(int loc, int count, const int *value) { sg_set(loc, SG_IVEC2, count, value); }
void glUniform3iv(int loc, int count, const int *value) { sg_set(loc, SG_IVEC3, count, value); }
void glUniform4iv(int loc, int count, const int *value) { sg_set(loc, SG_IVEC4, count, value); }
void glUniformMatrix2fv(int loc, int count, int transpose, const float *value)
{
    if (transpose) { gl_error(GL_INVALID_VALUE); return; }
    sg_set(loc, SG_MAT2, count, value);
}
void glUniform3f(int loc, float x, float y, float z) { sg_set(loc, 3, 1, (float[]){x,y,z}); }
void glUniform4f(int loc, float x, float y, float z, float w)
{
#ifndef CZ_USER_LIB
    /* Projected vertices already captured their uniforms. A vertex-only
     * vec4 needs no range snapshot or generic conversion in this case. */
    cz_gl_ctx_t *c = g_ctx;
    if (c && c->batch_projected && c->batch_count && !c->in_begin && loc >= 0) {
        sg_binary *b = sg_bound_binary(c);
        int element;
        sg_uniform *u = sg_location(b, loc, &element);
        if (!u) return;
        if (u->decl->type == 4 && u->offset[0] >= 0 && u->offset[1] < 0) {
            __builtin_memcpy(b->values[0] + u->offset[0] + 4 * element,
                             ((float[]){x,y,z,w}), 4 * sizeof(float));
            c->projection_dirty = true;
            return;
        }
    }
#endif
    sg_set(loc, 4, 1, (float[]){x,y,z,w});
}
void glUniformMatrix3fv(int loc, int count, int transpose, const float *value)
{
    if (transpose) { gl_error(GL_INVALID_VALUE); return; }
    sg_set(loc, SG_MAT3, count, value);
}
void glUniform4fv(int loc, int count, const float *value) { sg_set(loc, 4, count, value); }
void glUniformMatrix4fv(int loc, int count, int transpose, const float *value)
{
    if (transpose) { gl_error(GL_INVALID_VALUE); return; }
    sg_set(loc, SG_MATRIX, count, value);
}

/* Resolve the current indexed ranges before queuing a draw. No pointer
 * into a mutable buffer survives a draw or is retained by a shader. */
static bool sg_upload_blocks(sg_binary *b)
{
    if (!gl_sync()) return false;
    for (int k = 0; k < 2; ++k) {
        const sl_stage_t *stage = &(k ? b->fs.stage : b->vs.stage)->layout;
        for (unsigned i = 0; i < stage->nblock; ++i) {
            const sl_block_t *block = &stage->block[i];
            unsigned binding = b->block[b->block_map[k][i]].binding;
            void *data;
            size_t size;
            if (!arrays_ubo(binding, &data, &size) || size < block->words * sizeof(u32)) return false;
            for (unsigned j = block->first; j < block->first + block->count; ++j) {
                const sl_field_t *f = &stage->uniform[j];
                int type = stage_type(f->type);
                int cols = sg_columns(type), rows = sg_width(type) / cols;
                u32 *dst = b->values[k] + f->offset;
                for (unsigned col = 0; col < cols * f->count; ++col) {
                    const u8 *src = (const u8 *)data + (f->block_word + 4*col) * sizeof(u32);
                    for (int r = 0; r < rows; ++r) {
                        u32 x;
                        memcpy(&x, src + r*sizeof(u32), sizeof x);
                        if (sg_boolean(type)) x = x ? ~0u : 0;
                        else if (sg_integer(type) && !sg_unsigned(type)) {
                            float v = (float)(i32)x;
                            memcpy(&x, &v, sizeof x);
                        }
                        *dst++ = x;
                    }
                }
            }
        }
    }
    return true;
}

static bool shader_graphics(void)
{
    sg_binary *b = sg_current();
    return b && b->vs.stage && b->fs.stage && sg_samplers_valid(b) && (!b->nblock || sg_upload_blocks(b));
}

static bool shader_cube(unsigned index)
{
    sg_binary *b = sg_current();
    return b && b->fs.stage && (b->fs.stage->layout.cube_mask & (1u << index));
}

static int shader_volume(unsigned index)
{
    sg_binary *b = sg_current();
    if (!b || !b->fs.stage) return 0;
    const sl_stage_t *s = &b->fs.stage->layout;
    return s->volume_mask & (1u << index) ? GL_TEXTURE_3D :
           s->array_mask & (1u << index) ? GL_TEXTURE_2D_ARRAY : 0;
}

static int shader_sampler(unsigned index)
{
    sg_binary *b = sg_current();
    if (!b || !b->fs.stage || index >= b->fs.stage->layout.nsampler) return -1;
    return (int)b->units[index];
}

static unsigned shader_attrib_mask(void)
{
    unsigned mask = 0;
    sg_binary *b = sg_current();
    if (b) for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind == SG_ATTR && s->used && (unsigned)s->location < ARR_ATTRIBUTES)
            mask |= ((1u << sg_columns(s->type)) - 1) << s->location;
    }
    return mask;
}

#include "gl_eval.inc"

void glDispatchCompute(unsigned x, unsigned y, unsigned z)
{
    if (!sg_ready()) return;
    sg_binary *b = sg_current();
    if (!b || !b->vs.group) { gl_error(GL_INVALID_OPERATION); return; }
    if (y > 1 || z > 1 || x > 65536u / b->vs.group) { gl_error(GL_INVALID_VALUE); return; }
    if (!x || !y || !z) return;
    size_t bytes = sizeof(float) * x * b->vs.group;
    void *buf[3];
    for (int i = 0; i < 3; ++i) {
        size_t n;
        if (!arrays_ssbo(b->vs.bindings[i], &buf[i], &n) || n < bytes) {
            gl_error(GL_INVALID_OPERATION);
            return;
        }
    }
    gl_buffer_t **base = g_ctx->arrays.base;
    gl_buffer_t *dst = base[b->vs.bindings[0]];
#ifndef CZ_USER_LIB
    gl_buffer_t *a = base[b->vs.bindings[1]], *rhs = base[b->vs.bindings[2]];
#endif
    u8 *allocation = NULL;
    int rc = cz_vc_dispatch_ssbo(&allocation, buf[0], buf[1], buf[2], x * b->vs.group,
                                b->vs.compute_op, b->vs.scale);
    if (rc) {
        if (rc == -CZ_EIO) {
#ifndef CZ_USER_LIB
            a->quarantined = rhs->quarantined = true;
#endif
            g_ctx->lost = true;
        }
        gl_error(GL_INVALID_OPERATION);
        return;
    }
    if (!allocation) return; /* CPU wrote the validated destination directly. */
    if (dst->length == bytes) {
        arrays_release(dst);
        g_ctx->used_bytes += bytes;
        dst->guarded_base = allocation;
        dst->bytes = allocation + 64;
    } else {
        /* A partial dispatch must preserve the untouched suffix. */
        memcpy(dst->bytes, allocation + 64, bytes);
        (cz_free)(allocation);
    }
}

void glMemoryBarrier(unsigned barriers)
{
    if (!sg_ready()) return;
    /* All SSBO reads/writes are complete when dispatch returns. */
    if (barriers != GL_ALL_BARRIER_BITS &&
        (barriers & ~(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT)))
        gl_error(GL_INVALID_VALUE);
}
