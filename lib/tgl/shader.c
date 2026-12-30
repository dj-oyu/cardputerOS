/* GLSL for one pixel to the scalar operations of shader.h.
 *
 * One pass over the tokens, and no tree: a function call goes back to the
 * function's tokens, a loop to its body's.  Values never change once made
 * (so equal operations are found and constants fold on the way); a variable
 * is a row of slots that name its current values.  16 pixels run together,
 * so `if` does not branch: assignments under a condition choose between the
 * new and the old value, and `break`, `continue` and `return` take pixels
 * out of the masks of the blocks they leave ("levels").  Only a loop, and an
 * expensive `if` that may be skipped, give a variable a value that is written
 * twice (a "phi").
 *
 * The QPU cannot address its registers by a value: an element of an array at
 * an index known only while running is chosen among all of them. */
#include "shader.h"
#include "shader_stage.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_TOK = 24000, MAX_INS = 12000, MAX_SLOT = 2048, MAX_VAR = 256, MAX_LEVEL = 64, MAX_K = 1024, MAX_FUNC = 64,
       MAX_PARAM = 12, MAX_MACRO = 96, MAX_TRIPS = 1024, SAVE_WORDS = 40000, UNROLL = 160, SKIP_FROM = 30, FLAT_MOST = 4000,
       MAX_STRUCT = 24, MAX_FIELD = 16, MAX_COMPS = 32, MAX_ELEMS = 64, FREE_TRIPS = 128 };
enum { T_END, T_ID, T_NUM, T_INT, T_UINT, T_OP };
enum { B_VOID, B_FLOAT, B_INT, B_UINT, B_BOOL, B_STRUCT, B_SAMPLER, B_CUBE, B_VOLUME, B_ARRAY };       /* a sampler: a constant, its texture's number */

#ifdef CZ_SELFTEST_TGL
int sl_unroll = UNROLL;                         /* the tests want both ways   */
#else
enum { sl_unroll = UNROLL };
#endif
typedef struct { u8 kind; u16 len; int line; const char *s; union { float f; u32 u; }; } tok_t;
typedef struct { u8 base, cols, rows; } type_t;             /* vecN: 1 x N, matN: N x N; a struct: its number, its size */
typedef struct {
    type_t t;
    u8  cc;                         /* bool: cc(c[0]) is the value            */
    bool some;                      /* element `pick` of the array `var`, known only while running */
    i16 var, base;                  /* can be assigned to: c[i] is slot base + at[i] of the variable */
    i32 pick;
    u8  at[MAX_COMPS];
    i32 c[MAX_COMPS];
} val_t;
typedef struct { const char *s; u16 len; bool ro; type_t t; i32 slot, level, elems; } var_t;     /* elems: 0, or an array */
typedef struct { const char *s; u16 len; int n; struct { const char *s; u16 len; type_t t; u8 at; } f[MAX_FIELD]; } struct_t;
/* The pixels a block works on: cc(x), or all. */
typedef struct { i32 x; u8 cc; bool all, plain; } level_t;  /* plain: as many as the block around it */
typedef struct { const char *s; u16 len; bool busy; type_t ret; i32 body; int np; struct { tok_t name; type_t t; u8 io; } p[MAX_PARAM]; } func_t;
typedef struct { const tok_t *name; const tok_t *body; int n, np; bool func, busy; const tok_t *p[MAX_PARAM]; } macro_t;

typedef struct {
    tgl_error_t *err;
    sl_stage_t *stage;
    sl_guard_t *guards;
    u32 *nguards;
    int forced;
    const tok_t *instance[8];
    i32 member_var[32];
    const tok_t *member_name[32]; /* root identifier, including flattened structures */
    i32 varying_var[16];                       /* output variables of the vertex stage */
    const char *src;
    jmp_buf jump;
    tok_t *raw, *tok;
    i32 nraw, ntok, pos;
    u32 steps;
    uintptr_t stack;                            /* where sl_compile() was     */
    macro_t m[MAX_MACRO]; int nm;
    sl_ins_t *ins;
    i32 n, nv;
    u32 k[MAX_K]; i32 nk;
    i32 slot[MAX_SLOT]; i32 nslot;
    u8  touched[MAX_SLOT], cut[MAX_LEVEL];      /* assigned to; pixels taken out */
    var_t v[MAX_VAR]; i32 nvar, nglobal, fbase;
    level_t lev[MAX_LEVEL]; i32 level;
    func_t f[MAX_FUNC]; i32 nf;
    struct_t st[MAX_STRUCT]; i32 nst;
    i32 calls, flevel, fret, fbody, loop;       /* loop: its level, or -1     */
    type_t rtype;
    i32 *save, nsave;
    u32 user;                                   /* floats of uniforms         */
    u32 texcalls;                               /* texture() so far, also those taken back */
    i32 texsize[SL_STAGE_UNITS][2];                   /* the inputs with it         */
    i32 out, dead;                              /* the variables of the colour, of discard */
    val_t args[192]; i32 nargs;                 /* of the calls being read    */
} sl_t;

static const type_t t_void = { B_VOID, 0, 0 }, t_float = { B_FLOAT, 1, 1 }, t_int = { B_INT, 1, 1 }, t_bool = { B_BOOL, 1, 1 };

/* ---- errors, tokens ------------------------------------------------------------------ */
CZ_PRINTF(3, 4) CZ_NORETURN static void fail_at(sl_t *c, int line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->err->msg, sizeof(c->err->msg), fmt, ap);
    va_end(ap);
    c->err->line = line;
    longjmp(c->jump, 1);
}
/* The column too, unless a macro brought the token from another line. */
static void column(sl_t *c, const tok_t *t)
{
    if (t->kind == T_END || !t->s || t->s < c->src) return;
    int line = 1;
    const char *from = c->src;
    for (const char *p = c->src; p < t->s; p++) if (*p == '\n') { line++; from = p + 1; }
    if (line == t->line) c->err->col = (int)(t->s - from) + 1;
}
#define fail_on(c, t, ...) (column(c, t), fail_at(c, (t)->line, __VA_ARGS__))
#define fail(c, ...) fail_on(c, &(c)->tok[(c)->pos], __VA_ARGS__)

static bool same(const char *s, int n, const char *name) { return (int)strlen(name) == n && !memcmp(s, name, (size_t)n); }
static bool eq(const tok_t *t, const char *s) { return t->kind != T_END && same(t->s, t->len, s); }
#define PEEK (&c->tok[c->pos])
static void next(sl_t *c)
{
    /* The compiler shares core 0 with the sketch. Bound the work between
     * scheduling points even when parsing an unrolled loop. */
    if (!(c->steps & 63)) cz_yield();
    if (++c->steps > 4000000) fail(c, "too much to compile: fewer nested loops or calls");
    if (PEEK->kind != T_END) c->pos++;
}
static bool is(const sl_t *c, const char *s) { return eq(PEEK, s); }
static bool take(sl_t *c, const char *s) { if (!is(c, s)) return false; next(c); return true; }
static void want(sl_t *c, const char *s)
{
    if (!take(c, s)) fail(c, "'%s' expected before '%.*s'", s, PEEK->kind == T_END ? 3 : CZ_MIN(PEEK->len, 30), PEEK->kind == T_END ? "end" : PEEK->s);
}

/* Every way down passes here: sl_compile() has a stack of SL_STACK. */
static void deeper(sl_t *c)
{
#ifdef __SANITIZE_ADDRESS__
    enum { ROOM = SL_STACK * 6 };
#else
    enum { ROOM = SL_STACK - 24 * 1024 };
#endif
    const uintptr_t now = (uintptr_t)__builtin_frame_address(0);
    if (c->stack - now > ROOM) fail(c, "nested too deep");
}

static bool letter(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; }
static bool dig(char ch) { return ch >= '0' && ch <= '9'; }

static void push_tok(sl_t *c, tok_t **list, i32 *n, tok_t t)
{
    if (*n >= MAX_TOK - 1) fail_at(c, t.line, "the shader is too long");
    (*list)[(*n)++] = t;
}

static const char *scan(sl_t *c, const char *p, const char *end, int line, tok_t *t)
{
    static const char *const multi[] = { "<<=", ">>=", "++", "--", "<=", ">=", "==", "!=", "&&", "||", "^^", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>" };
    *t = (tok_t){ .kind = T_OP, .line = line, .len = 1, .s = p };
    const char *s = p;
    if (letter(*p)) {
        while (p < end && (letter(*p) || dig(*p))) p++;
        t->kind = T_ID;
    } else if (dig(*p) || (*p == '.' && p + 1 < end && dig(p[1]))) {
        char buf[40];
        int n = 0;
        bool real = false;
        const bool hex = *p == '0' && p + 1 < end && (p[1] | 32) == 'x';
        while (p < end && (dig(*p) || *p == '.' || letter(*p) || (!hex && (*p == '+' || *p == '-') && (p[-1] | 32) == 'e'))) {
            if (!hex) real |= *p == '.' || (*p | 32) == 'e' || (*p | 32) == 'f';
            if (n < 39) buf[n++] = *p;
            p++;
        }
        buf[n] = 0;
        char *stop;
        t->f = hex ? (float)strtoul(buf, &stop, 16) : strtof(buf, &stop);
        if (*stop && !((*stop | 32) == 'f' || (*stop | 32) == 'u') ) fail_at(c, line, "bad number '%s'", buf);
        t->kind = real ? T_NUM : T_INT;
        if (c->stage && !real && n > 0 && (buf[n-1] | 32) == 'u') {
            unsigned long u = strtoul(buf, &stop, hex ? 16 : 10);
            if (stop != buf + n - 1 || p - s != n || u > 0xfffffffful)
                fail_at(c, line, "invalid uint literal");
            t->kind = T_UINT;
            t->u = (u32)u;
            c->stage->integer_ops = true;
        } else if (!real && t->f > 16777216.f) fail_at(c, line, "%s: int is exact up to 16777216; for noise use fract(sin(dot(p, vec2(12.9, 78.2))) * 43758.5)", buf);
    } else {
        p++;
        for (u32 i = 0; i < CZ_ARRAY_SIZE(multi); i++) {
            const size_t n = strlen(multi[i]);
            if ((size_t)(end - s) >= n && !memcmp(s, multi[i], n)) { p = s + n; break; }
        }
    }
    if (p - s > 200) fail_at(c, line, "the name is too long");
    t->len = (u16)(p - s);
    return p;
}

static macro_t *macro(sl_t *c, const tok_t *t)
{
    for (int i = c->nm - 1; i >= 0; i--)
        if (c->m[i].name && c->m[i].name->len == t->len && !memcmp(c->m[i].name->s, t->s, t->len)) return &c->m[i];
    return NULL;
}

/* Tokens [t, end) into tok[], macros replaced.  arg: the values of a function
 * macro's parameters. */
static void expand(sl_t *c, const tok_t *t, const tok_t *end, int line, u32 depth)
{
    if (depth > 24) fail_at(c, t->line, "macros are nested too deep");
    for (; t < end; t++) {
        macro_t *m = t->kind == T_ID ? macro(c, t) : NULL;
        if (!m || m->busy || (m->func && (t + 1 >= end || !eq(t + 1, "(")))) {
            tok_t k = *t;
            if (line) k.line = line;
            push_tok(c, &c->tok, &c->ntok, k);
            continue;
        }
        const int at = line ? line : t->line;
        if (!m->func) {
            m->busy = true;
            expand(c, m->body, m->body + m->n, at, depth + 1);
            m->busy = false;
            continue;
        }
        const tok_t *a[MAX_PARAM], *e[MAX_PARAM], *q = t + 2;
        int n = 0, deep = 0;
        a[0] = q;
        for (;; q++) {
            if (q >= end) fail_at(c, at, "')' of the macro %.*s is missing", t->len, t->s);
            if (!deep && (eq(q, ",") || eq(q, ")"))) {
                if (n >= MAX_PARAM) fail_at(c, at, "too many macro arguments");
                e[n++] = q;
                if (eq(q, ")")) break;
                if (n < MAX_PARAM) a[n] = q + 1;
            } else if (eq(q, "(")) deep++;
            else if (eq(q, ")")) deep--;
        }
        if (n != m->np && !(n == 1 && !m->np && a[0] == e[0])) fail_at(c, at, "the macro %.*s takes %d arguments", t->len, t->s, m->np);
        t = q;
        /* put the arguments in, then look for macros again */
        const i32 keep = c->nraw;               /* the end of raw[] serves as a stack */
        for (int i = 0; i < m->n; i++) {
            const tok_t *b = &m->body[i], *from = b, *to = b + 1;
            for (int j = 0; j < m->np; j++)
                if (b->kind == T_ID && m->p[j]->len == b->len && !memcmp(m->p[j]->s, b->s, b->len)) { from = a[j]; to = e[j]; break; }
            for (; from < to; from++) push_tok(c, &c->raw, &c->nraw, *from);
        }
        m->busy = true;
        expand(c, c->raw + keep, c->raw + c->nraw, at, depth + 1);
        m->busy = false;
        c->nraw = keep;
    }
}

/* The expression of an #if: numbers, names, defined(), operators. */
typedef struct { const tok_t *t, *end; int line, depth; } cond_t;
static long cond(sl_t *c, cond_t *q, int least)
{
    static const struct { const char *s; int p; } ops[] = { { "||", 1 }, { "&&", 2 }, { "==", 3 }, { "!=", 3 }, { "<", 4 }, { ">", 4 }, { "<=", 4 }, { ">=", 4 }, { "+", 5 }, { "-", 5 }, { "*", 6 } };
    if (++q->depth > 200) fail_at(c, q->line, "#if is too long");
    if (q->t >= q->end) fail_at(c, q->line, "#if needs a value");
    const tok_t *t = q->t++;
    long v = 0;
    if (eq(t, "!")) v = !cond(c, q, 9);
    else if (eq(t, "-")) v = -cond(c, q, 9);
    else if (eq(t, "(")) {
        v = cond(c, q, 1);
        if (q->t >= q->end || !eq(q->t++, ")")) fail_at(c, q->line, "#if: ')' expected");
    } else if (eq(t, "defined")) {
        const bool paren = q->t < q->end && eq(q->t, "(");
        q->t += paren;
        v = q->t < q->end && macro(c, q->t);
        q->t += 1 + paren;
    } else if (t->kind == T_UINT) v = (long)t->u;
    else if (t->kind == T_INT || t->kind == T_NUM) v = (long)t->f;
    else if (t->kind == T_ID) {
        macro_t *m = macro(c, t);
        if (m && !m->func && !m->busy && m->n) {
            cond_t in = { m->body, m->body + m->n, q->line, q->depth };
            m->busy = true;
            v = cond(c, &in, 1);
            m->busy = false;
        }
    } else fail_at(c, q->line, "#if: a number expected before '%.*s'", t->len, t->s);
    while (q->t < q->end) {
        int p = 0;
        t = q->t;
        for (u32 i = 0; i < CZ_ARRAY_SIZE(ops); i++) if (eq(t, ops[i].s)) p = ops[i].p;
        if (!p || p < least) break;
        q->t++;
        const long w = cond(c, q, p + 1);
        v = p == 1 ? v || w : p == 2 ? v && w : eq(t, "==") ? v == w : eq(t, "!=") ? v != w : eq(t, "<") ? v < w : eq(t, ">") ? v > w :
            eq(t, "<=") ? v <= w : eq(t, ">=") ? v >= w : eq(t, "+") ? (long)((unsigned long)v + (unsigned long)w) : eq(t, "-") ? (long)((unsigned long)v - (unsigned long)w) :
            (long)((unsigned long)v * (unsigned long)w);
    }
    return v;
}
static bool chosen(sl_t *c, const tok_t *t, const tok_t *end, int line)
{
    cond_t q = { t, end, line, 0 };
    const bool on = cond(c, &q, 1);
    if (q.t < end) fail_at(c, line, "#if: '%.*s' is not understood", q.t->len, q.t->s);
    return on;
}

/* Comments, lines, preprocessor. */
static void tokenize(sl_t *c, const char *p, const char *end)
{
    int line = 1, depth = 0, off = 0;           /* off: the #if that excludes  */
    u8 done[32] = { 0 };                        /* a part of that #if was taken */
    bool fresh = true;                          /* only blanks so far          */
    i32 from = 0;                               /* raw tokens not yet expanded */
#define FLUSH do { expand(c, c->raw + from, c->raw + c->nraw, 0, 0); from = c->nraw; } while (0)
    while (p < end) {
        if (*p == '\n') { line++; p++; fresh = true; continue; }
        if (!c->stage && line > 60000) fail_at(c, line, "the shader is too long");
        if (*p == ' ' || *p == '\t' || *p == '\r') { p++; continue; }
        if (*p == '\\' && p + 1 < end && (p[1] == '\n' || p[1] == '\r')) { p += p[1] == '\r' && p + 2 < end ? 3 : 2; line++; continue; }
        if (*p == '/' && p + 1 < end && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
        if (*p == '/' && p + 1 < end && p[1] == '*') {
            for (p += 2; p + 1 < end && !(*p == '*' && p[1] == '/'); p++) line += *p == '\n';
            p = p + 1 < end ? p + 2 : end;
            continue;
        }
        tok_t t;
        if (*p != '#' || !fresh) {
            fresh = false;
            p = scan(c, p, end, line, &t);
            if (!off) push_tok(c, &c->raw, &c->nraw, t);
            continue;
        }
        /* a directive: its tokens stay in raw[], for macros point there */
        if (!off) FLUSH;
        const i32 first = c->nraw;
        const int at = line;
        const char *paren = NULL;
        for (p++; p < end && *p != '\n';) {
            if (*p == '\\' && p + 1 < end && (p[1] == '\n' || p[1] == '\r')) { p += p[1] == '\r' && p + 2 < end ? 3 : 2; line++; continue; }
            if (*p == ' ' || *p == '\t' || *p == '\r') { p++; continue; }
            if (*p == '/' && p + 1 < end && p[1] == '/') { while (p < end && *p != '\n') p++; break; }
            if (*p == '/' && p + 1 < end && p[1] == '*') {
                for (p += 2; p + 1 < end && !(*p == '*' && p[1] == '/'); p++) line += *p == '\n';
                p = p + 1 < end ? p + 2 : end;
                continue;
            }
            if (c->nraw == first + 2 && *p == '(' && p == c->raw[first + 1].s + c->raw[first + 1].len) paren = p;
            p = scan(c, p, end, at, &t);
            push_tok(c, &c->raw, &c->nraw, t);
        }
        const tok_t *d = &c->raw[first];
        const int n = c->nraw - first;
        from = c->nraw;
        if (!n) continue;
        if (eq(d, "ifdef") || eq(d, "ifndef") || eq(d, "if")) {
            depth++;
            if (off) continue;
            if (depth >= 32) fail_at(c, at, "#if is nested too deep");
            const bool on = eq(d, "if") ? chosen(c, d + 1, d + n, at) : (n > 1 && macro(c, &d[1])) == eq(d, "ifdef");
            done[depth] = on;
            if (!on) off = depth;
        } else if (eq(d, "else") || eq(d, "elif")) {
            if (!depth) fail_at(c, at, "#%.*s without #if", d->len, d->s);
            if (off && off != depth) continue;
            const bool on = !done[depth] && (eq(d, "else") || chosen(c, d + 1, d + n, at));
            off = on ? 0 : depth;
            done[depth] |= on;
        } else if (eq(d, "endif")) {
            if (!depth) fail_at(c, at, "#endif without #if");
            if (off == depth) off = 0;
            depth--;
        } else if (off) continue;
        else if (eq(d, "define")) {
            if (n < 2 || d[1].kind != T_ID) fail_at(c, at, "#define needs a name");
            if (c->nm == MAX_MACRO) fail_at(c, at, "too many macros");
            macro_t *m = &c->m[c->nm++];
            *m = (macro_t){ .name = &d[1], .func = paren != NULL };
            int i = 2;
            if (paren) {
                for (i = 3; i < n && !eq(&d[i], ")"); i++) {
                    if (eq(&d[i], ",")) continue;
                    if (m->np == MAX_PARAM) fail_at(c, at, "too many macro parameters");
                    m->p[m->np++] = &d[i];
                }
                i++;
            }
            m->body = d + i;
            m->n = CZ_MAX(n - i, 0);
        } else if (eq(d, "undef")) {
            macro_t *m = n > 1 ? macro(c, &d[1]) : NULL;
            if (m) m->name = NULL;
        } else if (!eq(d, "version") && !eq(d, "extension") && !eq(d, "pragma") && !eq(d, "line"))
            fail_at(c, at, "#%.*s is not available", d->len, d->s);
    }
    if (depth) fail_at(c, line, "#endif is missing");
    FLUSH;
#undef FLUSH
    c->tok[c->ntok] = (tok_t){ .kind = T_END, .line = line, .s = "end" };
}

/* ---- values --------------------------------------------------------------------------- */
static i32 kbits(sl_t *c, u32 u)
{
    for (i32 i = 0; i < c->nk; i++) if (c->k[i] == u) return ~i;
    if (c->nk == MAX_K) fail(c, "too many constants");
    c->k[c->nk] = u;
    return ~c->nk++;
}
static i32 K(sl_t *c, float f) { const tgl_cell_t v = { .f = f }; return kbits(c, v.u == 0x80000000u ? 0 : v.u); }
static u32 bits(const sl_t *c, i32 r) { return c->k[~r]; }
static float num(const sl_t *c, i32 r) { const tgl_cell_t v = { .u = bits(c, r) }; return v.f; }
static bool isf(const sl_t *c, i32 r, float f) { return r < 0 && num(c, r) == f; }

static sl_ins_t *add(sl_t *c, u32 op, u32 cc, i32 d, i32 x, i32 y, i32 z)
{
    if (c->n == MAX_INS) fail(c, "the shader is too long: fewer loop rounds or calls");
    c->ins[c->n] = (sl_ins_t){ (u8)op, (u8)cc, 0, d, x, y, z };
    return &c->ins[c->n++];
}
static i32 value(sl_t *c, u32 op, u32 cc, i32 x, i32 y, i32 z)
{
    for (i32 i = c->n - 1, stop = CZ_MAX(0, c->n - 300); i >= stop; i--) {
        const sl_ins_t *s = &c->ins[i];
        if (s->op == op && !s->closed && s->a == x && s->b == y && s->c == z && s->cc == cc) return s->d;
    }
    return add(c, op, cc, c->nv++, x, y, z)->d;
}

static i32 emit_binary(sl_t *c, u32 op, i32 x, i32 y)
{
    if (x < 0 && y < 0) return kbits(c, sl_alu(op, bits(c, x), bits(c, y)));
    const bool swaps = op != SL_FSUB && op != SL_IADD && op < SL_UTOF;
    if (swaps && (x < 0 || (y >= 0 && y < x))) { const i32 t = x; x = y; y = t; }
    switch (op) {
    case SL_FADD: if (isf(c, y, 0)) return x; break;
    case SL_FSUB: if (isf(c, y, 0)) return x; if (x == y) return K(c, 0); break;
    case SL_FMUL: if (isf(c, y, 1)) return x; if (isf(c, y, 0)) return y; break;
    case SL_FMIN: case SL_FMAX: if (x == y) return x; break;
    case SL_AND: if (x == y) return x; if (y < 0) { if (!bits(c, y)) return y; if (bits(c, y) == ~0u) return x; } break;
    case SL_OR:  if (x == y) return x; if (y < 0) { if (!bits(c, y)) return x; if (bits(c, y) == ~0u) return y; } break;
    default: break;
    }
    return value(c, op, 0, x, y, 0);
}
static i32 op1(sl_t *c, u32 op, i32 x) { return x < 0 ? kbits(c, sl_alu(op, bits(c, x), 0)) : value(c, op, 0, x, 0, 0); }
/* Nested operands can both append instructions and intern constants. C call
 * arguments have no fixed evaluation order. Sequence the right subtree
 * first (the order used by the original x86 GCC pack builder), without
 * changing operand positions or reassociating floating-point operations. */
#define op2(ctx, op, lhs, rhs) __extension__ ({ \
    const i32 ir_rhs = (rhs); \
    const i32 ir_lhs = (lhs); \
    emit_binary((ctx), (op), ir_lhs, ir_rhs); \
})
#define ADD(x, y) op2(c, SL_FADD, x, y)
#define SUB(x, y) op2(c, SL_FSUB, x, y)
#define MUL(x, y) op2(c, SL_FMUL, x, y)
#define FMIN(x, y) op2(c, SL_FMIN, x, y)
#define FMAX(x, y) op2(c, SL_FMAX, x, y)
static i32 abs1(sl_t *c, i32 x) { return emit_binary(c, SL_MAXABS, x, x); }
#define ABS(x) abs1(c, (x))
#define KF(f) K(c, (float)(f))
#define NEG(x) SUB(KF(0), x)

