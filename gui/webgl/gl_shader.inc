/* GL objects own references to immutable graphics stages compiled by
 * lib/tgl. Only compute kernels use the separate SSBO pattern parser. */
#include <stdlib.h>
#include <cz/vc_vadd.h>

enum { SG_NAME = 64, SG_SYMBOLS = 56, SG_SOURCE = 4096, SG_ATTRS = 8 };
enum { SG_ATTR = 1, SG_VARY, SG_UNIFORM, SG_LOCAL };
enum { SG_INT = 5, SG_SAMPLER = 6, SG_MAT3 = 9, SG_MATRIX = 16 };
typedef struct {
    unsigned refs;
    sl_stage_t layout;
    sl_prog_t *program;
    size_t charge;
    cz_gl_ctx_t *owner;
} sg_stage;
typedef struct {
    char name[SG_NAME];
    int kind, type, location, result;
    bool used;
} sg_symbol;
typedef struct {
    sg_symbol symbols[SG_SYMBOLS];
    int symbols_n, sampler, second_sampler;
    sg_stage *stage;
    unsigned group, bindings[3];
    vc_vec_op compute_op;
    float scale;
} sg_ir;
typedef struct sg_shader {
    int stage, refs;
    bool deleted, compiled, pending;
    struct sg_shader *next_job;
    const char *log;
    char *source;
    char diagnostic[192];
    sg_ir ir;
} sg_shader;
typedef struct {
    char name[SG_NAME];
    int type;
    float data[16];
} sg_uniform;
typedef struct {
    sg_ir vs, fs;
    sg_uniform uniforms[2 * SG_SYMBOLS];
    int base, count, attrs;
    u32 *scratch;
    u32 values[2][SL_MAX_UNIFORMS];
    unsigned units[SL_UNITS];
    u8 from[32];
    sl_native_t *native;
} sg_binary;
typedef struct sg_program {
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

static sg_program *sg_lookup(unsigned id)
{
    unsigned i = id - SG_SHADERS - 1;
    return i < SG_PROGRAMS ? g_ctx->shader.programs[i] : NULL;
}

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
    cz_free(stage);
}