static i32 emit_select(sl_t *c, u32 cc, i32 x, i32 y, i32 z)
{
    if (y == z) return y;
    if (x < 0) return sl_cond(cc, bits(c, x)) ? y : z;
    return value(c, SL_SEL, cc, x, y, z);
}

#define sel(ctx, cc, condition, yes, no) __extension__ ({ \
    const i32 ir_no = (no); \
    const i32 ir_yes = (yes); \
    const i32 ir_test = (condition); \
    emit_select((ctx), (cc), ir_test, ir_yes, ir_no); \
})

/* Masks: cc(x), or a value that is -1 or 0 (cc = ZC). */
typedef struct { i32 x; u8 cc; } mask_t;
static i32 whole(sl_t *c, mask_t m)
{
    if (m.x < 0) return kbits(c, sl_cond(m.cc, bits(c, m.x)) ? ~0u : 0);
    if (m.cc == SL_ZC) for (i32 i = c->n - 1; i >= 0; i--) {     /* already one? */
        const sl_ins_t *s = &c->ins[i];
        if (s->d != m.x || s->op == SL_ENDLOOP || s->op == SL_SKIP) continue;
        if (s->op == SL_AND || s->op == SL_OR || s->op == SL_XOR || s->op == SL_MOV) return m.x;    /* only masks go there */
        if (s->op == SL_SEL && s->b < 0 && s->c < 0 && bits(c, s->b) == ~0u && !bits(c, s->c)) return m.x;
        break;
    }
    return sel(c, m.cc, m.x, kbits(c, ~0u), kbits(c, 0));
}
static mask_t mnot(mask_t m) { return (mask_t){ m.x, m.cc ^ 1 }; }
static mask_t mand(sl_t *c, mask_t a, mask_t b)
{
    if (a.x < 0) return sl_cond(a.cc, bits(c, a.x)) ? b : (mask_t){ kbits(c, 0), SL_ZC };
    if (b.x < 0) return mand(c, b, a);
    if (a.cc == b.cc && a.cc == SL_NS) return (mask_t){ FMAX(a.x, b.x), SL_NS };
    if (a.cc == b.cc && a.cc == SL_NC) return (mask_t){ FMIN(a.x, b.x), SL_NC };
    return (mask_t){ op2(c, SL_AND, whole(c, a), whole(c, b)), SL_ZC };
}
static mask_t mor(sl_t *c, mask_t a, mask_t b)
{
    if (a.x < 0) return sl_cond(a.cc, bits(c, a.x)) ? (mask_t){ kbits(c, ~0u), SL_ZC } : b;
    if (b.x < 0) return mor(c, b, a);
    if (a.cc == b.cc && a.cc == SL_NS) return (mask_t){ FMIN(a.x, b.x), SL_NS };
    if (a.cc == b.cc && a.cc == SL_NC) return (mask_t){ FMAX(a.x, b.x), SL_NC };
    return (mask_t){ op2(c, SL_OR, whole(c, a), whole(c, b)), SL_ZC };
}
static mask_t less(sl_t *c, i32 a, i32 b) { return (mask_t){ SUB(a, b), SL_NS }; }
static mask_t equal(sl_t *c, i32 a, i32 b) { const i32 d = SUB(a, b); return (mask_t){ ABS(d), SL_ZS }; }

static i32 trunc1(sl_t *c, i32 x) { return op1(c, SL_ITOF, op1(c, SL_FTOI, x)); }
static i32 floor1(sl_t *c, i32 x)
{
    const i32 t = trunc1(c, x);
    return sel(c, SL_NS, SUB(x, t), SUB(t, KF(1)), t);
}
static i32 fract1(sl_t *c, i32 x)
{
    const i32 d = SUB(x, trunc1(c, x));
    return sel(c, SL_NS, d, ADD(d, KF(1)), d);
}
static i32 div1(sl_t *c, i32 x, i32 y) { return MUL(x, op1(c, SL_RCP, y)); }
static i32 idiv1(sl_t *c, i32 x, i32 y)     /* the reciprocal has only 13 bits */
{
    const i32 a = ABS(x), b = ABS(y), one = op1(c, SL_RCP, b);
    i32 q = trunc1(c, MUL(a, one));
    if (one >= 0) q = ADD(q, trunc1(c, MUL(SUB(a, MUL(q, b)), one)));
    const i32 r = SUB(a, MUL(q, b));
    q = sel(c, SL_NC, SUB(r, b), ADD(q, KF(1)), sel(c, SL_NS, r, SUB(q, KF(1)), q));
    return sel(c, SL_NS, x, sel(c, SL_NS, y, q, NEG(q)), sel(c, SL_NS, y, NEG(q), q));
}
#define TINY 1e-20f
static i32 sqrt1(sl_t *c, i32 x) { const i32 y = FMAX(x, KF(TINY)); return MUL(y, op1(c, SL_RSQ, y)); }
static i32 poly(sl_t *c, i32 x, const float *k, int n)     /* k0 + k1 x + ...  */
{
    i32 r = KF(k[n - 1]);
    while (--n > 0) r = ADD(MUL(r, x), KF(k[n - 1]));
    return r;
}
static i32 sin1(sl_t *c, i32 x, float turn)     /* within 0.0003               */
{
    static const float k[] = { 6.2786355f, -41.093727f, 77.930298f, -56.086232f };
    const i32 t = ADD(MUL(x, KF(0.15915494f)), KF(turn)), f = SUB(t, floor1(c, ADD(t, KF(.5f))));
    return MUL(f, poly(c, MUL(f, f), k, 4));
}
static i32 atan2_1(sl_t *c, i32 y, i32 x)       /* within 0.0001               */
{
    static const float k[] = { 0.99921379f, -0.32117461f, 0.14626352f, -0.038985858f };
    const i32 ax = ABS(x), ay = ABS(y), hi = FMAX(FMAX(ax, ay), KF(TINY));
    const i32 q = MUL(FMIN(ax, ay), op1(c, SL_RCP, hi));
    i32 r = MUL(q, poly(c, MUL(q, q), k, 4));
    r = sel(c, SL_NS, SUB(ax, ay), SUB(KF(1.57079633f), r), r);
    r = sel(c, SL_NS, x, SUB(KF(3.14159265f), r), r);
    return sel(c, SL_NS, y, NEG(r), r);
}
static i32 acos1(sl_t *c, i32 x)
{
    static const float k[] = { 1.5707288f, -0.2121144f, 0.0742610f, -0.0187293f };
    const i32 a = FMIN(ABS(x), KF(1)), r = MUL(sqrt1(c, SUB(KF(1), a)), poly(c, a, k, 4));
    return sel(c, SL_NS, x, SUB(KF(3.14159265f), r), r);
}
static i32 log2_1(sl_t *c, i32 x) { return op1(c, SL_LOG2, FMAX(x, KF(TINY))); }

/* ---- types -------------------------------------------------------------------------------- */
static int comps(type_t t) { return t.base == B_STRUCT ? t.rows : t.cols * t.rows; }
static bool type_eq(type_t a, type_t b) { return a.base == b.base && a.cols == b.cols && a.rows == b.rows; }
static const char *tname(type_t t)
{
    static const char *const v[4][5] = { { "", "float", "vec2", "vec3", "vec4" }, { "", "int", "ivec2", "ivec3", "ivec4" }, { "", "uint", "uvec2", "uvec3", "uvec4" }, { "", "bool", "bvec2", "bvec3", "bvec4" } };
    static const char *const m[5] = { "", "", "mat2", "mat3", "mat4" };
    return t.base == B_VOID ? "void" : t.base == B_VOLUME ? "sampler3D" : t.base == B_ARRAY ? "sampler2DArray" : t.base == B_CUBE ? "samplerCube" : t.base == B_SAMPLER ? "sampler2D" : t.base == B_STRUCT ? "a struct" : t.cols > 1 ? m[t.cols] : v[t.base - B_FLOAT][t.rows];
}
static bool type_of(const sl_t *c, const tok_t *t, type_t *out)
{
    static const struct { const char *n; type_t t; } names[] = {
        { "void", { B_VOID, 0, 0 } }, { "float", { B_FLOAT, 1, 1 } }, { "int", { B_INT, 1, 1 } }, { "uint", { B_INT, 1, 1 } }, { "bool", { B_BOOL, 1, 1 } },
        { "vec2", { B_FLOAT, 1, 2 } }, { "vec3", { B_FLOAT, 1, 3 } }, { "vec4", { B_FLOAT, 1, 4 } },
        { "uvec2", { B_INT, 1, 2 } }, { "uvec3", { B_INT, 1, 3 } }, { "uvec4", { B_INT, 1, 4 } },
        { "ivec2", { B_INT, 1, 2 } }, { "ivec3", { B_INT, 1, 3 } }, { "ivec4", { B_INT, 1, 4 } },
        { "bvec2", { B_BOOL, 1, 2 } }, { "bvec3", { B_BOOL, 1, 3 } }, { "bvec4", { B_BOOL, 1, 4 } },
        { "mat2", { B_FLOAT, 2, 2 } }, { "mat3", { B_FLOAT, 3, 3 } }, { "mat4", { B_FLOAT, 4, 4 } },
        { "sampler2D", { B_SAMPLER, 1, 1 } },
    };
    if (t->kind != T_ID) return false;
    if (c->stage && (eq(t, "uint") || eq(t, "uvec2") || eq(t, "uvec3") || eq(t, "uvec4"))) {
        c->stage->integer_ops = true;
        *out = (type_t){B_UINT, 1, t->len == 4 ? 1 : (u8)(t->s[4] - '0')};
        return true;
    }
    if (c->stage && eq(t, "sampler3D")) { *out = (type_t){B_VOLUME,1,1}; return true; }
    if (c->stage && eq(t, "sampler2DArray")) { *out = (type_t){B_ARRAY,1,1}; return true; }
    if (c->stage && eq(t, "samplerCube")) { *out = (type_t){B_CUBE,1,1}; return true; }
    for (u32 i = 0; i < CZ_ARRAY_SIZE(names); i++) if (eq(t, names[i].n)) { *out = names[i].t; return true; }
    for (i32 i = 0; i < c->nst; i++) if (c->st[i].len == t->len && !memcmp(c->st[i].s, t->s, t->len)) {
        *out = (type_t){ B_STRUCT, (u8)i, c->st[i].n ? (u8)(c->st[i].f[c->st[i].n - 1].at + comps(c->st[i].f[c->st[i].n - 1].t)) : 0 };
        return true;
    }
    return false;
}
CZ_NORETURN static void no_sampler(sl_t *c) { fail(c, "a sampler2D is a uniform or a parameter of a function"); }
static val_t val(type_t t) { return (val_t){ .t = t, .cc = SL_ZC, .var = -1 }; }
static val_t scalar(i32 x) { val_t v = val(t_float); v.c[0] = x; return v; }
static val_t truth(mask_t m) { val_t v = val(t_bool); v.c[0] = m.x; v.cc = m.cc; return v; }
static mask_t mask_of(sl_t *c, const val_t *v)
{
    if (!type_eq(v->t, t_bool)) fail(c, "a condition must be bool, this is %s", tname(v->t));
    return (mask_t){ v->c[0], v->cc };
}
/* To type t, or an error: only int becomes float by itself. */
static val_t to(sl_t *c, val_t v, type_t t)
{
    if (type_eq(v.t, t)) return v;
    if (v.t.base == B_FLOAT && t.base == B_FLOAT && comps(v.t) == 1 && t.cols == 1) fail(c, "%s expected, not float: write %s(x)", tname(t), tname(t));
    if (v.t.base == B_INT && t.base == B_FLOAT && v.t.rows == t.rows && v.t.cols == t.cols) { v.t = t; return v; }
    fail(c, "%s expected, not %s", tname(t), tname(v.t));
}

/* ---- blocks and assignment ----------------------------------------------------------------- */
#define CUR (&c->lev[c->level])
static void enter(sl_t *c, const mask_t *m)
{
    if (c->level + 1 >= MAX_LEVEL) fail(c, "blocks are nested too deep");
    level_t l = *CUR;
    l.plain = !m;
    if (m) {
        const mask_t k = l.all ? *m : mand(c, (mask_t){ l.x, l.cc }, *m);
        l = (level_t){ k.x, k.cc, false, false };
        if (k.x < 0 && sl_cond(k.cc, bits(c, k.x))) l = (level_t){ .all = true, .plain = true };
    }
    c->lev[++c->level] = l;
    c->cut[c->level] = 0;
}
static void leave(sl_t *c) { c->level--; }

/* The pixels at work leave the blocks from level `from` on. */
static void cut(sl_t *c, i32 from)
{
    const level_t now = *CUR;
    const mask_t none = { kbits(c, 0), SL_ZC };
    for (i32 i = from; i <= c->level; i++) {
        level_t *l = &c->lev[i];
        mask_t m = none;
        if (i != c->level && !now.all) {
            const mask_t rest = mnot((mask_t){ now.x, now.cc });
            m = l->all ? rest : mand(c, (mask_t){ l->x, l->cc }, rest);
        }
        *l = (level_t){ m.x, m.cc, false, false };
        c->cut[i] = 1;
    }
}

static void put(sl_t *c, i32 slot, i32 level, i32 x)
{
    bool masked = false;
    for (i32 i = level + 1; i <= c->level; i++) masked |= !c->lev[i].plain;
    if (masked && !CUR->all) x = sel(c, CUR->cc, CUR->x, x, c->slot[slot]);
    c->slot[slot] = x;
    c->touched[slot] = 1;
}
static void assign(sl_t *c, const val_t *lv, val_t v)
{
    if (lv->var < 0) fail(c, "this cannot be assigned to");
    const var_t *q = &c->v[lv->var];
    if (q->ro) fail(c, "%.*s cannot be changed", q->len, q->s);
    v = to(c, v, lv->t);
    if (v.t.base == B_BOOL) { v.c[0] = whole(c, (mask_t){ v.c[0], v.cc }); }
    const int n = comps(v.t), size = comps(q->t);
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < i; k++) if (lv->at[k] == lv->at[i]) fail(c, "a component is assigned to twice");
        if (!lv->some) { put(c, q->slot + lv->base + lv->at[i], q->level, v.c[i]); continue; }
        for (i32 e = 0; e < q->elems; e++) {
            const i32 at = q->slot + e * size + lv->at[i];
            put(c, at, q->level, sel(c, SL_ZS, SUB(lv->pick, KF(e)), v.c[i], c->slot[at]));
        }
    }
}
static i32 declare_array(sl_t *c, const tok_t *name, type_t t, i32 elems, i32 level, bool ro)
{
    const i32 size = comps(t) * CZ_MAX(elems, 1);
    if (c->nvar == MAX_VAR || c->nslot + size > MAX_SLOT) fail(c, "too many variables");
    var_t *v = &c->v[c->nvar];
    *v = (var_t){ name ? name->s : "", name ? name->len : 0, ro, t, c->nslot, level, elems };
    for (i32 i = 0; i < size; i++) c->slot[c->nslot++] = kbits(c, 0);
    return c->nvar++;
}
static i32 declare(sl_t *c, const tok_t *name, type_t t, i32 level, bool ro) { return declare_array(c, name, t, 0, level, ro); }
/* Element e of an array. */
static val_t read_elem(const sl_t *c, i32 i, i32 e)
{
    const var_t *q = &c->v[i];
    val_t v = val(q->t);
    v.var = (i16)i;
    v.base = (i16)(e * comps(q->t));
    for (int k = 0; k < comps(q->t); k++) { v.c[k] = c->slot[q->slot + v.base + k]; v.at[k] = (u8)k; }
    return v;
}
static val_t read_var(const sl_t *c, i32 i)
{
    const var_t *q = &c->v[i];
    val_t v = val(q->t);
    v.var = (i16)i;
    for (int k = 0; k < comps(q->t); k++) { v.c[k] = c->slot[q->slot + k]; v.at[k] = (u8)k; }
    return v;
}
static void set_var(sl_t *c, i32 i, val_t v)        /* its first value: also for a const */
{
    const val_t lv = read_var(c, i);
    const bool ro = c->v[i].ro;
    c->v[i].ro = false;
    assign(c, &lv, v);
    c->v[i].ro = ro;
}
static i32 find_var(const sl_t *c, const tok_t *t)
{
    for (i32 i = c->nvar - 1; i >= 0; i--) {
        if (i < c->fbase && i >= c->nglobal) i = c->nglobal - 1;
        if (i < 0) break;
        if (c->v[i].len == t->len && !memcmp(c->v[i].s, t->s, t->len)) return i;
    }
    return -1;
}

/* What a region can change: kept before it, compared after it. */
typedef struct { i32 at, n, nv, nk, nslot, nvar, level; } mark_t;
static mark_t mark(sl_t *c)
{
    const mark_t m = { c->nsave, c->n, c->nv, c->nk, c->nslot, c->nvar, c->level };
    const i32 need = c->nslot + (c->level + 1) * 3;
    if (c->nsave + need > SAVE_WORDS) fail(c, "blocks are nested too deep");
    memcpy(c->save + c->nsave, c->slot, (size_t)c->nslot * 4);
    i32 *q = c->save + c->nsave + c->nslot;
    for (i32 i = 0; i <= c->level; i++, q += 3) { q[0] = c->lev[i].x; q[1] = c->lev[i].cc; q[2] = c->lev[i].all | c->lev[i].plain << 1; }
    c->nsave += need;
    return m;
}
static level_t old_level(const sl_t *c, const mark_t *m, i32 i)
{
    const i32 *q = c->save + m->at + m->nslot + i * 3;
    return (level_t){ q[0], (u8)q[1], q[2] & 1, q[2] >> 1 };
}
static void rewind_to(sl_t *c, const mark_t *m)      /* as if the region had not been */
{
    memcpy(c->slot, c->save + m->at, (size_t)m->nslot * 4);
    for (i32 i = 0; i <= m->level; i++) c->lev[i] = old_level(c, m, i);
    c->n = m->n; c->nv = m->nv; c->nk = m->nk; c->nslot = m->nslot; c->nvar = m->nvar; c->level = m->level;
}
static void close_from(sl_t *c, i32 from) { for (i32 i = from; i < c->n; i++) c->ins[i].closed = 1; }
static i32 level_mask(sl_t *c, level_t l) { return l.all ? kbits(c, ~0u) : whole(c, (mask_t){ l.x, l.cc }); }

/* phi = x at the end of the region from `start` on.  When nothing reads phi's
 * old value after the operation that makes x, that writes phi itself, and x is
 * phi in the rest of the region; the answer is then true. */
static bool settle(sl_t *c, i32 start, i32 phi, i32 x, i32 before)
{
    i32 at = -1, depth = 0;
    if (x == phi) return false;
    if (x >= 0) for (i32 i = c->n - 1; i >= start; i--) {
        const sl_ins_t *s = &c->ins[i];
        if (s->op == SL_ENDLOOP || s->op == SL_ENDSKIP) depth++;
        if (s->op == SL_LOOP || s->op == SL_SKIP) depth--;
        if (s->d == x && s->op >= SL_MOV && s->op <= SL_SEL) { if (s->op != SL_MOV && !depth && !s->closed) at = i; break; }    /* closed: it writes another phi already */
        if (s->a == phi || s->b == phi || s->c == phi || s->d == phi) break;
    }
    if (at < 0) { add(c, SL_MOV, 0, phi, x, 0, 0); return false; }
    sl_ins_t *s = &c->ins[at];
    s->d = phi;
    s->closed = 1;                          /* not to be found as a value      */
    if (s->op == SL_SEL && s->c == before) s->c = phi;
    for (i32 i = at + 1; i < c->n; i++) {
        sl_ins_t *q = &c->ins[i];
        if (q->op == SL_LOOP) continue;
        if (q->a == x) q->a = phi;
        if (q->op == SL_ENDLOOP) continue;
        if (q->b == x) q->b = phi;
        if (q->c == x) q->c = phi;
    }
    return true;
}
/* Operand fields that hold no value are 0, which is also value 0: that is an
 * input (SL_VARY), never a phi or something settle() renames. */

/* The operations from m on ran under the mask k: skip them when no pixel needs
 * them, if that is worth a branch. */
static void skippable(sl_t *c, const mark_t *m, mask_t k)
{
    if (k.x < 0 || sl_cost(c->ins + m->n, c->n - m->n) < SKIP_FROM) return;
    for (i32 i = m->n; i < c->n; i++) if (c->ins[i].op == SL_TEX || c->ins[i].op == SL_CUBE) return;       /* always read: the driver must know how often */
    enum { MOST = 96 };
    struct { i32 phi, old, *at; level_t *l; level_t was; } ch[MOST];
    int n = 0;
    for (i32 i = 0; i < m->nslot; i++) if (c->slot[i] != c->save[m->at + i]) {
        if (n == MOST) return;
        ch[n].l = NULL;
        ch[n].at = &c->slot[i];
        ch[n++].old = c->save[m->at + i];
    }
    for (i32 i = 0; i <= m->level; i++) {
        const level_t o = old_level(c, m, i);
        if (o.x == c->lev[i].x && o.cc == c->lev[i].cc && o.all == c->lev[i].all) continue;
        if (n == MOST) return;
        ch[n].l = &c->lev[i];
        ch[n].was = o;
        ch[n++].at = NULL;
    }
    for (int i = 0; i < n; i++) {
        ch[i].phi = c->nv++;
        const i32 x = ch[i].l ? level_mask(c, *ch[i].l) : *ch[i].at;
        if (settle(c, m->n, ch[i].phi, x, ch[i].l ? INT32_MIN : ch[i].old))
            for (int j = i + 1; j < n; j++) {
                if (ch[j].at && *ch[j].at == x) *ch[j].at = ch[i].phi;
                if (ch[j].l && !ch[j].l->all && ch[j].l->x == x) ch[j].l->x = ch[i].phi;
            }
    }
    add(c, SL_ENDSKIP, 0, -1, 0, 0, 0);
    close_from(c, m->n);
    const i32 mid = c->n;
    for (int i = 0; i < n; i++) add(c, SL_MOV, 0, ch[i].phi, ch[i].l ? level_mask(c, ch[i].was) : ch[i].old, 0, 0);
    add(c, SL_SKIP, k.cc, -1, k.x, 0, 0);
    /* what is now last goes first */
    const i32 tail = c->n - mid, body = mid - m->n;
    sl_ins_t *tmp = cz_malloc((size_t)tail * sizeof(*tmp));
    if (!tmp) fail(c, "out of memory");
    memcpy(tmp, c->ins + mid, (size_t)tail * sizeof(*tmp));
    memmove(c->ins + m->n + tail, c->ins + m->n, (size_t)body * sizeof(*tmp));
    memcpy(c->ins + m->n, tmp, (size_t)tail * sizeof(*tmp));
    cz_free(tmp);
    for (int i = 0; i < n; i++) {
        if (ch[i].l) *ch[i].l = (level_t){ ch[i].phi, SL_ZC, false, false };
        else *ch[i].at = ch[i].phi;
    }
}

/* ---- expressions ----------------------------------------------------------------------------- */
static val_t expr(sl_t *c);
static val_t element(sl_t *c, i32 var, const tok_t *name);
static val_t assignment(sl_t *c);
static val_t call(sl_t *c, i32 f, val_t *a);

static val_t arith(sl_t *c, char op, val_t a, val_t b)
{
    if (a.t.base >= B_BOOL || b.t.base >= B_BOOL || !a.t.base || !b.t.base) fail(c, "'%c' does not work on %s and %s", op, tname(a.t), tname(b.t));
    const int na = comps(a.t), nb = comps(b.t);
    if (a.t.base == B_UINT || b.t.base == B_UINT) {
        if (a.t.base != b.t.base || (na != nb && na != 1 && nb != 1))
            fail(c, "incompatible uint operands");
        u32 code = op == '+' ? SL_IADD : op == '-' ? SL_USUB : op == '*' ? SL_UMUL :
                   op == '/' ? SL_UDIV : SL_UMOD;
        val_t r = val(na > nb ? a.t : b.t);
        for (int i = 0; i < comps(r.t); ++i)
            r.c[i] = op2(c, code, a.c[na == 1 ? 0 : i], b.c[nb == 1 ? 0 : i]);
        return r;
    }
    if (op == '*' && (a.t.cols > 1 || b.t.cols > 1) && na > 1 && nb > 1) {
        /* a row vector is a matrix of one row */
        const bool row = a.t.cols == 1;
        const int ar = row ? 1 : a.t.rows, ac = row ? a.t.rows : a.t.cols, bc = b.t.cols, br = b.t.rows;
        if (ac != br) fail(c, "'*' does not work on %s and %s", tname(a.t), tname(b.t));
        val_t r = val(row ? (type_t){ B_FLOAT, 1, (u8)bc } : (type_t){ B_FLOAT, (u8)bc, (u8)ar });
        for (int j = 0; j < bc; j++) for (int i = 0; i < ar; i++) {
            i32 s = MUL(a.c[row ? 0 : i], b.c[j * br]);
            for (int k = 1; k < ac; k++) s = ADD(s, MUL(a.c[row ? k : k * ar + i], b.c[j * br + k]));
            r.c[row ? j : j * ar + i] = s;
        }
        return r;
    }
    type_t t = na >= nb ? a.t : b.t;
    if (na > 1 && nb > 1 && (a.t.cols != b.t.cols || a.t.rows != b.t.rows)) fail(c, "'%c' does not work on %s and %s", op, tname(a.t), tname(b.t));
    const bool whole_n = a.t.base == B_INT && b.t.base == B_INT;
    t.base = whole_n ? B_INT : B_FLOAT;
    val_t r = val(t);
    if (op == '%' && !whole_n) fail(c, "'%%' is for int: use mod()");
    for (int i = 0; i < comps(t); i++) {
        const i32 x = a.c[na > 1 ? i : 0], y = b.c[nb > 1 ? i : 0];
        r.c[i] = op == '+' ? ADD(x, y) : op == '-' ? SUB(x, y) : op == '*' ? MUL(x, y) : op == '%' ? SUB(x, MUL(idiv1(c, x, y), y)) :
                 whole_n ? idiv1(c, x, y) : div1(c, x, y);
    }
    return r;
}

/* Arguments of the same shape, a number for all components of the others. */
static type_t widest(sl_t *c, val_t *a, int n, const char *name)
{
    type_t t = t_float;
    for (int i = 0; i < n; i++) if (a[i].t.rows > t.rows) t.rows = a[i].t.rows;
    for (int i = 0; i < n; i++) {
        if (a[i].t.base != B_FLOAT && a[i].t.base != B_INT) fail(c, "%s() does not take %s", name, tname(a[i].t));
        if (a[i].t.cols != 1 || (a[i].t.rows != 1 && a[i].t.rows != t.rows)) fail(c, "%s(): the arguments have different sizes", name);
        if (a[i].t.rows == 1) for (int k = 1; k < t.rows; k++) a[i].c[k] = a[i].c[0];
    }
    return t;
}
static i32 dot1(sl_t *c, const i32 *a, const i32 *b, int n)
{
    i32 s = MUL(a[0], b[0]);
    for (int i = 1; i < n; i++) s = ADD(s, MUL(a[i], b[i]));
    return s;
}

enum { F_SIN, F_COS, F_TAN, F_ASIN, F_ACOS, F_ATAN, F_POW, F_EXP, F_LOG, F_EXP2, F_LOG2, F_SQRT, F_RSQ, F_ABS, F_SIGN, F_FLOOR, F_CEIL,
       F_TRUNC, F_ROUND, F_FRACT, F_MOD, F_MIN, F_MAX, F_CLAMP, F_MIX, F_STEP, F_SMOOTH, F_RADIANS, F_DEGREES, F_TANH, F_FMA, F_SINH, F_COSH,
       F_LENGTH, F_DISTANCE, F_DOT, F_CROSS, F_NORMALIZE, F_REFLECT, F_REFRACT, F_FACE,
       F_LT, F_LE, F_GT, F_GE, F_EQ, F_NE, F_ANY, F_ALL, F_NOT };
static const struct { const char *name; u8 lo, hi; } builtins[] = {
    [F_SIN] = { "sin", 1, 1 }, [F_COS] = { "cos", 1, 1 }, [F_TAN] = { "tan", 1, 1 }, [F_ASIN] = { "asin", 1, 1 }, [F_ACOS] = { "acos", 1, 1 },
    [F_ATAN] = { "atan", 1, 2 }, [F_POW] = { "pow", 2, 2 }, [F_EXP] = { "exp", 1, 1 }, [F_LOG] = { "log", 1, 1 }, [F_EXP2] = { "exp2", 1, 1 },
    [F_LOG2] = { "log2", 1, 1 }, [F_SQRT] = { "sqrt", 1, 1 }, [F_RSQ] = { "inversesqrt", 1, 1 }, [F_ABS] = { "abs", 1, 1 }, [F_SIGN] = { "sign", 1, 1 },
    [F_FLOOR] = { "floor", 1, 1 }, [F_CEIL] = { "ceil", 1, 1 }, [F_TRUNC] = { "trunc", 1, 1 }, [F_ROUND] = { "round", 1, 1 }, [F_FRACT] = { "fract", 1, 1 },
    [F_MOD] = { "mod", 2, 2 }, [F_MIN] = { "min", 2, 2 }, [F_MAX] = { "max", 2, 2 }, [F_CLAMP] = { "clamp", 3, 3 }, [F_MIX] = { "mix", 3, 3 },
    [F_STEP] = { "step", 2, 2 }, [F_SMOOTH] = { "smoothstep", 3, 3 }, [F_RADIANS] = { "radians", 1, 1 }, [F_DEGREES] = { "degrees", 1, 1 },
    [F_TANH] = { "tanh", 1, 1 }, [F_FMA] = { "fma", 3, 3 }, [F_SINH] = { "sinh", 1, 1 }, [F_COSH] = { "cosh", 1, 1 },
    [F_LT] = { "lessThan", 2, 2 }, [F_LE] = { "lessThanEqual", 2, 2 },
    [F_GT] = { "greaterThan", 2, 2 }, [F_GE] = { "greaterThanEqual", 2, 2 },
    [F_EQ] = { "equal", 2, 2 }, [F_NE] = { "notEqual", 2, 2 },
    [F_ANY] = { "any", 1, 1 }, [F_ALL] = { "all", 1, 1 }, [F_NOT] = { "not", 1, 1 },
    [F_LENGTH] = { "length", 1, 1 }, [F_DISTANCE] = { "distance", 2, 2 }, [F_DOT] = { "dot", 2, 2 }, [F_CROSS] = { "cross", 2, 2 },
    [F_NORMALIZE] = { "normalize", 1, 1 }, [F_REFLECT] = { "reflect", 2, 2 }, [F_REFRACT] = { "refract", 3, 3 }, [F_FACE] = { "faceforward", 3, 3 },
};

/* For completion.  T: float, vec2, vec3 or vec4. */
const tgl_api_t *tgl_glsl_api(int i)
{
    static const tgl_api_t list[] = {
        { "abs", "T abs(T x)" }, { "acos", "T acos(T x)" }, { "asin", "T asin(T x)" }, { "atan", "T atan(T y, T x)" },
        { "ceil", "T ceil(T x)" }, { "clamp", "T clamp(T x, T low, T high)" }, { "cos", "T cos(T x)" }, { "cosh", "T cosh(T x)" },
        { "cross", "vec3 cross(vec3 a, vec3 b)" }, { "degrees", "T degrees(T x)" }, { "discard", "discard" }, { "distance", "float distance(T a, T b)" },
        { "dot", "float dot(T a, T b)" }, { "exp", "T exp(T x)" }, { "exp2", "T exp2(T x)" }, { "faceforward", "T faceforward(T n, T i, T ref)" },
        { "floor", "T floor(T x)" }, { "fma", "T fma(T a, T b, T c)" }, { "fract", "T fract(T x)" }, { "gl_FragColor", "vec4 gl_FragColor" },
        { "gl_FragCoord", "vec4 gl_FragCoord" }, { "iChannel0", "sampler2D iChannel0" }, { "iFrame", "int iFrame" }, { "iMouse", "vec4 iMouse" }, { "iResolution", "vec3 iResolution" },
        { "iTime", "float iTime" }, { "iTimeDelta", "float iTimeDelta" }, { "inversesqrt", "T inversesqrt(T x)" }, { "length", "float length(T v)" },
        { "log", "T log(T x)" }, { "log2", "T log2(T x)" }, { "mainImage", "void mainImage(out vec4 color, in vec2 at)" },
        { "mat2", "mat2 mat2(vec2 column0, vec2 column1)" }, { "mat3", "mat3 mat3(vec3 column0, vec3 column1, vec3 column2)" },
        { "max", "T max(T a, T b)" }, { "min", "T min(T a, T b)" }, { "mix", "T mix(T a, T b, T part)" }, { "mod", "T mod(T x, T y)" },
        { "normalize", "T normalize(T v)" }, { "pow", "T pow(T x, T y)" }, { "radians", "T radians(T x)" }, { "reflect", "T reflect(T in, T normal)" },
        { "refract", "T refract(T in, T normal, float eta)" }, { "round", "T round(T x)" }, { "sign", "T sign(T x)" }, { "sin", "T sin(T x)" },
        { "sinh", "T sinh(T x)" }, { "smoothstep", "T smoothstep(T from, T to, T x)" }, { "sqrt", "T sqrt(T x)" }, { "step", "T step(T edge, T x)" },
        { "sampler2D", "uniform sampler2D name;" }, { "tan", "T tan(T x)" }, { "tanh", "T tanh(T x)" },
        { "texelFetch", "vec4 texelFetch(sampler2D s, ivec2 pixel, 0)" }, { "texture", "vec4 texture(sampler2D s, vec2 at)" }, { "textureSize", "ivec2 textureSize(sampler2D s, 0)" }, { "transpose", "mat transpose(mat m)" }, { "trunc", "T trunc(T x)" },
        { "uniform", "uniform float name;" }, { "vec2", "vec2 vec2(float x, float y)" }, { "vec3", "vec3 vec3(float x, float y, float z)" },
        { "vec4", "vec4 vec4(vec3 xyz, float w)" },
    };
    return i >= 0 && (u32)i < CZ_ARRAY_SIZE(list) ? &list[i] : NULL;
}