static void sg_free_binary(sg_binary *b)
{
    if (!b) return;
    sg_release(b->vs.stage);
    sg_release(b->fs.stage);
    cz_free(b->native);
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

void glShaderSource(unsigned id, int count, const char *const *src, const int *length)
{
    sg_shader *s = sg_object(id);
    if (!s) return;
    if (count < 0 || count > SG_SOURCE || (count && !src)) { gl_error(GL_INVALID_VALUE); return; }
    char *copy = cz_malloc(SG_SOURCE + 1);
    if (!copy) { gl_error(GL_OUT_OF_MEMORY); return; }
    size_t used = 0;
    for (int i = 0; i < count; ++i) {
        if (!src[i]) { cz_free(copy); gl_error(GL_INVALID_VALUE); return; }
        size_t n = length && length[i] >= 0 ? (size_t)length[i] : strnlen(src[i], SG_SOURCE - used + 1);
        if (n > SG_SOURCE - used || memchr(src[i], 0, n)) {
            cz_free(copy);
            gl_error(GL_INVALID_VALUE);
            return;
        }
        memcpy(copy + used, src[i], n);
        used += n;
    }
    copy[used] = 0;
    sg_wait(s);
    cz_free(s->source);
    s->source = copy;
}

#include "gl_stage.inc"

static void sg_compile(sg_shader *s)
{
    if (s->stage != GL_COMPUTE_SHADER) {
        s->log = stage_compile(s);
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

/* Only sampler2D is supported. Samplers cannot conflict by type and
 * sg_set rejects out-of-range units before changing a uniform. */
void glValidateProgram(unsigned id)
{
    sg_program *p = sg_prog(id);
    if (!p) return;
    p->validated = p->linked && p->exe;
    p->log = p->validated ? NULL : "no linked executable";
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
    u32 words = CZ_MAX(b->vs.stage->program->nv, b->fs.stage->program->nv);
    b->scratch = cz_calloc(words ? words : 1, sizeof(u32));
    if (!b->scratch) return "no stage scratch";
    unsigned used = 0;
    for (int k = 0; k < 2; ++k) {
        sg_ir *ir = k ? &b->fs : &b->vs;
        for (int i = 0; i < ir->symbols_n; ++i) {
            sg_symbol *s = &ir->symbols[i];
            if (s->kind == SG_LOCAL) continue;
            if (k) {
                int j = sg_find(b->vs.symbols, b->vs.symbols_n, s->name);
                sg_symbol *v = j >= 0 ? &b->vs.symbols[j] : NULL;
                if (v && v->kind == SG_LOCAL) v = NULL;
                if (v && (s->kind != v->kind || s->type != v->type)) return "stage declaration mismatch";
                if (s->kind == SG_VARY && s->used) {
                    if (!v || !v->result) return "fragment varying has no vertex output";
                    for (int q = 0; q < s->type; q++)
                        b->from[s->result - 1 + q] = v->result - 1 + q;
                }
            }
            if (!s->used) continue;
            if (s->kind == SG_ATTR) {
                int j = sg_find(p->bindings, p->bindings_n, s->name);
                s->location = j < 0 ? -1 : p->bindings[j].location;
                if (j >= 0) {
                    if (used & (1u << s->location)) return "attribute binding conflict";
                    used |= 1u << s->location;
                }
                ++b->attrs;
            } else if (s->kind == SG_UNIFORM) {
                int j = 0;
                while (j < b->count && strcmp(s->name, b->uniforms[j].name)) ++j;
                if (j == b->count) {
                    ++b->count;
                    strcpy(b->uniforms[j].name, s->name);
                    b->uniforms[j].type = s->type;
                }
                s->location = j;
            }
        }
    }
    for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind != SG_ATTR || !s->used || s->location >= 0) continue;
        int j = 0;
        while (j < SG_ATTRS && (used & (1u << j))) ++j;
        if (j == SG_ATTRS) return "more than eight active attributes";
        s->location = j;
        used |= 1u << j;
    }
    return NULL;
}

void glLinkProgram(unsigned id)
{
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
    /* A missed optimization must leave a valid CPU executable. */
    if (b->fs.stage && !g_ctx->emulated && b->vs.stage->layout.attr_slots <= 8 &&
        b->vs.stage->layout.vary_slots <= 8 && b->fs.stage->layout.nsampler <= 1) {
        sl_native_t *n = cz_calloc(1, sizeof(*n));
        if (n && sl_native_vertex(b->vs.stage->program, &b->vs.stage->layout, n) &&
            sl_native_fragment(b->fs.stage->program, &b->fs.stage->layout, b->from, n))
            b->native = n;
        else
            cz_free(n);
    }
    b->base = (++g_ctx->shader.serial & 0xffffffu) * (2 * SG_SYMBOLS);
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

void glUseProgram(unsigned id)
{
    if (!sg_ready()) return;
    if (id) {
        sg_program *p = sg_prog(id);
        if (!p) return;
        if (!p->linked) { gl_error(GL_INVALID_OPERATION); return; }
    }
    unsigned old = g_ctx->shader.current;
    if (old != id && !gl_sync()) return;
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
        *type = b->uniforms[index].type;
        return b->uniforms[index].name;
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
        [SG_INT] = GL_INT, [SG_SAMPLER] = GL_SAMPLER_2D, [SG_MAT3] = GL_FLOAT_MAT3,
        [SG_MATRIX] = GL_FLOAT_MAT4
    };
    sg_program *p = sg_prog(id);
    if (!p) return;
    int kind;
    const char *symbol = p->linked ? sg_active(p->exe, uniform, index, &kind) : NULL;
    if (!symbol || !count || !type || size < 0 || (size && !name)) {
        gl_error(GL_INVALID_VALUE);
        return;
    }
    *count = 1;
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

int glGetUniformLocation(unsigned id, const char *name)
{
    sg_binary *b = sg_query(id, name);
    if (b) for (int i = 0; i < b->count; ++i)
        if (!strcmp(name, b->uniforms[i].name)) return b->base + i;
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
    if (pname == GL_MAX_SHADER_COMPILER_THREADS_KHR) {
        *out = g_ctx->shader.async_compile;
        return true;
    }
    if (pname != GL_CURRENT_PROGRAM) return false;
    *out = g_ctx->shader.current;
    return true;
}

static void sg_set(int loc, int type, int count, const float *value)
{
    if (!sg_ready() || loc == -1) return;
    if (count < 0 || (count && !value)) { gl_error(GL_INVALID_VALUE); return; }
    sg_binary *b = sg_current();
    if (!b || loc < b->base || loc >= b->base + b->count || count > 1) {
        gl_error(GL_INVALID_OPERATION);
        return;
    }
    sg_uniform *u = &b->uniforms[loc - b->base];
    if (u->type != type && !(type == SG_INT && u->type == SG_SAMPLER)) {
        gl_error(GL_INVALID_OPERATION);
        return;
    }
    if (!count) return;
    if (u->type == SG_SAMPLER && (*value < 0 || *value >= 4)) { gl_error(GL_INVALID_VALUE); return; }
    if (!gl_sync()) return;
    memcpy(u->data, value, sizeof(float) * (type == SG_INT ? 1 : type));
}

void glUniform1f(int loc, float x) { sg_set(loc, 1, 1, &x); }
void glUniform1i(int loc, int x) { float f = (float)x; sg_set(loc, SG_INT, 1, &f); }
void glUniform2f(int loc, float x, float y) { sg_set(loc, 2, 1, (float[]){x,y}); }
void glUniform1fv(int loc, int count, const float *value) { sg_set(loc, 1, count, value); }
void glUniform2fv(int loc, int count, const float *value) { sg_set(loc, 2, count, value); }
void glUniform3fv(int loc, int count, const float *value) { sg_set(loc, 3, count, value); }
void glUniform1iv(int loc, int count, const int *value)
{
    float x = count == 1 && value && loc != -1 ? (float)*value : 0;
    sg_set(loc, SG_INT, count, value ? &x : NULL);
}
void glUniform3f(int loc, float x, float y, float z) { sg_set(loc, 3, 1, (float[]){x,y,z}); }
void glUniform4f(int loc, float x, float y, float z, float w)
{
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

static bool shader_graphics(void)
{
    sg_binary *b = sg_current();
    return b && b->vs.stage && b->fs.stage;
}

static int shader_sampler(void)
{
    sg_binary *b = sg_current();
    if (!b || !b->fs.sampler) return -1;
    return (int)b->uniforms[b->fs.symbols[b->fs.sampler - 1].location].data[0];
}

static int shader_second_sampler(void)
{
    sg_binary *b = sg_current();
    if (!b || !b->fs.second_sampler) return -1;
    return (int)b->uniforms[b->fs.symbols[b->fs.second_sampler - 1].location].data[0];
}

static bool shader_uses_attrib(unsigned index)
{
    sg_binary *b = sg_current();
    if (b) for (int i = 0; i < b->vs.symbols_n; ++i) {
        sg_symbol *s = &b->vs.symbols[i];
        if (s->kind == SG_ATTR && s->used && s->location == (int)index) return true;
    }
    return false;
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
    gl_buffer_t *a = base[b->vs.bindings[1]], *rhs = base[b->vs.bindings[2]];
    u8 *allocation = NULL;
    int rc = cz_vc_dispatch_ssbo(&allocation, buf[0], buf[1], buf[2], x * b->vs.group,
                                b->vs.compute_op, b->vs.scale);
    if (rc) {
        if (rc == -CZ_EIO) {
            a->quarantined = rhs->quarantined = true;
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