static i32 each(sl_t *c, u32 f, i32 x, i32 y, i32 z)
{
    switch (f) {
    case F_SIN: return sin1(c, x, 0);
    case F_COS: return sin1(c, x, .25f);
    case F_TAN: {
        const i32 cosine = sin1(c, x, .25f);
        return div1(c, sin1(c, x, 0), cosine);
    }
    case F_ASIN: return SUB(KF(1.57079633f), acos1(c, x));
    case F_ACOS: return acos1(c, x);
    case F_ATAN: return atan2_1(c, x, y);
    case F_POW: return op1(c, SL_EXP2, MUL(log2_1(c, x), y));
    case F_EXP: return op1(c, SL_EXP2, MUL(x, KF(1.44269504f)));
    case F_LOG: return MUL(log2_1(c, x), KF(0.69314718f));
    case F_EXP2: return op1(c, SL_EXP2, x);
    case F_LOG2: return log2_1(c, x);
    case F_SQRT: return sqrt1(c, x);
    case F_RSQ: return op1(c, SL_RSQ, FMAX(x, KF(TINY)));
    case F_ABS: return ABS(x);
    case F_SIGN: { const mask_t zero = equal(c, x, KF(0)); return sel(c, zero.cc, zero.x, KF(0), sel(c, SL_NS, x, KF(-1), KF(1))); }
    case F_FLOOR: return floor1(c, x);
    case F_CEIL: return NEG(floor1(c, NEG(x)));
    case F_TRUNC: return trunc1(c, x);
    case F_ROUND: return floor1(c, ADD(x, KF(.5f)));
    case F_FRACT: return fract1(c, x);
    case F_MOD: return SUB(x, MUL(y, floor1(c, div1(c, x, y))));
    case F_MIN: return FMIN(x, y);
    case F_MAX: return FMAX(x, y);
    case F_CLAMP: return FMIN(FMAX(x, y), z);
    case F_MIX: return ADD(x, MUL(SUB(y, x), z));
    case F_STEP: return sel(c, SL_NS, SUB(y, x), KF(0), KF(1));
    case F_SMOOTH: {
        const i32 one = KF(1), zero = KF(0);
        const i32 width = SUB(y, x);
        const i32 t = FMIN(FMAX(div1(c, SUB(z, x), width), zero), one);
        return MUL(MUL(t, t), SUB(KF(3), MUL(t, KF(2))));
    }
    case F_RADIANS: return MUL(x, KF(0.01745329252f));
    case F_DEGREES: return MUL(x, KF(57.295779513f));
    case F_TANH: {              /* 1 - 2 / (e^2x + 1), no further than +-12    */
        const i32 e = op1(c, SL_EXP2, MUL(FMIN(FMAX(x, KF(-12)), KF(12)), KF(2.88539008f)));
        return SUB(KF(1), MUL(KF(2), op1(c, SL_RCP, ADD(e, KF(1)))));
    }
    case F_SINH: case F_COSH: {
        const i32 e = MUL(x, KF(1.44269504f)), up = op1(c, SL_EXP2, e), down = op1(c, SL_EXP2, NEG(e));
        return MUL(KF(.5f), f == F_SINH ? SUB(up, down) : ADD(up, down));
    }
    default: return ADD(MUL(x, y), z);
    }
}

static val_t builtin(sl_t *c, u32 f, val_t *a, int n)
{
    const char *name = builtins[f].name;
    /* Scalar bools may be lazy flag tests. A bvec holds one canonical
     * full-word mask per component, including across swizzles and calls. */
    if (f >= F_LT) {
        type_t t = a[0].t;
        if (t.cols != 1 || t.rows < 2 || t.base > B_BOOL ||
            (f >= F_ANY ? t.base != B_BOOL : !type_eq(t, a[1].t) || (t.base == B_BOOL && f < F_EQ)))
            fail(c, "incompatible vector arguments to %s", name);
        val_t r = val((type_t){B_BOOL, 1, t.rows});
        if (f == F_ANY || f == F_ALL) {
            i32 m = a[0].c[0];
            for (int i = 1; i < t.rows; ++i)
                m = op2(c, f == F_ANY ? SL_OR : SL_AND, m, a[0].c[i]);
            return truth((mask_t){m, SL_ZC});
        }
        for (int i = 0; i < t.rows; ++i) {
            i32 x = a[0].c[i];
            if (f == F_NOT) { r.c[i] = op2(c, SL_XOR, x, kbits(c, ~0u)); continue; }
            i32 y = a[1].c[i];
            mask_t m;
            if (f == F_EQ || f == F_NE) {
                m = t.base == B_UINT || t.base == B_BOOL ?
                    (mask_t){op2(c, SL_XOR, x, y), SL_ZS} : equal(c, x, y);
                if (f == F_NE) m = mnot(m);
            } else {
                if (f == F_GT || f == F_LE) { i32 z = x; x = y; y = z; }
                m = t.base == B_UINT ? (mask_t){op2(c, SL_ULT, x, y), SL_ZC} : less(c, x, y);
                if (f == F_GE || f == F_LE) m = mnot(m);
            }
            r.c[i] = whole(c, m);
        }
        return r;
    }
    if (f == F_MIX && a[2].t.base == B_BOOL) {
        type_t t = a[0].t;
        if (!type_eq(t, a[1].t) || t.cols != 1 || t.base > B_BOOL || t.rows != a[2].t.rows)
            fail(c, "incompatible boolean mix arguments");
        val_t r = val(t);
        for (int i = 0; i < t.rows; ++i) {
            i32 x = a[0].c[i], y = a[1].c[i];
            if (type_eq(t, t_bool)) { x = whole(c, mask_of(c, a)); y = whole(c, mask_of(c, a+1)); }
            r.c[i] = sel(c, a[2].cc, a[2].c[i], y, x);
        }
        return r;
    }
    if (a[0].t.base == B_UINT && (f == F_MIN || f == F_MAX || f == F_CLAMP)) {
        val_t result = val(a[0].t);
        for (int j = 1; j < n; ++j)
            if (a[j].t.base != B_UINT || (a[j].t.rows != 1 && a[j].t.rows != result.t.rows))
                fail(c, "incompatible uint arguments");
        for (int j = 0; j < result.t.rows; ++j) {
            i32 x = op2(c, f == F_MIN ? SL_UMIN : SL_UMAX, a[0].c[j], a[1].c[a[1].t.rows == 1 ? 0 : j]);
            if (f == F_CLAMP) x = op2(c, SL_UMIN, x, a[2].c[a[2].t.rows == 1 ? 0 : j]);
            result.c[j] = x;
        }
        return result;
    }
    if (f == F_CROSS && (a[0].t.rows != 3 || a[1].t.rows != 3)) fail(c, "cross() takes two vec3");
    if (f == F_REFRACT) { if (a[2].t.rows != 1) fail(c, "refract(): the last argument is a float"); }
    type_t t = widest(c, a, f == F_REFRACT ? 2 : n, name);
    if (f < F_LENGTH) {
        bool ints = f == F_MIN || f == F_MAX || f == F_CLAMP || f == F_ABS || f == F_SIGN;
        for (int i = 0; i < n; i++) ints &= a[i].t.base == B_INT;
        if (ints) t.base = B_INT;
        if (f == F_ATAN && n == 1) for (int i = 0; i < t.rows; i++) a[1].c[i] = KF(1);
        val_t r = val(t);
        for (int i = 0; i < t.rows; i++) r.c[i] = each(c, f, a[0].c[i], n > 1 || f == F_ATAN ? a[1].c[i] : 0, n > 2 ? a[2].c[i] : 0);
        return r;
    }
    const int k = t.rows;
    val_t r = val(t);
    switch (f) {
    case F_DISTANCE: for (int i = 0; i < k; i++) a[0].c[i] = SUB(a[0].c[i], a[1].c[i]); /* fall through */
    case F_LENGTH: return scalar(k == 1 ? ABS(a[0].c[0]) : sqrt1(c, dot1(c, a[0].c, a[0].c, k)));
    case F_DOT: return scalar(dot1(c, a[0].c, a[1].c, k));
    case F_CROSS:
        for (int i = 0; i < 3; i++) { const int j = (i + 1) % 3, l = (i + 2) % 3; r.c[i] = SUB(MUL(a[0].c[j], a[1].c[l]), MUL(a[1].c[j], a[0].c[l])); }
        return r;
    case F_NORMALIZE: {
        const i32 q = op1(c, SL_RSQ, FMAX(dot1(c, a[0].c, a[0].c, k), KF(TINY)));
        for (int i = 0; i < k; i++) r.c[i] = MUL(a[0].c[i], q);
        return r;
    }
    case F_REFLECT: {
        const i32 d = MUL(KF(2), dot1(c, a[1].c, a[0].c, k));
        for (int i = 0; i < k; i++) r.c[i] = SUB(a[0].c[i], MUL(d, a[1].c[i]));
        return r;
    }
    case F_REFRACT: {
        const i32 e = a[2].c[0], d = dot1(c, a[1].c, a[0].c, k), q = SUB(KF(1), MUL(MUL(e, e), SUB(KF(1), MUL(d, d))));
        const i32 g = ADD(MUL(e, d), sqrt1(c, q));
        for (int i = 0; i < k; i++) r.c[i] = sel(c, SL_NS, q, KF(0), SUB(MUL(e, a[0].c[i]), MUL(g, a[1].c[i])));
        return r;
    }
    default: {                                  /* faceforward(N, I, Nref)     */
        const i32 d = dot1(c, a[2].c, a[1].c, k);
        for (int i = 0; i < k; i++) r.c[i] = sel(c, SL_NS, d, a[0].c[i], NEG(a[0].c[i]));
        return r;
    }
    }
}

static i32 component(sl_t *c, const val_t *a, type_t want_t, int i)      /* one number for a constructor */
{
    i32 x = a->c[i];
    if (want_t.base == B_BOOL) {
        mask_t m = a->t.base == B_BOOL ? (mask_t){x, a->cc} :
                   a->t.base == B_UINT ? (mask_t){op2(c, SL_ULT, kbits(c, 0), x), SL_ZC} :
                   mnot(equal(c, x, KF(0)));
        return whole(c, m);
    }
    if (want_t.base == B_UINT) {
        if (a->t.base == B_BOOL) return sel(c, a->cc, x, kbits(c, 1), kbits(c, 0));
        return a->t.base == B_UINT ? x : op1(c, SL_FTOI, x);
    }
    if (a->t.base == B_UINT) return op1(c, want_t.base == B_INT ? SL_ITOF : SL_UTOF, x);
    if (a->t.base == B_BOOL) return sel(c, a->cc, x, KF(1), KF(0));
    if (want_t.base == B_INT && a->t.base == B_FLOAT) x = trunc1(c, x);
    return x;
}
static val_t construct(sl_t *c, type_t t, val_t *a, int n)
{
    val_t r = val(t);
    if (t.base == B_VOID) fail(c, "void is not a value");
    if (t.base >= B_SAMPLER) no_sampler(c);
    for (int j = 0; j < n; j++) if (a[j].t.base >= B_SAMPLER) no_sampler(c);
    if (t.base == B_STRUCT) {
        const struct_t *q = &c->st[t.cols];
        if (n != q->n) fail(c, "%.*s() takes %d values", q->len, q->s, q->n);
        for (int j = 0; j < n; j++) {
            const val_t v = to(c, a[j], q->f[j].t);
            for (int i = 0; i < comps(v.t); i++) r.c[q->f[j].at + i] = v.t.base == B_BOOL ? whole(c, (mask_t){ v.c[i], v.cc }) : v.c[i];
        }
        return r;
    }
    if (!n) fail(c, "%s() needs a value", tname(t));
    if (type_eq(t, t_bool)) {
        if (n != 1 || comps(a[0].t) != 1 || a[0].t.base == B_STRUCT) fail(c, "bool() takes one number");
        if (a[0].t.base == B_BOOL) return a[0];
        if (a[0].t.base == B_UINT)
            return truth((mask_t){ op2(c, SL_ULT, kbits(c, 0), a[0].c[0]), SL_ZC });
        const mask_t z = equal(c, a[0].c[0], KF(0));
        return truth(mnot(z));
    }
    const int need = comps(t);
    if (n == 1 && a[0].t.base == B_STRUCT) fail(c, "a struct is not a number for %s()", tname(t));
    if (n == 1 && comps(a[0].t) == 1 && need > 1) {     /* everywhere, or the diagonal */
        const i32 x = component(c, &a[0], t, 0);
        for (int i = 0; i < need; i++) r.c[i] = t.cols == 1 || i / t.rows == i % t.rows ? x : KF(0);
        return r;
    }
    if (n == 1 && t.cols > 1 && a[0].t.cols > 1) {      /* the corner of another matrix */
        for (int j = 0; j < t.cols; j++) for (int i = 0; i < t.rows; i++)
            r.c[j * t.rows + i] = j < a[0].t.cols && i < a[0].t.rows ? a[0].c[j * a[0].t.rows + i] : KF(i == j);
        return r;
    }
    int k = 0;
    for (int j = 0; j < n; j++) {
        if (a[j].t.base == B_VOID || a[j].t.base == B_STRUCT) fail(c, "%s is not a number for %s()", tname(a[j].t), tname(t));
        if (k >= need) fail(c, "too many values for %s", tname(t));
        for (int i = 0; i < comps(a[j].t) && k < need; i++) r.c[k++] = component(c, &a[j], t, i);
    }
    if (k < need) fail(c, "%s needs %d numbers, not %d", tname(t), need, k);
    return r;
}

static int arguments(sl_t *c, val_t *a)
{
    int n = 0;                                  /* a: the last ones in use    */
    want(c, "(");
    if (take(c, ")")) return 0;
    if (is(c, "void") && eq(PEEK + 1, ")")) { next(c); next(c); return 0; }
    do {
        if (n == 16) fail(c, "too many arguments");
        a[n++] = assignment(c);
    } while (take(c, ","));
    want(c, ")");
    return n;
}

/* An index: a constant, or a value and *at = -1. */
static i32 subscript(sl_t *c, i32 *at, int most, const char *of, int len)
{
    const tok_t *t = PEEK;
    val_t x = expr(c);
    want(c, "]");
    if (x.t.base == B_UINT && comps(x.t) == 1) {
        x.c[0] = op1(c, SL_UTOF, x.c[0]);
        x.t = t_int;
    }
    if (comps(x.t) != 1 || x.t.base != B_INT) fail_on(c, t, "an index is an int, this is %s", tname(x.t));
    *at = -1;
    if (x.c[0] >= 0) return x.c[0];
    const float f = num(c, x.c[0]);
    if (!(f >= 0 && f < (float)most)) fail_on(c, t, "the index %d is outside %.*s", (int)f, len, of);
    *at = (i32)f;
    return x.c[0];
}
static val_t element(sl_t *c, i32 var, const tok_t *name)       /* after the name of an array */
{
    const i32 elems = c->v[var].elems, size = comps(c->v[var].t);
    if (take(c, ".")) {
        if (!take(c, "length")) fail(c, "%.*s is an array: write %.*s[i]", name->len, name->s, name->len, name->s);
        want(c, "(");
        want(c, ")");
        val_t n = scalar(KF(elems));
        n.t = t_int;
        return n;
    }
    if (!take(c, "[")) fail(c, "%.*s is an array: only its elements can be used, not all at once", name->len, name->s);
    i32 at;
    const bool literal = PEEK->kind == T_INT && eq(PEEK + 1, "]");
    const i32 pick = subscript(c, &at, elems, name->s, name->len);
    /* a constant in the first round of a loop, another element in the next */
    if (!literal && !c->v[var].ro) memset(c->touched + c->v[var].slot, 1, (size_t)(elems * size));
    if (at >= 0) return read_elem(c, var, at);
    val_t v = read_elem(c, var, 0);
    v.some = true;
    v.pick = pick;
    for (i32 e = 1; e < elems; e++) for (int k = 0; k < size; k++)
        v.c[k] = sel(c, SL_ZS, SUB(pick, KF(e)), c->slot[c->v[var].slot + e * size + k], v.c[k]);
    return v;
}

/* texture(), texture2D(), texelFetch(), textureSize() */
static val_t of_texture(sl_t *c, const tok_t *t, val_t *a, int n)
{
    const bool fetch = eq(t, "texelFetch"), size = eq(t, "textureSize"), read = eq(t, "texture") || eq(t, "texture2D");
    bool lod = c->stage && eq(t, "textureLod");
    if (lod) {
        if (n != 3 || !type_eq(a[2].t, t_float))
            fail_on(c, t, "textureLod(sampler, coordinates, float)");
        --n;
    }
    bool cube = eq(t, "textureCube") || (n && a[0].t.base >= B_CUBE && (eq(t, "texture") || lod));
    if (!cube && !fetch && !size && !read && !lod) fail_on(c, t, "there is no %.*s(): use texture(), texelFetch() or textureSize()", t->len, t->s);
    if (!n || (cube ? a[0].t.base < B_CUBE : a[0].t.base != B_SAMPLER)) fail_on(c, t, "%.*s() takes a sampler2D first", t->len, t->s);
    if (a[0].c[0] >= 0) fail_on(c, t, "which texture must not depend on the pixel: read both and choose");
    const u32 unit = (u32)num(c, a[0].c[0]);
    const type_t vec4 = { B_FLOAT, 1, 4 }, vec2 = { B_FLOAT, 1, 2 }, ivec2 = { B_INT, 1, 2 };
    if ((fetch || size) && n == 2 + fetch && !(type_eq(a[1 + fetch].t, t_int) && isf(c, a[1 + fetch].c[0], 0))) fail_on(c, t, "%.*s(): only level 0", t->len, t->s);
    if (size && n == 2) { val_t r = val(ivec2); r.c[0] = c->texsize[unit][0]; r.c[1] = c->texsize[unit][1]; return r; }
    if (read && n == 3) fail_on(c, t, "%.*s(): there are no other levels, so no bias", t->len, t->s);
    if (cube) {
        if (n != 2 || !type_eq(a[1].t, (type_t){B_FLOAT,1,3}))
            fail_on(c, t, "textureCube(samplerCube, vec3)");
    } else if (n != 2 + fetch || !type_eq(a[1].t, fetch ? ivec2 : vec2)) fail_on(c, t, "%.*s", 60, fetch ? "texelFetch(sampler2D, ivec2, 0)" : size ? "textureSize(sampler2D, 0)" : "texture(sampler2D, vec2)");
    i32 at[2] = { a[1].c[0], a[1].c[1] };
    if (fetch) for (int i = 0; i < 2; i++) at[i] = MUL(ADD(at[i], KF(.5f)), op1(c, SL_RCP, c->texsize[unit][i]));
    /* Keep the explicit LOD adjacent to its lookup. Two samples with
     * equal X and LOD can still address different samplers or Y/Z. */
    if (lod) at[0] = add(c, SL_LOD, 0, c->nv++, at[0], a[2].c[0], 0)->d;
    else if (c->stage && (a[0].t.base == B_VOLUME || a[0].t.base == B_ARRAY))
        c->stage->derivatives = true;
    c->texcalls++;
    const i32 raw = value(c, cube ? SL_CUBE : SL_TEX, unit, at[0], at[1], cube ? a[1].c[2] : 0);
    int many = 0;
    for (i32 i = 0; i < c->n; i++) many += c->ins[i].op == SL_TEX || c->ins[i].op == SL_CUBE;
    if (many > SL_MAX_LOOKUPS) fail_on(c, t, "more than %d texture lookups for a pixel (all rounds of loops count)", SL_MAX_LOOKUPS);
    val_t r = val(vec4);
    for (u32 i = 0; i < 4; i++) r.c[i] = value(c, SL_BYTE, i, raw, 0, 0);
    return r;
}

static val_t named_with(sl_t *c, val_t *a)
{
    const tok_t *t = PEEK;
    type_t ty;
    if (type_of(c, t, &ty)) {
        next(c);
        if (is(c, "[")) fail(c, "an array can only be made where it is declared: float a[2] = float[2](1., 2.);");
        const int n = arguments(c, a);
        return construct(c, ty, a, n);
    }
    if (eq(t, "true") || eq(t, "false")) { next(c); return truth((mask_t){ kbits(c, eq(t, "true") ? ~0u : 0), SL_ZC }); }
    if (!eq(t + 1, "(")) {
        i32 i = find_var(c, t);
        if (i < 0 && c->stage && eq(t + 1, ".")) {
            for (u32 j = 0; j < c->stage->nblock; ++j) {
                const tok_t *inst = c->instance[j];
                if (!inst || t->len != inst->len || memcmp(t->s, inst->s, t->len)) continue;
                next(c);
                next(c);
                const sl_block_t *block = &c->stage->block[j];
                for (u32 m = block->first; m < block->first + block->count; ++m)
                    if (c->member_name[m] && PEEK->len == c->member_name[m]->len &&
                        !memcmp(PEEK->s, c->member_name[m]->s, PEEK->len)) i = c->member_var[m];
                if (i < 0) fail(c, "unknown uniform block member");
                break;
            }
        }
        if (i < 0) {
            if (t->len > 8 && !memcmp(t->s, "iChannel", 8)) fail(c, "%.*s is not available; there are iChannel0 to iChannel3 and textureSize(iChannel0, 0)", t->len, t->s);
            if (eq(t, "iDate")) fail(c, "%.*s is not available; there are iTime, iResolution and iFrame", t->len, t->s);
            fail(c, "%.*s is not declared", t->len, t->s);
        }
        next(c);
        if (c->v[i].elems) return element(c, i, t);
        return read_var(c, i);
    }
    next(c);
    const int n = arguments(c, a);
    bool found = false;
    for (int pass = 0; pass < 2; pass++)            /* 1: int as float         */
        for (i32 i = 0; i < c->nf; i++) {
            func_t *f = &c->f[i];
            if (f->len != t->len || memcmp(f->s, t->s, t->len)) continue;
            found = true;
            bool ok = f->np == n && f->body >= 0;
            for (int k = 0; ok && k < n; k++)
                ok = type_eq(f->p[k].t, a[k].t) || (pass && a[k].t.base == B_INT && f->p[k].t.base == B_FLOAT && a[k].t.rows == f->p[k].t.rows && f->p[k].t.cols == 1);
            if (ok) return call(c, i, a);
        }
    if (found) {
        char had[64] = "";
        for (int k = 0, at = 0; k < n && k < 6; k++) at += snprintf(had + at, sizeof(had) - (size_t)at, "%s%s", k ? ", " : "", tname(a[k].t));
        fail_on(c, t, "%.*s() does not take (%s)", t->len, t->s, had);
    }
    for (u32 i = 0; i < CZ_ARRAY_SIZE(builtins); i++) if (eq(t, builtins[i].name)) {
        if (n < builtins[i].lo || n > builtins[i].hi) fail_on(c, t, "%s() takes %d arguments, not %d", builtins[i].name, builtins[i].lo, n);
        return builtin(c, i, a, n);
    }
    if (eq(t, "transpose") && n == 1 && a[0].t.cols > 1) {
        val_t r = val(a[0].t);
        for (int j = 0; j < r.t.cols; j++) for (int i = 0; i < r.t.rows; i++) r.c[j * r.t.rows + i] = a[0].c[i * r.t.rows + j];
        return r;
    }
    if ((t->len >= 7 && !memcmp(t->s, "texture", 7)) || (t->len >= 5 && !memcmp(t->s, "texel", 5))) return of_texture(c, t, a, n);
    if (c->stage && (eq(t, "floatBitsToUint") || eq(t, "uintBitsToFloat"))) {
        bool to_uint = eq(t, "floatBitsToUint");
        if (n != 1 || a[0].t.cols != 1 || a[0].t.base != (to_uint ? B_FLOAT : B_UINT))
            fail_on(c, t, "wrong bit conversion type");
        c->stage->integer_ops = true;
        val_t result = a[0];
        result.t.base = to_uint ? B_UINT : B_FLOAT;
        result.var = -1;
        return result;
    }
    if (t->len > 11 && !memcmp(t->s, "floatBits", 9)) fail_on(c, t, "numbers have no bits here; for noise use fract(sin(dot(p, vec2(12.9, 78.2))) * 43758.5)");
    if (eq(t, "dFdx") || eq(t, "dFdy") || eq(t, "fwidth")) {
        if (!c->stage || c->stage->vertex || n != 1 || a[0].t.base != B_FLOAT || a[0].t.cols != 1)
            fail_on(c, t, "derivatives require a fragment float or vector");
        c->stage->derivatives = true;
        val_t r = val(a[0].t);
        int axis = eq(t, "dFdx") ? 0 : eq(t, "dFdy") ? 1 : 2;
        for (int i = 0; i < r.t.rows; ++i)
            r.c[i] = value(c, SL_DERIV, axis, a[0].c[i], 0, 0);
        return r;
    }
    fail_on(c, t, "there is no function %.*s", t->len, t->s);
}

static val_t named(sl_t *c)
{
    if (c->nargs + 16 + MAX_PARAM > (i32)CZ_ARRAY_SIZE(c->args)) fail(c, "calls are nested too deep");
    c->nargs += 16;
    const val_t v = named_with(c, &c->args[c->nargs - 16]);
    c->nargs -= 16;
    return v;
}

/* & | ^ << >> on ints, which are floats without a fraction. */
static val_t on_bits(sl_t *c, const tok_t *t, val_t a, val_t b)
{
    if (a.t.base == B_UINT) {
        bool shift = t->len == 2;
        int na = comps(a.t), nb = comps(b.t);
        if ((b.t.base != B_UINT && !(shift && b.t.base == B_INT)) ||
            (na != nb && nb != 1 && (na != 1 || shift))) fail_on(c, t, "incompatible uint operands");
        val_t result = val(na >= nb ? a.t : b.t);
        u32 op = *t->s == '&' ? SL_AND : *t->s == '|' ? SL_OR : *t->s == '^' ? SL_XOR :
                 *t->s == '<' ? SL_USHL : SL_USHR;
        for (int j = 0; j < comps(result.t); ++j) {
            i32 y = b.c[nb == 1 ? 0 : j];
            if (b.t.base == B_INT) y = op1(c, SL_FTOI, y);
            result.c[j] = op2(c, op, a.c[na == 1 ? 0 : j], y);
        }
        return result;
    }
    if (a.t.base != B_INT || b.t.base != B_INT || (comps(b.t) != 1 && !type_eq(a.t, b.t))) fail_on(c, t, "'%.*s' does not work on %s and %s", t->len, t->s, tname(a.t), tname(b.t));
    for (int i = 0; i < comps(a.t); i++) {
        const i32 x = a.c[i], y = b.c[comps(b.t) > 1 ? i : 0];
        if (t->len == 1) { a.c[i] = op1(c, SL_ITOF, op2(c, *t->s == '&' ? SL_AND : *t->s == '|' ? SL_OR : SL_XOR, op1(c, SL_FTOI, x), op1(c, SL_FTOI, y))); continue; }
        if (y >= 0) fail_on(c, t, "'%.*s' only by a constant", t->len, t->s);
        a.c[i] = *t->s == '<' ? MUL(x, op1(c, SL_EXP2, y)) : floor1(c, MUL(x, op1(c, SL_EXP2, NEG(y))));
    }
    a.var = -1;
    return a;
}

static val_t binary(sl_t *c, int least);
static val_t unary(sl_t *c)
{
    deeper(c);
    val_t v;
    const tok_t *t = PEEK;
    if (take(c, "-") || take(c, "+")) {
        v = unary(c);
        v.var = -1;
        if (v.t.base >= B_BOOL || !v.t.base) fail(c, "'-' does not work on %s", tname(v.t));
        if (*t->s == '-') for (int i = 0; i < comps(v.t); i++)
            v.c[i] = v.t.base == B_UINT ? op2(c, SL_USUB, kbits(c, 0), v.c[i]) : NEG(v.c[i]);
    } else if (take(c, "!")) {
        v = unary(c);
        v = truth(mnot(mask_of(c, &v)));
    } else if (take(c, "~")) {
        v = unary(c);
        if (v.t.base != B_INT && v.t.base != B_UINT) fail_on(c, t, "'~' does not work on %s", tname(v.t));
        for (int i = 0; i < comps(v.t); i++)
            v.c[i] = v.t.base == B_UINT ? op2(c, SL_XOR, v.c[i], kbits(c, ~0u)) : SUB(KF(-1), v.c[i]);
        v.var = -1;
    } else if (is(c, "++") || is(c, "--")) {
        next(c);
        val_t lv = unary(c), one = scalar(KF(1));
        one.t.base = lv.t.base;
        if (lv.t.base == B_UINT) one.c[0] = kbits(c, 1);
        v = arith(c, *t->s, lv, one);
        assign(c, &lv, v);
        v.var = -1;
    } else {
        if (take(c, "(")) { v = expr(c); want(c, ")"); v.var = -1; }
        else if (t->kind == T_UINT) { next(c); v = scalar(kbits(c, t->u)); v.t.base = B_UINT; }
        else if (t->kind == T_NUM || t->kind == T_INT) { next(c); v = scalar(K(c, t->f)); if (t->kind == T_INT) v.t = t_int; }
        else if (t->kind == T_ID) v = named(c);
        else fail(c, "a value expected before '%.*s'", t->kind == T_END ? 3 : t->len, t->s);
        for (;;) {
            if (take(c, ".")) {
                static const char sets[3][5] = { "xyzw", "rgba", "stpq" };
                const tok_t *s = PEEK;
                if (v.t.base == B_STRUCT) {
                    const struct_t *q = &c->st[v.t.cols];
                    int k = 0;
                    while (k < q->n && !(q->f[k].len == s->len && !memcmp(q->f[k].s, s->s, s->len))) k++;
                    if (k == q->n) fail(c, "%.*s has no .%.*s", q->len, q->s, s->len, s->s);
                    val_t f = val(q->f[k].t);
                    f.var = v.var; f.base = v.base; f.some = v.some; f.pick = v.pick;
                    for (int i = 0; i < comps(f.t); i++) { f.c[i] = v.c[q->f[k].at + i]; f.at[i] = v.at[q->f[k].at + i]; }
                    next(c);
                    v = f;
                    continue;
                }
                val_t r = val((type_t){ v.t.base, 1, (u8)s->len });
                r.var = v.var; r.base = v.base; r.some = v.some; r.pick = v.pick;
                if (s->kind != T_ID || s->len > 4 || v.t.cols != 1 || v.t.rows < 2) fail(c, "%s has no .%.*s", tname(v.t), s->len, s->s);
                for (int i = 0; i < s->len; i++) {
                    int k = -1;
                    for (int j = 0; j < 3; j++) { const char *q = strchr(sets[j], s->s[i]); if (q) k = (int)(q - sets[j]); }
                    if (k < 0 || k >= v.t.rows) fail(c, "%s has no .%.*s", tname(v.t), s->len, s->s);
                    r.c[i] = v.c[k];
                    r.at[i] = v.at[k];
                }
                next(c);
                v = r;
            } else if (take(c, "[")) {
                const bool mat = v.t.cols > 1;
                const int most = mat ? v.t.cols : v.t.rows, n = mat ? v.t.rows : 1;
                if (most < 2 || v.t.base == B_STRUCT) fail(c, "%s has no elements", tname(v.t));
                i32 at;
                const i32 pick = subscript(c, &at, most, tname(v.t), 8);
                val_t r = val((type_t){ v.t.base, 1, (u8)n });
                if (at >= 0) {
                    r.var = v.var; r.base = v.base; r.some = v.some; r.pick = v.pick;
                    for (int i = 0; i < n; i++) { r.c[i] = v.c[at * n + i]; r.at[i] = v.at[at * n + i]; }
                } else for (int i = 0; i < n; i++) {        /* only to be read     */
                    r.c[i] = v.c[i];
                    for (int e = 1; e < most; e++) r.c[i] = sel(c, SL_ZS, SUB(pick, KF(e)), v.c[e * n + i], r.c[i]);
                }
                v = r;
            } else if (is(c, "++") || is(c, "--")) {
                val_t one = scalar(KF(1));
                one.t.base = v.t.base;
                if (v.t.base == B_UINT) one.c[0] = kbits(c, 1);
                assign(c, &v, arith(c, *PEEK->s, v, one));
                next(c);
                v.var = -1;
            } else break;
        }
    }
    return v;
}

static int precedence(const tok_t *t)
{
    static const struct { const char *s; int p; } ops[] = { { "||", 1 }, { "^^", 2 }, { "&&", 3 }, { "==", 7 }, { "!=", 7 }, { "<", 8 }, { ">", 8 }, { "<=", 8 }, { ">=", 8 },
                                                           { "|", 4 }, { "^", 5 }, { "&", 6 }, { "<<", 9 }, { ">>", 9 }, { "+", 10 }, { "-", 10 }, { "*", 11 }, { "/", 11 }, { "%", 11 } };
    if (t->kind == T_OP) for (u32 i = 0; i < CZ_ARRAY_SIZE(ops); i++) if (eq(t, ops[i].s)) return ops[i].p;
    return 0;
}
static val_t binary(sl_t *c, int least)
{
    deeper(c);
    val_t a = unary(c);
    for (;;) {
        const tok_t *t = PEEK;
        const int p = precedence(t);
        if (!p || p < least) return a;
        next(c);
        if (p == 1 || p == 3) {             /* the right side only where it counts */
            const mask_t x = mask_of(c, &a), on = p == 3 ? x : mnot(x);
            enter(c, &on);
            const val_t b = binary(c, p + 1);
            leave(c);
            a = truth(p == 3 ? mand(c, x, mask_of(c, &b)) : mor(c, x, mask_of(c, &b)));
            continue;
        }
        const val_t b = binary(c, p + 1);
        if (p == 2) { a = truth((mask_t){ op2(c, SL_XOR, whole(c, mask_of(c, &a)), whole(c, mask_of(c, &b))), SL_ZC }); continue; }
        if (p >= 10) { a = arith(c, *t->s, a, b); continue; }
        if (p == 9 || (p >= 4 && p <= 6)) { a = on_bits(c, t, a, b); continue; }
        if (a.t.base == B_UINT || b.t.base == B_UINT) {
            if (!type_eq(a.t, b.t) || (p == 8 && comps(a.t) != 1)) fail_on(c, t, "incompatible uint comparison");
            if (p == 8) {
                bool reverse = (*t->s == '>') != (t->len == 2);
                i32 x = reverse ? b.c[0] : a.c[0], y = reverse ? a.c[0] : b.c[0];
                a = truth((mask_t){ op2(c, SL_ULT, x, y), t->len == 2 ? SL_ZS : SL_ZC });
            } else {
                i32 different = kbits(c, 0);
                for (int i = 0; i < comps(a.t); ++i)
                    different = op2(c, SL_OR, different, op2(c, SL_XOR, a.c[i], b.c[i]));
                i32 neq = op2(c, SL_ULT, kbits(c, 0), different);
                a = truth((mask_t){neq, *t->s == '=' ? SL_ZS : SL_ZC});
            }
            continue;
        }
        if (p == 8) {
            if (comps(a.t) != 1 || comps(b.t) != 1 || a.t.base >= B_BOOL || b.t.base >= B_BOOL) fail(c, "'%.*s' compares two numbers, not %s and %s", t->len, t->s, tname(a.t), tname(b.t));
            const i32 x = a.c[0], y = b.c[0];
            mask_t m = *t->s == '<' ? (t->len == 1 ? less(c, x, y) : mnot(less(c, y, x))) : t->len == 1 ? less(c, y, x) : mnot(less(c, x, y));
            a = truth(m);
            continue;
        }
        mask_t m;
        if (a.t.base == B_BOOL && type_eq(a.t, b.t)) {
            i32 diff = op2(c, SL_XOR, whole(c, (mask_t){a.c[0], a.cc}), whole(c, (mask_t){b.c[0], b.cc}));
            for (int i = 1; i < a.t.rows; i++) diff = op2(c, SL_OR, diff, op2(c, SL_XOR, a.c[i], b.c[i]));
            m = (mask_t){diff, SL_ZS};
        }
        else {
            if (!a.t.base || a.t.base >= B_BOOL || b.t.base >= B_BOOL || a.t.cols != b.t.cols || a.t.rows != b.t.rows)
                fail(c, "%s and %s cannot be compared", tname(a.t), tname(b.t));
            i32 far = ABS(SUB(a.c[0], b.c[0]));
            for (int i = 1; i < comps(a.t); i++) far = FMAX(far, ABS(SUB(a.c[i], b.c[i])));
            m = (mask_t){ far, SL_ZS };
        }
        a = truth(*t->s == '=' ? m : mnot(m));
    }
}

static val_t assignment(sl_t *c)
{
    deeper(c);
    val_t a = binary(c, 1);
    const tok_t *t = PEEK;
    if (take(c, "?")) {
        const mask_t m = mask_of(c, &a), inv = mnot(m);
        enter(c, &m);
        val_t x = expr(c);
        leave(c);
        want(c, ":");
        enter(c, &inv);
        val_t y = assignment(c);
        leave(c);
        if (x.t.base == B_INT && y.t.base == B_FLOAT) x = to(c, x, y.t);
        y = to(c, y, x.t);
        a = val(x.t);
        if (type_eq(x.t, t_bool)) { x.c[0] = whole(c, mask_of(c, &x)); y.c[0] = whole(c, mask_of(c, &y)); }
        if (!x.t.base) fail(c, "void is not a value");
        for (int i = 0; i < comps(x.t); i++) a.c[i] = sel(c, m.cc, m.x, x.c[i], y.c[i]);
    } else if (take(c, "=")) {
        const val_t v = assignment(c);
        assign(c, &a, v);
        a = v;
        a.var = -1;
    } else if (t->kind == T_OP && t->len >= 2 && t->s[t->len - 1] == '=' && (t->len == 3 || strchr("+-*/%&|^", *t->s))) {
        next(c);
        const val_t v = assignment(c);
        tok_t o = *t;
        o.len--;
        val_t r = strchr("+-*/%", *t->s) ? arith(c, *t->s, a, v) : on_bits(c, &o, a, v);
        assign(c, &a, r);
        r.var = -1;
        a = r;
    }
    return a;
}
static val_t expr(sl_t *c)
{
    val_t v = assignment(c);
    while (take(c, ",")) v = assignment(c);
    return v;
}

/* ---- statements ---------------------------------------------------------------------------------- */
static void statement(sl_t *c);

static val_t call(sl_t *c, i32 at, val_t *a)
{
    func_t *f = &c->f[at];
    if (f->busy) fail(c, "%.*s() calls itself: there is no recursion", f->len, f->s);
    if (c->calls >= 16) fail(c, "%.*s(): calls are nested too deep", f->len, f->s);
    f->busy = true;
    const i32 pos = c->pos, nvar = c->nvar, nslot = c->nslot, fbase = c->fbase, flevel = c->flevel, fret = c->fret, loop = c->loop;
    const type_t rtype = c->rtype;
    const i32 ret = declare(c, NULL, f->ret, c->level, false), first = c->nvar;
    enter(c, NULL);
    for (int i = 0; i < f->np; i++) {
        const i32 v = declare(c, &f->p[i].name, f->p[i].t, c->level - (f->p[i].io != 0), false);   /* after a return, what goes out stays */
        if (f->p[i].io != 2) set_var(c, v, a[i]);       /* in, inout           */
    }
    c->calls++;
    c->fbase = ret + 1;
    c->flevel = c->level;
    c->fret = ret;
    c->rtype = f->ret;
    c->loop = -1;
    const i32 fbody = c->fbody;
    c->pos = c->fbody = f->body;
    statement(c);
    c->fbody = fbody;
    c->pos = pos;
    val_t *outs = &c->args[c->nargs];           /* nothing is read between     */
    for (int i = 0; i < f->np; i++) outs[i] = read_var(c, first + i);
    val_t r = f->ret.base ? read_var(c, ret) : val(t_void);
    r.var = -1;
    leave(c);
    c->calls--;
    f->busy = false;
    c->fbase = fbase; c->flevel = flevel; c->fret = fret; c->loop = loop; c->rtype = rtype;
    c->nvar = nvar; c->nslot = nslot;
    for (int i = 0; i < f->np; i++) if (f->p[i].io) { outs[i].var = -1; assign(c, &a[i], outs[i]); }
    return r;
}

static void block(sl_t *c)                      /* after its {                 */
{
    const i32 nvar = c->nvar, nslot = c->nslot;
    /* After a conditional return, the remaining lanes still execute every
     * statement under a mask. Guard a large arithmetic tail once, at the
     * function's own level, so an entirely inactive quad group can jump
     * over it. skippable preserves live outputs and rejects texture reads. */
    const bool body = !c->stage && c->level == c->flevel &&
                      c->calls && c->pos == c->fbody + 1;
    mark_t tail = { .at = -1 };
    mask_t active = {0};
    while (!take(c, "}")) {
        if (PEEK->kind == T_END) fail(c, "'}' is missing");
        const level_t before = *CUR;
        statement(c);
        if (body && tail.at < 0 && !CUR->all && CUR->x >= 0 && !is(c, "}") &&
            (before.all || before.x != CUR->x || before.cc != CUR->cc) &&
            c->nsave + nslot + (c->level + 1) * 3 <= SAVE_WORDS / 2) {
            active = (mask_t){ CUR->x, CUR->cc };
            const i32 slots = c->nslot;
            c->nslot = nslot;       /* block locals die at the closing brace */
            tail = mark(c);
            c->nslot = slots;
        }
    }
    c->nvar = nvar;
    c->nslot = nslot;
    if (tail.at >= 0) {
        if (c->n - tail.n >= 96) skippable(c, &tail, active);
        c->nsave = tail.at;
    }
}

static void past(sl_t *c, const char *open, const char *shut)        /* to the bracket that closes, and over it */
{
    for (int d = 1; d;) {
        if (PEEK->kind == T_END) fail(c, "'%s' is missing", shut);
        if (is(c, open)) d++;
        if (is(c, shut)) d--;
        next(c);
    }
}

/* [N], or [] = -1: as many as there are values. */
static i32 array_limit(sl_t *c, int limit)
{
    want(c, "[");
    if (take(c, "]")) return -1;
    const tok_t *t = PEEK;
    const val_t n = expr(c);
    want(c, "]");
    if ((n.t.base != B_INT && n.t.base != B_UINT) || comps(n.t) != 1 || n.c[0] >= 0) fail_on(c, t, "the size of an array is a constant int");
    const float f = n.t.base == B_UINT ? (float)bits(c, n.c[0]) : num(c, n.c[0]);
    if (!(f >= 1 && f <= limit)) fail_on(c, t, "an array has 1 to %d elements", limit);
    if (is(c, "[")) fail(c, "no arrays of arrays: use one and compute the index");
    return (i32)f;
}
static i32 array_size(sl_t *c) { return array_limit(c, MAX_ELEMS); }
static int uniform_limit(const sl_t *c)
{
    return c->stage && c->stage->vertex ? SL_VERTEX_UNIFORMS : SL_MAX_UNIFORMS;
}
/* name[elems], after its =: type[N](a, b, ...) or { a, b, ... } */
static void array(sl_t *c, const tok_t *name, type_t t, i32 elems, bool ro, bool set)
{
    const char *shut = ")";
    type_t of;
    if (!set && elems < 0) fail_on(c, name, "%.*s[] needs its values or a size", name->len, name->s);
    if (set && take(c, "{")) shut = "}";
    else if (set) {
        if (!type_of(c, PEEK, &of) || !eq(PEEK + 1, "[")) fail(c, "the values of an array: %s[](a, b, ...)", t.base == B_STRUCT ? "Name" : tname(t));
        if (!type_eq(of, t)) fail(c, "an array of %s expected, not of %s", tname(t), tname(of));
        next(c);
        const i32 n = array_size(c);
        if (elems < 0) elems = n;
        else if (n > 0 && n != elems) fail(c, "%d elements expected, not %d", (int)elems, (int)n);
        want(c, "(");
    }
    /* the size is known only at the end: the elements first go to variables */
    const i32 nvar = c->nvar, nslot = c->nslot;
    i32 n = 0;
    if (set) {
        do {
            if (shut[0] == '}' && is(c, shut)) break;               /* { a, b, } */
            if (n == MAX_ELEMS) fail(c, "an array has 1 to %d elements", MAX_ELEMS);
            const val_t v = to(c, assignment(c), t);
            const i32 at = declare(c, NULL, t, c->level, false);
            set_var(c, at, v);
            n++;
        } while (take(c, ","));
        want(c, shut);
        if (elems < 0) elems = n;
        if (n != elems) fail_on(c, name, "%.*s has %d elements, not %d", name->len, name->s, (int)elems, (int)n);
    }
    c->nvar = nvar;
    c->nslot = nslot;
    i32 *keep = &c->slot[nslot];                    /* declare_array() clears them */
    i32 *old = set ? cz_malloc((size_t)(elems * comps(t)) * 4) : NULL;
    if (set) {
        if (!old) fail(c, "out of memory");
        memcpy(old, keep, (size_t)(elems * comps(t)) * 4);
    }
    if (c->nvar < MAX_VAR && nslot + elems * comps(t) <= MAX_SLOT) {
        (void)declare_array(c, name, t, elems, c->level, ro);
        if (set) memcpy(keep, old, (size_t)(elems * comps(t)) * 4);
        cz_free(old);
    } else {
        cz_free(old);
        fail(c, "too many variables");
    }
}

static void declaration(sl_t *c, type_t t, bool ro)
{
    if (!t.base) fail(c, "a variable cannot be void");
    if (t.base >= B_SAMPLER) no_sampler(c);
    const i32 of = is(c, "[") ? array_size(c) : 0;          /* float[3] a     */
    do {
        const tok_t *name = PEEK;
        if (name->kind != T_ID) fail(c, "a name expected before '%.*s'", name->len, name->s);
        next(c);
        i32 elems = of;
        if (is(c, "[")) elems = array_size(c);
        val_t v = val(t);
        const bool set = take(c, "=");
        if (!set && ro) fail_on(c, name, "a const needs a value");
        if (elems) { array(c, name, t, elems, ro, set); continue; }
        if (set) v = assignment(c);
        const i32 at = declare(c, name, t, c->level, ro);
        if (set) set_var(c, at, v);
    } while (take(c, ","));
    want(c, ";");
}

static bool qualifiers(sl_t *c, bool *ro);
static void structure(sl_t *c)                  /* after struct                */
{
    if (c->nst == MAX_STRUCT) fail(c, "too many structs");
    struct_t q = { .s = PEEK->s, .len = PEEK->len };
    if (PEEK->kind != T_ID) fail(c, "a struct needs a name");
    type_t old;
    if (type_of(c, PEEK, &old)) fail(c, "duplicate structure type");
    next(c);
    want(c, "{");
    int at = 0;
    while (!take(c, "}")) {
        type_t t;
        bool ro = false;
        qualifiers(c, &ro);
        if (!type_of(c, PEEK, &t) || !t.base) fail(c, "a type expected before '%.*s'", PEEK->len, PEEK->s);
        if (t.base >= B_SAMPLER) no_sampler(c);
        next(c);
        do {
            if (PEEK->kind != T_ID) fail(c, "a name expected before '%.*s'", PEEK->len, PEEK->s);
            if (q.n == MAX_FIELD || at + comps(t) > MAX_COMPS) fail(c, "a struct has at most %d fields and %d numbers", MAX_FIELD, MAX_COMPS);
            for (int i = 0; i < q.n; i++)
                if (q.f[i].len == PEEK->len && !memcmp(q.f[i].s, PEEK->s, PEEK->len))
                    fail(c, "duplicate structure field");
            q.f[q.n].s = PEEK->s; q.f[q.n].len = PEEK->len; q.f[q.n].t = t; q.f[q.n++].at = (u8)at;
            at += comps(t);
            next(c);
            if (is(c, "[")) fail(c, "no arrays in a struct: use vec4, or an array of structs");
        } while (take(c, ","));
        want(c, ";");
    }
    if (!q.n) fail(c, "the struct is empty");
    c->st[c->nst++] = q;
    if (c->stage) return; /* instance declaration is handled by the second pass */
    if (take(c, ";")) return;
    declaration(c, (type_t){ B_STRUCT, (u8)(c->nst - 1), (u8)at }, false);
}

static bool qualifiers(sl_t *c, bool *ro)       /* const, precision            */
{
    bool any = false;
    for (;; any = true) {
        if (take(c, "const")) *ro = true;
        else if (!take(c, "highp") && !take(c, "mediump") && !take(c, "lowp")) return any;
    }
}

static void body_of(sl_t *c, i32 pos)
{
    c->pos = pos;
    enter(c, NULL);
    const i32 nvar = c->nvar, nslot = c->nslot;
    statement(c);
    c->nvar = nvar;
    c->nslot = nslot;
    leave(c);
}

/* A loop: its condition before (while, for) or after the body (do), its step.
 * free: the condition is computed in every round; else only the number of
 * rounds is known, and the variable at `iv` just counts. */
typedef struct { i32 cond, step, body, iv; bool free, tail; } head_t;

static void until(sl_t *c, bool brackets)       /* leave the loop unless ...   */
{
    if (brackets) want(c, "(");
    const val_t v = expr(c);
    const mask_t m = mnot(mask_of(c, &v));
    if (brackets) want(c, ")");
    if (m.x < 0 && !sl_cond(m.cc, bits(c, m.x))) return;
    enter(c, &m);
    cut(c, c->loop);
    leave(c);
}
static void round_of(sl_t *c, const head_t *h)
{
    if (h->free && !h->tail) { c->pos = h->cond; if (!is(c, ";")) until(c, false); }
    body_of(c, h->body);
    if (h->tail) { want(c, "while"); until(c, true); want(c, ";"); }
    const i32 after = c->pos;
    if (h->free && h->step >= 0) { c->pos = h->step; if (!is(c, ")")) (void)expr(c); }
    c->pos = after;
}

/* The rounds of a for, by doing only its head: h->free when the variable does
 * not go in equal steps from a constant to a constant.  -1: nobody knows. */
static i32 count_rounds(sl_t *c, head_t *h, float *first, float *step)
{
    const mark_t m = mark(c);
    i32 rounds = 0;
    float last = 0;
    if (h->iv >= 0 && c->slot[h->iv] < 0) *first = last = num(c, c->slot[h->iv]);
    else h->free = true;
    for (;; rounds++) {
        if (rounds > MAX_TRIPS) { rounds = -1; break; }
        c->pos = h->cond;
        if (is(c, ";")) { rounds = -1; break; }
        const val_t v = expr(c);
        if (!type_eq(v.t, t_bool)) fail_on(c, &c->tok[h->cond], "a condition must be bool, this is %s", tname(v.t));
        if (v.c[0] >= 0) h->free = true;
        else if (!sl_cond(v.cc, bits(c, v.c[0]))) break;
        if (h->iv < 0) { rounds = -1; break; }
        c->pos = h->step;
        if (!is(c, ")")) (void)expr(c);
        const i32 x = c->slot[h->iv];
        if (x >= 0) { rounds = -1; break; }
        const float f = num(c, x);
        if (!rounds) *step = f - last;
        else if (fabsf(f - (last + *step)) > 1e-3f * fabsf(*step)) h->free = true;
        if (f == last) { rounds = -1; break; }
        last = f;
        rewind_to(c, &m);                       /* the constants of one round at a time */
        c->slot[h->iv] = K(c, f);
    }
    if (rounds < 0) h->free = true;
    rewind_to(c, &m);
    c->nsave = m.at;
    return rounds;
}

static void loop(sl_t *c, u32 kind)             /* 'f'or, 'w'hile, 'd'o; after that word */
{
    const i32 nvar0 = c->nvar, nslot0 = c->nslot, outer = c->loop;
    const tok_t *word = PEEK;
    head_t h = { .step = -1, .iv = -1, .free = true };
    float first = 0, by = 0;
    i32 rounds = FREE_TRIPS;
    bool known = false;                         /* how many rounds at most    */
    enter(c, NULL);
    const i32 L = c->level, var = c->nvar;
    if (kind == 'f') {
        want(c, "(");
        type_t t;
        if (!take(c, ";")) {
            bool ro = false;
            qualifiers(c, &ro);
            if (type_of(c, PEEK, &t) && !eq(PEEK + 1, "(")) {
                next(c);
                declaration(c, t, false);
                if (c->nvar == var + 1 && comps(t) == 1 && t.base != B_BOOL && t.base != B_UINT && !c->v[var].elems) h.iv = c->v[var].slot;
            } else { (void)expr(c); want(c, ";"); }
        }
        h.cond = c->pos;
        past(c, "(", ";");
        h.step = c->pos;
        past(c, "(", ")");
        h.body = c->pos;
        h.free = false;
        const i32 n = count_rounds(c, &h, &first, &by);
        if (n >= 0 && n <= MAX_TRIPS) { rounds = n; known = true; }
        else if (n > MAX_TRIPS) fail_on(c, word, "more than %d rounds: an endless loop?", MAX_TRIPS);
    } else if (kind == 'w') {
        want(c, "(");
        h.cond = c->pos;
        past(c, "(", ")");
        h.body = c->pos;
        /* the condition ends at ")": until() reads an expression, no more */
    } else {
        h.body = c->pos;
        h.tail = true;
    }
    c->loop = L;

    /* once for nothing: how long is it, and what does it change? */
    const mark_t m = mark(c);
    u8 *was = (u8 *)(c->save + c->nsave);
    const i32 room = (m.nslot + 3) / 4;
    if (c->nsave + 2 * room > SAVE_WORDS) fail(c, "blocks are nested too deep");
    memcpy(was, c->touched, (size_t)m.nslot);
    c->nsave += 2 * room;
    u8 cuts[MAX_LEVEL];
    memcpy(cuts, c->cut, sizeof(cuts));
    i32 after, size;
    bool simple;
    const u32 texcalls = c->texcalls;
    for (;;) {
        memset(c->touched, 0, (size_t)m.nslot);
        memset(c->cut, 0, sizeof(c->cut));
        if (h.iv >= 0 && !h.free) c->slot[h.iv] = K(c, first);
        round_of(c, &h);
        after = c->pos;
        size = c->n - m.n;
        simple = known && h.iv >= 0 && outer < 0 && rounds <= 16 &&
                 m.n < 64 && c->ntok <= 192 && size <= 20 && (i64)size * rounds > UNROLL;
        if (simple) for (i32 i = m.n; i < c->n; i++) {
            if (c->ins[i].op > SL_FMUL && c->ins[i].op != SL_SEL) simple = false;
        }
        rewind_to(c, &m);
        if (h.free || h.iv < 0 || !c->touched[h.iv]) break;
        h.free = true;                          /* the body moves the variable too */
        rounds = CZ_MAX(rounds, FREE_TRIPS);
        known = false;
    }
    /* The driver wants every lookup to run once: no loop is left around them. */
    const bool reads = c->texcalls != texcalls;
    if (reads && !known) fail_on(c, word, "a loop that reads a texture needs a number of rounds known here: for (int i = 0; i < 4; i++)");
    const i32 iv_at = h.free ? -1 : h.iv;

    /* A two-round inner loop pays for its back edge every outer trip.
     * Allow a little more IR for constant indices to fold, but check the
     * actual expansion below. In a long program a small first iteration
     * must not give later iterations twice the normal code budget. Keep
     * the self-test's forced rolled and flat modes independent of policy. */
    const bool pair = outer >= 0 && rounds == 2 && iv_at >= 0;
    i32 unroll = sl_unroll;
    /* A short arithmetic recurrence can spend more on its back edge
     * than on the next update. Give the first small loop room to
     * flatten, while keeping the usual limit for substantial shaders. */
    if (simple && unroll == UNROLL) unroll = 2 * UNROLL;
#ifdef CZ_JIT_SEARCH
    /* Only vary the initial IR allowance. Mandatory texture expansion,
     * the hard expansion cap and the constant budget remain unchanged. */
    extern unsigned jit_unroll;
    if (jit_unroll == 1) unroll = 0;
    if (jit_unroll == 2) unroll = UNROLL / 2;
    if (jit_unroll == 3) unroll = 2 * UNROLL;
#endif
    const i32 budget = pair ? unroll + unroll / 4 : unroll;
    const i32 limit = budget < 2 * UNROLL && (pair || m.n >= 2 * UNROLL)
                      ? budget : 2 * UNROLL;
    bool flat = rounds == 1 || reads || (i64)size * rounds <= budget;
    if (flat && rounds > 0) {
        u8 *mine = was + room * 4, own[MAX_LEVEL];
        memcpy(mine, c->touched, (size_t)m.nslot);
        memcpy(own, c->cut, sizeof(own));
        for (i32 i = 0; i < m.nslot; i++) c->touched[i] |= was[i];
        for (i32 i = 0; i < L; i++) c->cut[i] |= cuts[i];
        float at = first;
        for (i32 i = 0; i < rounds; i++) {
            if (iv_at >= 0) c->slot[iv_at] = K(c, at);
            round_of(c, &h);
            at += by;
            if (reads) {
                if (c->n - m.n > FLAT_MOST) fail_on(c, word, "a loop that reads a texture is written out round by round, and this one gets too long");
            } else if (rounds > 1 && (c->n - m.n > limit || c->nk - m.nk > UNROLL)) {
                rewind_to(c, &m);
                memcpy(c->touched, mine, (size_t)m.nslot);
                memcpy(c->cut, own, sizeof(own));
                flat = false;
                break;
            }
        }
    }
    if (flat && rounds > 0) {}
    else if (rounds > 1) {
        /* phis: the slots and masks the body changes, the variable, the count */
        i32 (*ph)[3] = (void *)(c->save + c->nsave);        /* slot or ~level, phi, value after */
        i32 np = 0;
        for (i32 i = 0; i < m.nslot; i++) np += c->touched[i] && i != iv_at;
        for (i32 i = 0; i <= L; i++) np += c->cut[i];
        if (c->nsave + np * 3 > SAVE_WORDS) fail(c, "blocks are nested too deep");
        c->nsave += np * 3;
        np = 0;
        for (i32 i = 0; i < m.nslot; i++) if (c->touched[i] && i != iv_at) ph[np++][0] = i;
        for (i32 i = 0; i <= L; i++) if (c->cut[i]) ph[np++][0] = ~i;
        for (i32 i = 0; i < m.nslot; i++) c->touched[i] |= was[i];
        for (i32 i = 0; i < MAX_LEVEL; i++) c->cut[i] |= i < L ? cuts[i] : 0;
        for (i32 i = 0; i < np; i++) {
            const i32 s = ph[i][0], x = s >= 0 ? c->slot[s] : level_mask(c, c->lev[~s]);
            ph[i][1] = c->nv++;
            add(c, SL_MOV, 0, ph[i][1], x, 0, 0);
        }
        for (i32 i = 0; i < np; i++) {
            const i32 s = ph[i][0];
            if (s >= 0) c->slot[s] = ph[i][1];
            else c->lev[~s] = (level_t){ ph[i][1], SL_ZC, false, false };
        }
        const i32 iv = iv_at < 0 ? INT32_MIN : c->nv++, left = c->nv++;
        if (iv_at >= 0) add(c, SL_MOV, 0, iv, K(c, first), 0, 0);
        add(c, SL_MOV, 0, left, kbits(c, (u32)rounds), 0, 0);
        if (iv_at >= 0) c->slot[iv_at] = iv;
        const i32 start = c->n;
        add(c, SL_LOOP, 0, -1, 0, 0, rounds);
        round_of(c, &h);
        i32 iv2 = iv_at < 0 ? INT32_MIN : value(c, SL_FADD, 0, iv, K(c, by), 0), left2 = value(c, SL_IADD, 0, left, kbits(c, ~0u), 0);
        i32 again = CUR->all ? left2 : op2(c, SL_AND, level_mask(c, *CUR), left2);
        /* the values for the next round; one that is another phi first gets out of its way */
        for (i32 i = 0; i < np; i++) {
            const i32 s = ph[i][0];
            i32 x = s >= 0 ? c->slot[s] : level_mask(c, c->lev[~s]);
            for (i32 j = 0; j < np; j++) if (j != i && x == ph[j][1]) { x = add(c, SL_MOV, 0, c->nv++, x, 0, 0)->d; break; }
            if (x == iv) x = add(c, SL_MOV, 0, c->nv++, x, 0, 0)->d;
            ph[i][2] = x;
        }
        for (i32 i = 0; i < np + 2; i++) {
            if (i == np && iv_at < 0) continue;
            const i32 p = i < np ? ph[i][1] : i == np ? iv : left, x = i < np ? ph[i][2] : i == np ? iv2 : left2;
            if (!settle(c, start, p, x, INT32_MIN)) continue;
            for (i32 j = i + 1; j < np; j++) if (ph[j][2] == x) ph[j][2] = p;
            if (again == x) again = p;
            if (iv2 == x) iv2 = p;
        }
        add(c, SL_ENDLOOP, 0, -1, again, 0, rounds);
        close_from(c, start);
        for (i32 i = 0; i < np; i++) {
            const i32 s = ph[i][0];
            if (s >= 0) c->slot[s] = ph[i][1];
            else c->lev[~s] = (level_t){ ph[i][1], SL_ZC, false, false };
        }
    } else {
        for (i32 i = 0; i < m.nslot; i++) c->touched[i] = was[i];
        memcpy(c->cut, cuts, sizeof(cuts));
    }
    c->nsave = m.at;
    leave(c);
    c->loop = outer;
    c->nvar = nvar0;
    c->nslot = nslot0;
    c->pos = after;
}

static void branch(sl_t *c, mask_t m)           /* one side of an if           */
{
    enter(c, &m);                               /* the mask is made before the region */
    leave(c);
    const mark_t k = mark(c);
    const i32 nvar = c->nvar, nslot = c->nslot;
    enter(c, &m);
    const level_t on = *CUR;                    /* a break inside changes the level */
    statement(c);
    c->nvar = nvar;
    c->nslot = nslot;
    leave(c);
    if (on.x < 0 && !on.all) rewind_to(c, &k);  /* never                       */
    else if (!on.all) skippable(c, &k, (mask_t){ on.x, on.cc });
    c->nsave = k.at;
}

/* A draw-wide sign test on a user uniform or on its difference from a
 * literal. Keep the actual operand order: 0 - x and the folded x - 0
 * need different handling at signed zero. Only replace the branch mask,
 * never any use of the underlying uniform in the chosen arm. */
static mask_t uniform_guard(sl_t *c, mask_t m)
{
    if (!c->guards || !c->nguards || c->stage || m.x < 0 ||
        (m.cc != SL_NS && m.cc != SL_NC)) return m;
    sl_guard_t key = { .raw = 1 };
    i32 input_id = m.x;
    /* The uniform inputs form a prefix. A subtraction may be reused
     * from the parser's expression window, but never from a closed
     * control-flow region (where a phi can have multiple definitions). */
    for (i32 i = c->n - 1, stop = CZ_MAX(0, c->n - 300); i >= stop; i--) {
        const sl_ins_t *s = &c->ins[i];
        if (s->d != m.x) continue;
        if (s->op == SL_FSUB && !s->closed && (s->a < 0) != (s->b < 0)) {
            key.raw = 0;
            key.reverse = s->a < 0;
            key.literal = bits(c, key.reverse ? s->a : s->b);
            input_id = key.reverse ? s->b : s->a;
        }
        break;
    }
    for (i32 i = 0; i < c->n; i++) {
        const sl_ins_t *s = &c->ins[i];
        if (s->op != SL_UNIF && s->op != SL_VARY) break;
        if (s->d != input_id || s->op != SL_UNIF || (u32)s->a >= c->user) continue;
        key.slot = (u32)s->a;
        for (u32 j = 0; j < *c->nguards; j++) {
            const sl_guard_t *g = c->guards + j;
            if (g->slot != key.slot || g->literal != key.literal ||
                g->reverse != key.reverse || g->raw != key.raw) continue;
            if (c->forced >= 0) m.x = kbits(c, (c->forced & (1u << j)) ? ~0u : 0u);
            return m;
        }
        if (c->forced < 0 && *c->nguards < SL_GUARDS) c->guards[(*c->nguards)++] = key;
        break;
    }
    return m;
}

static void statement(sl_t *c)
{
    deeper(c);
    const tok_t *t = PEEK;
    type_t ty;
    bool ro = false;
    if (take(c, ";")) {}
    else if (take(c, "{")) block(c);
    else if (take(c, "if")) {
        want(c, "(");
        const val_t v = expr(c);
        const mask_t m = uniform_guard(c, mask_of(c, &v));
        want(c, ")");
        branch(c, m);
        if (take(c, "else")) branch(c, mnot(m));
    } else if (take(c, "for") || take(c, "while") || take(c, "do")) loop(c, (u32)*t->s);
    else if (take(c, "return")) {
        if (!is(c, ";")) {
            if (!c->rtype.base) fail(c, "the function returns nothing");
            set_var(c, c->fret, assignment(c));
        } else if (c->rtype.base) fail(c, "return needs a value of type %s", tname(c->rtype));
        want(c, ";");
        cut(c, c->flevel);
    } else if (is(c, "break") || is(c, "continue")) {
        if (c->loop < 0) fail(c, "%.*s outside a loop", t->len, t->s);
        next(c);
        cut(c, *t->s == 'b' ? c->loop : c->loop + 1);
        want(c, ";");
    } else if (take(c, "discard")) {
        if (c->stage && c->stage->vertex) fail(c, "discard is only available in a fragment shader");
        want(c, ";");
        put(c, c->v[c->dead].slot, 0, KF(1));
        cut(c, 1);
    }
    else if (is(c, "struct")) fail(c, "define the struct outside of functions");
    else if (is(c, "switch")) fail(c, "switch is not available: use if");
    else {
        const bool q = qualifiers(c, &ro);
        if (type_of(c, PEEK, &ty) && !eq(PEEK + 1, "(")) { next(c); declaration(c, ty, ro); }
        else if (q) fail(c, "a type expected before '%.*s'", PEEK->len, PEEK->s);
        else { (void)expr(c); want(c, ";"); }
    }
}

static void function(sl_t *c, type_t ret, const tok_t *name)         /* after its ( */
{
    if (c->nf == MAX_FUNC) fail(c, "too many functions");
    func_t f = { .s = name->s, .len = name->len, .ret = ret, .body = -1 };
    if (is(c, "void") && eq(PEEK + 1, ")")) next(c);
    while (!is(c, ")")) {
        if (f.np == MAX_PARAM) fail(c, "too many parameters");
        bool ro = false;
        qualifiers(c, &ro);
        f.p[f.np].io = 0;
        if (take(c, "inout")) f.p[f.np].io = 1;
        else if (take(c, "out")) f.p[f.np].io = 2;
        else (void)take(c, "in");
        qualifiers(c, &ro);
        if (!type_of(c, PEEK, &f.p[f.np].t) || !f.p[f.np].t.base) fail(c, "a type expected before '%.*s'", PEEK->len, PEEK->s);
        if (f.p[f.np].t.base >= B_SAMPLER && f.p[f.np].io) no_sampler(c);
        next(c);
        static const tok_t nameless = { .kind = T_ID, .s = "", .len = 0 };
        f.p[f.np].name = PEEK->kind == T_ID ? *PEEK : nameless;
        if (PEEK->kind == T_ID) next(c);
        if (is(c, "[")) fail(c, "an array cannot be a parameter: use a global one, or pass its elements");
        f.np++;
        if (!take(c, ",") && !is(c, ")")) fail(c, "',' or ')' expected before '%.*s'", PEEK->len, PEEK->s);
    }
    next(c);
    i32 at = c->nf;
    for (i32 i = 0; i < c->nf; i++) {           /* declared before?            */
        bool eqv = c->f[i].len == f.len && !memcmp(c->f[i].s, f.s, f.len) && c->f[i].np == f.np;
        for (int k = 0; eqv && k < f.np; k++) eqv = type_eq(f.p[k].t, c->f[i].p[k].t);
        if (eqv) { at = i; if (c->f[i].body >= 0 && !is(c, ";")) fail(c, "%.*s() is defined twice", f.len, f.s); }
    }
    if (!take(c, ";")) {
        if (!is(c, "{")) fail(c, "'{' expected before '%.*s'", PEEK->len, PEEK->s);
        f.body = c->pos;
        next(c);
        past(c, "{", "}");
    } else if (at < c->nf) return;
    c->f[at] = f;
    if (at == c->nf) c->nf++;
}

static val_t input(sl_t *c, u32 op, u32 id, type_t t)
{
    val_t v = val(t);
    for (int i = 0; i < comps(t); i++) v.c[i] = add(c, op, 0, c->nv++, (i32)id + i, 0, 0)->d;
    return v;
}
static void builtin_var(sl_t *c, const char *name, val_t v)
{
    const tok_t t = { .kind = T_ID, .s = name, .len = (u16)strlen(name) };
    set_var(c, declare(c, &t, v.t, 0, true), v);
}

/* Keep the public type codes independent of the GL frontend's state. */
static void stage_field(sl_t *c, sl_field_t *f, const tok_t *name, type_t t, u32 offset, i32 elems)
{
    if (name->len >= sizeof(f->name)) fail_on(c, name, "shader interface name too long");
    if (name->len >= 3 && !memcmp(name->s, "gl_", 3)) fail_on(c, name, "reserved name");
    memcpy(f->name, name->s, name->len);
    f->name[name->len] = 0;
    f->offset = offset;
    f->count = (u32)CZ_MAX(elems, 1);
    f->is_array = elems != 0;
    if (t.base >= B_SAMPLER) f->type = t.base == B_VOLUME ? 0x8b5f : t.base == B_ARRAY ? 0x8dc1 : t.base == B_CUBE ? 0x8b60 : 0x8b5e;
    else if (t.base == B_BOOL) f->type = 0x8b56 + t.rows - 1;
    else if (t.base == B_UINT) f->type = t.rows == 1 ? 0x1405 : 0x8dc6 + t.rows - 2;
    else if (t.base == B_INT) f->type = t.rows == 1 ? 0x1404 : 0x8b53 + t.rows - 2;
    else if (t.base != B_FLOAT) fail_on(c, name, "unsupported shader interface type");
    else if (t.cols > 1) f->type = 0x8b5a + t.cols - 2;
    else f->type = t.rows == 1 ? 0x1406 : 0x8b50 + t.rows - 2;
}

static void stage_io(sl_t *c, int location)
{
    sl_stage_t *s = c->stage;
    const bool attr = is(c, "attribute") || (s->vertex && is(c, "in"));
    if (attr && !s->vertex) fail(c, "attribute is only available in a vertex shader");
    next(c);
    bool ro = false;
    qualifiers(c, &ro);
    type_t t;
    if (ro || !type_of(c, PEEK, &t) || t.base != B_FLOAT || (!attr && t.cols != 1))
        fail(c, "expected float, vec2..4 or a matrix attribute");
    next(c);
    do {
        const tok_t *name = PEEK;
        if (name->kind != T_ID) fail(c, "an attribute or varying needs a name");
        if (find_var(c, name) >= 0) fail_on(c, name, "%.*s is declared twice", name->len, name->s);
        next(c);
        if (attr && is(c, "[")) fail_on(c, name, "an attribute cannot be an array");
        const i32 elems = is(c, "[") ? array_size(c) : 0;
        if (elems < 0) fail_on(c, name, "a varying array needs a size");
        const u32 width = comps(t) * (u32)CZ_MAX(elems, 1);
        u32 *slots = attr ? &s->attr_slots : &s->vary_slots;
        if (*slots + width > CZ_ARRAY_SIZE(s->outputs) ||
            (attr ? s->nattr == CZ_ARRAY_SIZE(s->attr) : s->nvary == CZ_ARRAY_SIZE(s->vary)))
            fail_on(c, name, "too many attributes or varyings");
        bool output = s->vertex && !attr;
        i32 var = declare_array(c, name, t, elems, 0, !output);
        if (output) c->varying_var[s->nvary] = var;
        else for (u32 j = 0; j < width; ++j)
            c->slot[c->v[var].slot + j] = add(c, SL_VARY, 0, c->nv++, 4 + *slots + j, 0, 0)->d;
        sl_field_t *f = attr ? &s->attr[s->nattr++] : &s->vary[s->nvary++];
        stage_field(c, f, name, t, *slots, elems);
        if (location >= 0) {
            if (!attr || location + t.cols > (int)CZ_ARRAY_SIZE(s->attr))
                fail_on(c, name, "invalid attribute location");
            f->location_plus_one = (u8)(location + 1);
            location += t.cols;
        }
        *slots += width;
    } while (take(c, ","));
    want(c, ";");
    c->nglobal = c->nvar;
}

static void sketch_inputs(sl_t *c)
{
    val_t v = input(c, SL_UNIF, SL_U_W, (type_t){ B_FLOAT, 1, 2 });
    v.t.rows = 3;
    v.c[2] = KF(1);
    builtin_var(c, "iResolution", v);
    builtin_var(c, "iTime", input(c, SL_UNIF, SL_U_TIME, t_float));
    builtin_var(c, "iFrame", input(c, SL_UNIF, SL_U_FRAME, t_int));
    val_t none = val((type_t){ B_FLOAT, 1, 4 });            /* nobody holds a mouse        */
    for (int i = 0; i < 4; i++) none.c[i] = KF(0);
    builtin_var(c, "iMouse", none);
    builtin_var(c, "iTimeDelta", scalar(KF(1 / 30.)));
}

/* A block retains its std140 layout for uploads. The evaluators see only
 * the same packed scalar slots as ordinary uniforms. */
/* A structure variable retains its packed compiler slots. Expose one
 * ordinary GL leaf per qualified name. std140 offsets advance separately:
 * structures and matrix columns align to vec4, a vec3 may share its tail. */
static void stage_members(sl_t *c, const tok_t *name, type_t t, u32 offset, sl_block_t *b)
{
    const struct_t *q = &c->st[t.cols];
    if (b) b->words = (b->words + 3u) & ~3u;
    for (int j = 0; j < q->n; ++j) {
        char path[sizeof(c->stage->uniform[0].name)];
        int n = snprintf(path, sizeof path, "%.*s.%.*s", name->len, name->s, q->f[j].len, q->f[j].s);
        if (n < 0 || (size_t)n >= sizeof path) fail(c, "uniform field name too long");
        tok_t leaf = {.kind=T_ID, .s=path, .len=(u16)n, .line=name->line};
        type_t field = q->f[j].t;
        u32 at = offset + q->f[j].at;
        if (field.base == B_STRUCT) {
            stage_members(c, &leaf, field, at, b);
            continue;
        }
        if (c->stage->nuniform == CZ_ARRAY_SIZE(c->stage->uniform)) fail(c, "too many uniform fields");
        sl_field_t *f = &c->stage->uniform[c->stage->nuniform++];
        stage_field(c, f, &leaf, field, at, 0);
        if (b) {
            unsigned align = field.cols > 1 || field.rows >= 3 ? 4 : field.rows;
            f->block_word = (b->words + align - 1) & ~(align - 1);
            b->words = f->block_word + (field.cols > 1 ? field.cols * 4 : field.rows);
            ++b->count;
        }
    }
    if (b) b->words = (b->words + 3u) & ~3u;
}

static void stage_struct(sl_t *c, const tok_t *name, type_t t, int elems, sl_block_t *b)
{
    if (name->len >= 3 && !memcmp(name->s, "gl_", 3)) fail_on(c, name, "reserved name");
    if (!elems) { stage_members(c, name, t, c->user, b); return; }
    for (int i = 0; i < elems; ++i) {
        char path[sizeof(c->stage->uniform[0].name)];
        int n = snprintf(path, sizeof path, "%.*s[%d]", name->len, name->s, i);
        if (n < 0 || (size_t)n >= sizeof path) fail(c, "uniform array name too long");
        tok_t item = {.kind=T_ID, .s=path, .len=(u16)n, .line=name->line};
        stage_members(c, &item, t, c->user + i*comps(t), b);
    }
}

static void stage_block(sl_t *c)
{
    sl_stage_t *s = c->stage;
    unsigned idx = s->nblock;
    if (idx >= CZ_ARRAY_SIZE(s->block)) fail(c, "too many uniform blocks");
    sl_block_t *b = &s->block[idx];
    if (PEEK->len >= sizeof(b->name)) fail(c, "block name too long");
    for (u32 j = 0; j < idx; j++)
        if (eq(PEEK, s->block[j].name)) fail(c, "duplicate uniform block");
    memcpy(b->name, PEEK->s, PEEK->len);
    next(c);
    want(c, "{");
    b->first = s->nuniform;
    while (!take(c, "}")) {
        bool ro = true;
        qualifiers(c, &ro);
        type_t t;
        if (!type_of(c, PEEK, &t) || !t.base || t.base > B_STRUCT)
            fail(c, "unsupported block member type");
        next(c);
        do {
            const tok_t *name = PEEK;
            if (name->kind != T_ID) fail(c, "expected block member name");
            if (s->nuniform == CZ_ARRAY_SIZE(s->uniform)) fail(c, "too many uniforms");
            for (unsigned j = b->first; j < s->nuniform; j++)
                if (c->member_name[j] && name->len == c->member_name[j]->len &&
                    !memcmp(name->s, c->member_name[j]->s, name->len)) fail(c, "duplicate uniform block member");
            next(c);
            int elems = is(c, "[") ? array_limit(c, uniform_limit(c)) : 0;
            int width = comps(t) * CZ_MAX(1, elems);
            if (elems < 0 || c->user + width > (u32)uniform_limit(c))
                fail(c, "too many uniform words");
            int var = declare_array(c, NULL, t, elems, 0, true);
            c->member_var[s->nuniform] = var;
            c->member_name[s->nuniform] = name;
            if (t.base == B_STRUCT) stage_struct(c, name, t, elems, b);
            else {
                sl_field_t *f = &s->uniform[s->nuniform++];
                stage_field(c, f, name, t, c->user, elems);
                u32 align = elems || t.cols > 1 || t.rows >= 3 ? 4 : t.rows;
                f->block_word = (b->words + align - 1) & ~(align - 1);
                b->words = f->block_word + (elems || t.cols > 1 ? 4 * t.cols * f->count : t.rows);
                ++b->count;
            }
            for (int n = 0; n < width; n++)
                c->slot[c->v[var].slot + n] = add(c, SL_UNIF, 0, c->nv++, (i32)c->user++, 0, 0)->d;
        } while (take(c, ","));
        want(c, ";");
    }
    if (!b->count) fail(c, "empty uniform block");
    b->words = (b->words + 3u) & ~3u;
    if (PEEK->kind == T_ID) {
        if (find_var(c, PEEK) >= 0) fail(c, "duplicate block instance");
        c->instance[idx] = PEEK;
        next(c);
    } else {
        for (u32 j = b->first; j < s->nuniform; j++) {
            if (!c->member_name[j]) continue;
            var_t *v = &c->v[c->member_var[j]];
            tok_t member = *c->member_name[j];
            if (find_var(c, &member) >= 0) fail(c, "duplicate block member");
            v->s = member.s;
            v->len = member.len;
        }
    }
    want(c, ";");
    ++s->nblock;
}

static void program(sl_t *c)
{
    const type_t vec4 = { B_FLOAT, 1, 4 };
    sl_stage_t *stage = c->stage;
    const bool vertex = stage && stage->vertex;
    val_t at = val(vec4);
    if (!vertex) at = input(c, SL_VARY, 0, stage ? vec4 : (type_t){ B_FLOAT, 1, 2 });
    if (!stage) sketch_inputs(c);
    /* textures: iChannel0..3 as on Shadertoy, declared or not, or `uniform sampler2D` in their order */
    i32 samplers = 0;
    bool toys = false;
    for (u32 u = 0; !stage && u < SL_UNITS; u++) {
        char name[] = "iChannel0";
        name[8] = (char)('0' + u);
        i32 i = 0;
        while (i < c->ntok && !eq(&c->tok[i], name)) i++;
        if (i == c->ntok) continue;
        val_t s = val((type_t){ B_SAMPLER, 1, 1 });
        s.c[0] = KF(u);
        set_var(c, declare(c, &c->tok[i], s.t, 0, true), s);
        const val_t wh = input(c, SL_UNIF, SL_U_TEX + 2 * u, (type_t){ B_INT, 1, 2 });
        c->texsize[u][0] = wh.c[0]; c->texsize[u][1] = wh.c[1];
        toys = true;
    }
    const i32 builtin_vars = c->nvar;
    /* Register named structures before uniform layout, in definition order.
     * Declarations following the closing brace stay in the normal pass. */
    if (stage) for (i32 i = 0; i < c->ntok; ++i) if (eq(&c->tok[i], "struct")) {
        c->pos = i + 1;
        structure(c);
        i = c->pos - 1;
    }
    /* the uniforms come first, wherever they are declared */
    for (i32 i = 0; i < c->ntok; i++) if (eq(&c->tok[i], "uniform")) {
        c->pos = i + 1;
        bool ro = true;
        type_t t;
        qualifiers(c, &ro);
        if (stage && PEEK->kind == T_ID && eq(PEEK + 1, "{")) {
            stage_block(c);
            i = c->pos - 1;
            continue;
        }
        if (!type_of(c, PEEK, &t) || !t.base || (!stage && t.base == B_BOOL)) {
            if (PEEK->len >= 7 && !memcmp(PEEK->s, "sampler", 7)) fail(c, "only sampler2D");
            if (stage) fail(c, "unsupported GLSL uniform type");
            fail(c, "a uniform is float, int, vec2..4, mat2..4 or sampler2D");
        }
        do {
            next(c);
            const tok_t *name = PEEK;
            if (name->kind != T_ID) fail(c, "a name expected before '%.*s'", name->len, name->s);
            next(c);
            const i32 elems = is(c, "[") ? array_limit(c, uniform_limit(c)) : 0;
            if (elems < 0) fail(c, "the size of the array is missing");
            if (find_var(c, name) >= 0) {       /* a built-in one, as on Shadertoy */
                if (find_var(c, name) >= builtin_vars) fail(c, "%.*s is declared twice", name->len, name->s);
                if (!type_eq(t, c->v[find_var(c, name)].t) && (t.base >= B_SAMPLER || c->v[find_var(c, name)].t.base >= B_SAMPLER)) fail(c, "%.*s is another type", name->len, name->s);
                continue;
            }
            if (stage) {
                if (stage->nuniform == CZ_ARRAY_SIZE(stage->uniform)) fail_on(c, name, "too many uniforms");
                if (t.base == B_STRUCT) stage_struct(c, name, t, elems, NULL);
                else stage_field(c, &stage->uniform[stage->nuniform++], name, t,
                            t.base >= B_SAMPLER ? (u32)samplers : c->user, elems);
            }
            if (t.base >= B_SAMPLER) {
                if (elems && !stage) fail(c, "no arrays of samplers");
                if (toys) fail(c, "either iChannel0 to iChannel3 or names of your own");
                const int limit = stage ? SL_STAGE_UNITS : SL_UNITS;
                const int count = CZ_MAX(elems, 1);
                if (count > limit - samplers) fail(c, "at most %d textures", limit);
                /* Every element has a compile-time sampler slot. glUniform1iv
                 * remaps the slots to texture units without recompilation.
                 * Texture loops are already expanded in loop(). */
                const i32 var = declare_array(c, name, t, elems, 0, true);
                for (int i = 0; i < count; ++i, ++samplers) {
                    if (stage) {
                        if (t.base == B_VOLUME) stage->volume_mask |= 1u << samplers;
                        if (t.base == B_ARRAY) stage->array_mask |= 1u << samplers;
                        if (t.base == B_CUBE) stage->cube_mask |= 1u << samplers;
                        ++stage->nsampler;
                    }
                    c->slot[c->v[var].slot + i] = KF(samplers);
                    const val_t wh = input(c, SL_UNIF, SL_U_TEX + 2 * (u32)samplers, (type_t){ B_INT, 1, 2 });
                    c->texsize[samplers][0] = wh.c[0];
                    c->texsize[samplers][1] = wh.c[1];
                }
                continue;
            }
            if (c->user + (u32)(comps(t) * CZ_MAX(elems, 1)) > (u32)uniform_limit(c))
                fail(c, "more than %d floats of uniforms", uniform_limit(c));
            const i32 u = declare_array(c, name, t, elems, 0, true);
            for (i32 i = 0; i < comps(t) * CZ_MAX(elems, 1); i++) c->slot[c->v[u].slot + i] = add(c, SL_UNIF, 0, c->nv++, (i32)c->user++, 0, 0)->d;
        } while (is(c, ","));
        if (!is(c, ";")) fail(c, "';' expected before '%.*s'", PEEK->len, PEEK->s);
    }
    /* the V3D interpolates the coordinates only roughly (run 63): the pixel's number is exact */
    if (!stage) {
        at.t = vec4;
        for (int i = 0; i < 2; i++) at.c[i] = op2(c, SL_FADD, trunc1(c, at.c[i]), KF(.5f));
        at.c[2] = KF(.5f); at.c[3] = KF(1);
    }
    if (!vertex) builtin_var(c, "gl_FragCoord", at);
    c->nglobal = c->nvar;
    static const tok_t frag = { .kind = T_ID, .s = "gl_FragColor", .len = 12 };
    static const tok_t pos = { .kind = T_ID, .s = "gl_Position", .len = 11 };
    c->out = declare(c, vertex ? &pos : &frag, vec4, 0, false);
    i32 point = -1;
    if (vertex) {
        static const tok_t size = { .kind = T_ID, .s = "gl_PointSize", .len = 12 };
        point = declare(c, &size, t_float, 0, false);
        c->slot[c->v[point].slot] = KF(1);
    } else if (stage) {
        for (i32 i = 0; i < c->ntok; ++i) if (eq(&c->tok[i], "gl_PointCoord")) {
            stage->point_coord = true;
            builtin_var(c, "gl_PointCoord", input(c, SL_VARY, SL_POINT_COORD, (type_t){ B_FLOAT, 1, 2 }));
            break;
        }
    }
    i32 color[4] = {-1,-1,-1,-1};
    c->dead = declare(c, NULL, t_float, 0, false);
    c->nglobal = c->nvar;
    c->pos = 0;
    while (PEEK->kind != T_END) {
        bool ro = false;
        type_t t;
        if (take(c, ";")) continue;
        if (take(c, "precision")) { while (PEEK->kind != T_END && !take(c, ";")) next(c); continue; }
        int location = -1;
        if (take(c, "layout")) {
            want(c, "(");
            if (stage && take(c, "location")) {
                want(c, "=");
                if (PEEK->kind != T_INT || !(PEEK->f >= 0 && PEEK->f < 8))
                    fail(c, "invalid layout location");
                location = (int)PEEK->f;
                next(c);
                want(c, ")");
                if (!vertex && (location >= 4 || !is(c, "out")))
                    fail(c, "invalid fragment output location");
            } else if (stage) {
                want(c, "std140");
                want(c, ")");
                if (!is(c, "uniform")) fail(c, "std140 requires a uniform block");
            } else past(c, "(", ")");
        }
        if (take(c, "uniform")) {
            while (!take(c, ";")) {
                if (take(c, "{")) past(c, "{", "}");
                else next(c);
            }
            continue;
        }
        if (stage && (is(c, "varying") || is(c, "in") || is(c, "attribute") || (vertex && is(c, "out")))) {
            stage_io(c, location);
            continue;
        }
        if (is(c, "varying") || is(c, "in") || is(c, "attribute")) fail(c, "nothing comes from a vertex shader: use gl_FragCoord.xy / iResolution.xy");
        if (take(c, "struct")) {
            if (!stage) structure(c);
            else {
                if (!type_of(c, PEEK, &t) || t.base != B_STRUCT) fail(c, "unknown structure type");
                next(c);
                want(c, "{");
                past(c, "{", "}");
                if (!take(c, ";")) declaration(c, t, false);
            }
            c->nglobal = c->nvar;
            continue;
        }
        const bool out = take(c, "out");
        qualifiers(c, &ro);
        if (!type_of(c, PEEK, &t)) fail(c, "a type expected before '%.*s'", PEEK->len, PEEK->s);
        if (t.base >= B_SAMPLER) no_sampler(c);
        next(c);
        const tok_t *name = PEEK;
        if (name->kind == T_ID && eq(name + 1, "(")) { next(c); next(c); function(c, t, name); continue; }
        if (out) {
            if (stage && location < 0) {
                for (location = 0; location < 4 && color[location] >= 0; ++location) {}
            }
            if (stage && (location >= 4 || color[location] >= 0))
                fail(c, "duplicate or invalid fragment output location");
            if (name->kind != T_ID || t.base != B_FLOAT || t.cols != 1 || t.rows < 3) fail(c, "the output is a vec4");
            next(c);
            want(c, ";");
            i32 var = declare(c, name, t, 0, false);
            if (!stage || !stage->color_mask || !location) c->out = var;
            if (stage) {
                color[location] = var;
                stage->color_mask |= 1u << location;
            }
        } else declaration(c, t, ro);
        c->nglobal = c->nvar;
    }
    c->fbase = c->nvar;
    i32 entry = -1;
    bool toy = false;
    for (i32 i = 0; i < c->nf; i++) {
        if (same(c->f[i].s, c->f[i].len, "main") && !c->f[i].np) { entry = i; toy = false; break; }
        if (same(c->f[i].s, c->f[i].len, "mainImage")) { entry = i; toy = true; }
    }
    if (stage && (entry < 0 || toy || c->f[entry].body < 0 || c->f[entry].ret.base))
        fail(c, "void main() is missing");
    if (entry < 0 || c->f[entry].body < 0) fail(c, "void main() with gl_FragColor, or void mainImage(out vec4 color, in vec2 at), is missing");
    val_t a[MAX_PARAM];
    if (toy) {
        const func_t *f = &c->f[entry];
        const type_t vec2 = { B_FLOAT, 1, 2 };
        if (f->np != 2 || !f->p[0].io || !type_eq(f->p[0].t, vec4) || !type_eq(f->p[1].t, vec2)) fail(c, "mainImage is void mainImage(out vec4 color, in vec2 at)");
        a[0] = read_var(c, c->out);
        a[1] = val(vec2);
        a[1].c[0] = at.c[0]; a[1].c[1] = at.c[1];
    }
    (void)call(c, entry, a);
    val_t r = read_var(c, c->out);
    const i32 dead = c->slot[c->v[c->dead].slot];
    if (stage) {
        bool written = false;
        for (int j = 0; j < r.t.rows; j++) written |= c->touched[c->v[c->out].slot + j];
        if (!vertex) {
            if (!stage->color_mask) stage->color_mask = 1;
            for (int i = 1; i < 4; ++i) if (color[i] >= 0) {
                val_t value = read_var(c, color[i]);
                for (int j = 0; j < 4; ++j) {
                    stage->outputs[4*i+j] = j < value.t.rows ? value.c[j] : KF(1);
                    if (j < value.t.rows) written |= c->touched[c->v[color[i]].slot + j];
                }
            }
        }
        if (!written && (vertex || isf(c, dead, 0)))
            fail(c, "no assignment to %s", vertex ? "gl_Position" : "fragment colour");
        if (vertex) stage->point_size = c->slot[c->v[point].slot];
        stage->discard = dead;
        for (int j = 0; j < 4; j++) stage->position[j] = j < r.t.rows ? r.c[j] : KF(1);
        if (vertex) for (u32 i = 0; i < stage->nvary; i++) {
            const var_t *v = &c->v[c->varying_var[i]];
            const sl_field_t *f = &stage->vary[i];
            memcpy(stage->outputs + f->offset, c->slot + v->slot,
                   f->count * v->t.rows * sizeof(stage->outputs[0]));
        }
        add(c, SL_ALPHA, 0, -1, stage->position[3], 0, 0);
        add(c, SL_COLOR, 0, -1, r.c[0], r.c[1], r.c[2]);
        return;
    }
    for (int i = 0; i < 3; i++) r.c[i] = sel(c, SL_ZS, dead, r.c[i], KF(0));
    const i32 alpha = r.t.rows == 4 ? sel(c, SL_ZS, dead, r.c[3], KF(0)) : KF(1);
    if (!isf(c, alpha, 1)) add(c, SL_ALPHA, 0, -1, alpha, 0, 0);       /* only a target keeps it */
    add(c, SL_COLOR, 0, -1, r.c[0], r.c[1], r.c[2]);
}

/* ---- what is left at the end ------------------------------------------------------------------------ */
static void finish(sl_t *c, sl_prog_t *p)
{
    /* Retain the extra stage outputs through ordinary dead code removal.
     * Sweep pairs branches without changing operand IDs. Drop temporary
     * roots afterwards so the executable still ends in SL_COLOR. */
    i32 roots = 0;
    if (c->stage) {
        roots = 1 + (c->stage->vertex ? (i32)c->stage->vary_slots : 0);
        add(c, SL_ALPHA, 0, -1, c->stage->discard, 0, 0);
        for (i32 i = 1; i < roots; i++) add(c, SL_ALPHA, 0, -1, c->stage->outputs[i-1], 0, 0);
        for (int i = 1; i < 4; ++i) if (c->stage->color_mask & (1u << i)) {
            for (int j = 0; j < 4; ++j)
                add(c, SL_ALPHA, 0, -1, c->stage->outputs[4*i+j], 0, 0);
            roots += 4;
        }
        if (c->stage->vertex) {
            add(c, SL_ALPHA, 0, -1, c->stage->point_size, 0, 0);
            ++roots;
        }
    }
    if (!sl_sweep(c->ins, &c->n, c->nv)) fail_at(c, 0, "out of memory");
    c->n -= roots;
    p->cost = sl_cost(c->ins, c->n);
    if (c->stage && p->cost > SL_MAX_COST) fail_at(c, 0, "shader exceeds the per-invocation budget");
    p->n = p->nraw = (u32)c->n;
    p->nv = (u32)c->nv;
#ifndef CZ_USER_LIB
    /* Only the QPU backend needs extra constants to round texture lookups. */
    for (i32 i = 0; i < c->n; i++) if (c->ins[i].op == SL_TEX || c->ins[i].op == SL_CUBE) { for (u32 j = 0; j < SL_ROUND_K; j++) (void)KF(sl_round_k[j]); break; }
#endif
    p->nk = (u32)c->nk;
    p->uniforms = c->user;
    p->ins = cz_malloc((size_t)c->n * sizeof(*p->ins));
    p->k = cz_malloc((size_t)CZ_MAX(c->nk, 1) * sizeof(*p->k));
    p->raw = cz_malloc((size_t)c->n * sizeof(*p->raw));
    if (!p->ins || !p->k || !p->raw) fail_at(c, 0, "out of memory");
    memcpy(p->raw, c->ins, (size_t)c->n * sizeof(*p->raw));
    memcpy(p->ins, c->ins, (size_t)c->n * sizeof(*p->ins));
    memcpy(p->k, c->k, (size_t)c->nk * sizeof(*p->k));
    /* Wide vertex uniforms are addressed directly by the scalar IR.
     * Never pack them into the fixed-size, byte-indexed sketch stream. */
    if (p->uniforms <= SL_MAX_UNIFORMS) sl_lists(p);
}

#if (!__STDC_HOSTED__ && !defined(CZ_USER_LIB)) || defined(SL_CACHE_TEST)
#define SL_CACHE
#include "shader_cache.inc"
#ifdef CZ_SHADER_PACK
#include "shader_pack.inc"
#endif

static sl_prog_t *lookup_shader(const char *src, size_t len, sl_stage_t *stage)
{
#ifdef CZ_SHADER_PACK
    sl_prog_t *p = reuse_shader(src, len, stage);
    if (!p) p = unpack_shader(src, len, stage);
    return p;
#else
    return reuse_shader(src, len, stage);
#endif
}
#endif

static sl_prog_t *compile_ir(const char *src, size_t len, tgl_error_t *err,
                             sl_stage_t *stage, sl_prog_t *root, int forced, bool use_cache);

/* Only normal finite values and +0 use the fast path. Flush-to-zero,
 * signed zero and non-finite comparisons stay on the original shader. */
const sl_prog_t *sl_specialize(const sl_prog_t *p, const u32 *u)
{
    if (!p || !u || !p->nguards || p->nguards > SL_GUARDS) return p;
    unsigned mask = 0;
    for (u32 i = 0; i < p->nguards; i++) {
        const sl_guard_t *g = p->guards + i;
        if (g->slot >= p->uniforms) return p;
        tgl_cell_t a = { .u = u[g->slot] }, b = { .u = g->literal };
        const u32 ax = a.u & 0x7f800000u, bx = b.u & 0x7f800000u;
        if ((!ax && a.u) || (!bx && b.u) || ax == 0x7f800000u || bx == 0x7f800000u) return p;
        if (!g->raw && ax <= 0x0c000000u && bx <= 0x0c000000u && a.u != b.u) return p;
        bool negative = g->raw ? (bool)(a.u >> 31) : g->reverse ? b.f < a.f : a.f < b.f;
        mask |= (u32)negative << i;
    }
    return p->variant[mask] ? p->variant[mask] : p;
}

#ifndef CZ_USER_LIB
/* Compile only bounded texture-heavy programs. Each candidate has its
 * own validated uniform/texture layout. Never compile during a draw. */
static void specialize_textures(sl_prog_t *p, const char *src, size_t len, bool background)
{
    if (!p->nguards || p->lookups < 2 || p->nraw > 512) { p->nguards = 0; return; }
    bool any = false;
    for (u32 mask = 0; mask < (1u << p->nguards); mask++) {
        tgl_error_t ignored;
        sl_prog_t *q = compile_ir(src, len, &ignored, NULL, p, (int)mask, false);
        /* Keep target byte rounding unchanged. It is conditional on at
         * least one live texture in this emitter. */
        if (!q || q->uniforms != p->uniforms || q->nraw > p->nraw ||
            !q->lookups || q->lookups >= p->lookups ||
            !sl_qpu_build(q, &ignored, background) || !q->lookups ||
            q->lookups >= p->lookups || (p->plain && !q->plain)) {
            sl_free(q);
            continue;
        }
        p->variant[mask] = q;
        any = true;
    }
    if (!any) p->nguards = 0;
}

sl_prog_t *sl_compile_qpu(const char *src, size_t len, tgl_error_t *err, bool background)
{
#ifdef SL_CACHE
    sl_prog_t *cached = lookup_shader(src, len, NULL);
    if (cached) { memset(err, 0, sizeof(*err)); return cached; }
#endif
    sl_prog_t *p = compile_ir(src, len, err, NULL, NULL, -1, false);
    if (p && !sl_qpu_build(p, err, background)) { sl_free(p); return NULL; }
    if (p) specialize_textures(p, src, len, background);
#ifdef SL_CACHE
    save_shader(src, len, NULL, p);
#endif
    return p;
}
#endif

sl_prog_t *sl_compile(const char *src, size_t len, tgl_error_t *err)
{
    return sl_compile_stage(src, len, err, NULL);
}

sl_prog_t *sl_cached_stage(const char *src, size_t len, sl_stage_t *stage)
{
#ifdef SL_CACHE
    /* Probe only the in-memory IR. A miss is counted once by the worker,
     * which can also access the optional shader pack on its larger stack. */
    if (stage && find_shader(src, len, stage)) return reuse_shader(src, len, stage);
#endif
    return NULL;
}

sl_prog_t *sl_compile_stage(const char *src, size_t len, tgl_error_t *err, sl_stage_t *stage)
{
    return compile_ir(src, len, err, stage, NULL, -2, true);
}

#ifndef CZ_USER_LIB
sl_prog_t *sl_compile_private_stage(const char *src, size_t len, tgl_error_t *err, sl_stage_t *stage)
{
    return compile_ir(src, len, err, stage, NULL, -2, false);
}
#endif

static sl_prog_t *compile_ir(const char *src, size_t len, tgl_error_t *err,
                             sl_stage_t *stage, sl_prog_t *root, int forced, bool use_cache)
{
#ifndef SL_CACHE
    (void)use_cache;
#endif
    memset(err, 0, sizeof(*err));
    if (stage) {
#ifdef SL_CACHE
        if (use_cache) {
            sl_prog_t *cached = lookup_shader(src, len, stage);
            if (cached) return cached;
        }
#endif
        const bool vertex = stage->vertex;
        memset(stage, 0, sizeof(*stage));
        stage->vertex = vertex;
    }
    sl_t *c = cz_calloc(1, sizeof(*c));
    sl_prog_t *p = cz_calloc(1, sizeof(*p));
    if (c) {
        c->raw = cz_malloc(MAX_TOK * sizeof(tok_t));
        c->tok = cz_malloc(MAX_TOK * sizeof(tok_t));
        c->ins = cz_malloc(MAX_INS * sizeof(sl_ins_t));
        c->save = cz_malloc(SAVE_WORDS * 4);
    }
    volatile bool ok = false;
    if (!c || !p || !c->raw || !c->tok || !c->ins || !c->save) strlcpy(err->msg, "out of memory", sizeof(err->msg));
    else {
        c->err = err;
        c->stage = stage;
        if (forced >= -1) {
            c->guards = root ? root->guards : p->guards;
            c->nguards = root ? &root->nguards : &p->nguards;
            c->forced = forced;
        }
        c->src = src;
        c->loop = -1;
        c->stack = (uintptr_t)__builtin_frame_address(0);
        c->lev[0] = (level_t){ .all = true, .plain = true };
        if (!setjmp(c->jump)) {
            tokenize(c, src, src + len);
            program(c);
            finish(c, p);
            ok = true;
        }
    }
    if (c) { cz_free(c->raw); cz_free(c->tok); cz_free(c->ins); cz_free(c->save); cz_free(c); }
#ifdef SL_CACHE
    if (ok && stage && use_cache) save_shader(src, len, stage, p);
#endif
    if (ok) return p;
    sl_free(p);
    return NULL;
}

void sl_free(sl_prog_t *p)
{
    if (!p) return;
    for (u32 i = 0; i < SL_VARIANTS; i++) sl_free(p->variant[i]);
    cz_free(p->ins);
    cz_free(p->raw);
    cz_free(p->pre);
    cz_free(p->k);
    cz_free(p->code);
    cz_free(p->plain);
    cz_free(p);
}
