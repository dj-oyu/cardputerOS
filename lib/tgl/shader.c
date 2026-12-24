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
 * twice (a "phi"). */
#include "shader.h"
#include <cz/kernel.h>
#include <cz/mem.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_TOK = 24000, MAX_INS = 12000, MAX_SLOT = 1024, MAX_VAR = 256, MAX_LEVEL = 64, MAX_K = 1024, MAX_FUNC = 64,
       MAX_PARAM = 12, MAX_MACRO = 96, MAX_TRIPS = 1024, SAVE_WORDS = 40000, UNROLL = 160, SKIP_FROM = 30 };
enum { T_END, T_ID, T_NUM, T_INT, T_OP };
enum { B_VOID, B_FLOAT, B_INT, B_BOOL };

typedef struct { u8 kind; u16 line, len; const char *s; float f; } tok_t;
typedef struct { u8 base, cols, rows; } type_t;             /* vecN: 1 x N, matN: N x N */
typedef struct {
    type_t t;
    u8  cc;                         /* bool: cc(c[0]) is the value            */
    i16 var;                        /* can be assigned to: v[i] is its slot at[i] */
    u8  at[16];
    i32 c[16];
} val_t;
typedef struct { const char *s; u16 len; bool ro; type_t t; i32 slot, level; } var_t;
/* The pixels a block works on: cc(x), or all. */
typedef struct { i32 x; u8 cc; bool all, plain; } level_t;  /* plain: as many as the block around it */
typedef struct { const char *s; u16 len; bool busy; type_t ret; i32 body; int np; struct { tok_t name; type_t t; u8 io; } p[MAX_PARAM]; } func_t;
typedef struct { const tok_t *name; const tok_t *body; int n, np; bool func, busy; const tok_t *p[MAX_PARAM]; } macro_t;

typedef struct {
    tgl_error_t *err;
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
    i32 calls, flevel, fret, loop;              /* loop: its level, or -1     */
    type_t rtype;
    i32 *save, nsave;
    u32 user;                                   /* floats of uniforms         */
    i32 out;                                    /* the variable of the colour */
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
    c->err->col = 0;
    longjmp(c->jump, 1);
}
#define fail(c, ...) fail_at(c, (c)->tok[(c)->pos].line, __VA_ARGS__)

static bool same(const char *s, int n, const char *name) { return (int)strlen(name) == n && !memcmp(s, name, (size_t)n); }
static bool eq(const tok_t *t, const char *s) { return t->kind != T_END && same(t->s, t->len, s); }
#define PEEK (&c->tok[c->pos])
static void next(sl_t *c)
{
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
    static const char *const multi[] = { "<<=", ">>=", "++", "--", "<=", ">=", "==", "!=", "&&", "||", "^^", "+=", "-=", "*=", "/=", "%=", "<<", ">>" };
    *t = (tok_t){ .kind = T_OP, .line = (u16)line, .len = 1, .s = p };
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
            if (line) k.line = (u16)line;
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

/* Comments, lines, preprocessor. */
static void tokenize(sl_t *c, const char *p, const char *end)
{
    int line = 1, depth = 0, off = 0;           /* off: the #if that excludes  */
    bool fresh = true;                          /* only blanks so far          */
    i32 from = 0;                               /* raw tokens not yet expanded */
#define FLUSH do { expand(c, c->raw + from, c->raw + c->nraw, 0, 0); from = c->nraw; } while (0)
    while (p < end) {
        if (*p == '\n') { line++; p++; fresh = true; continue; }
        if (line > 60000) fail_at(c, line, "the shader is too long");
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
            bool on;
            if (eq(d, "if")) {
                int i = 1;
                const bool inv = i < n && eq(&d[i], "!");
                i += inv;
                if (i < n && eq(&d[i], "defined")) {
                    i += i + 1 < n && eq(&d[i + 1], "(") ? 2 : 1;
                    on = i < n && macro(c, &d[i]);
                } else {
                    const macro_t *m = i < n && d[i].kind == T_ID ? macro(c, &d[i]) : NULL;
                    const tok_t *v = m && m->n == 1 ? m->body : i < n ? &d[i] : NULL;
                    if (!v || (v->kind != T_INT && v->kind != T_ID) || i + 1 != n) fail_at(c, at, "#if: only a number, a name or defined()");
                    on = v->kind == T_INT && v->f != 0;
                }
                on ^= inv;
            } else on = (n > 1 && macro(c, &d[1])) == eq(d, "ifdef");
            if (!on) off = depth;
        } else if (eq(d, "else")) {
            if (!depth) fail_at(c, at, "#else without #if");
            if (off == depth) off = 0;
            else if (!off) off = depth;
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
    c->tok[c->ntok] = (tok_t){ .kind = T_END, .line = (u16)line, .s = "end" };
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

static i32 op2(sl_t *c, u32 op, i32 x, i32 y)
{
    if (x < 0 && y < 0) return kbits(c, sl_alu(op, bits(c, x), bits(c, y)));
    const bool swaps = op != SL_FSUB && op != SL_IADD;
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
#define ADD(x, y) op2(c, SL_FADD, x, y)
#define SUB(x, y) op2(c, SL_FSUB, x, y)
#define MUL(x, y) op2(c, SL_FMUL, x, y)
#define FMIN(x, y) op2(c, SL_FMIN, x, y)
#define FMAX(x, y) op2(c, SL_FMAX, x, y)
#define ABS(x) op2(c, SL_MAXABS, x, x)
#define KF(f) K(c, (float)(f))
#define NEG(x) SUB(KF(0), x)

static i32 sel(sl_t *c, u32 cc, i32 x, i32 y, i32 z)
{
    if (y == z) return y;
    if (x < 0) return sl_cond(cc, bits(c, x)) ? y : z;
    return value(c, SL_SEL, cc, x, y, z);
}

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
static int comps(type_t t) { return t.cols * t.rows; }
static bool type_eq(type_t a, type_t b) { return a.base == b.base && a.cols == b.cols && a.rows == b.rows; }
static const char *tname(type_t t)
{
    static const char *const v[3][5] = { { "", "float", "vec2", "vec3", "vec4" }, { "", "int", "ivec2", "ivec3", "ivec4" }, { "", "bool", "bvec2", "bvec3", "bvec4" } };
    static const char *const m[5] = { "", "", "mat2", "mat3", "mat4" };
    return t.base == B_VOID ? "void" : t.cols > 1 ? m[t.cols] : v[t.base - B_FLOAT][t.rows];
}
static bool type_of(const tok_t *t, type_t *out)
{
    static const struct { const char *n; type_t t; } names[] = {
        { "void", { B_VOID, 0, 0 } }, { "float", { B_FLOAT, 1, 1 } }, { "int", { B_INT, 1, 1 } }, { "uint", { B_INT, 1, 1 } }, { "bool", { B_BOOL, 1, 1 } },
        { "vec2", { B_FLOAT, 1, 2 } }, { "vec3", { B_FLOAT, 1, 3 } }, { "vec4", { B_FLOAT, 1, 4 } },
        { "ivec2", { B_INT, 1, 2 } }, { "ivec3", { B_INT, 1, 3 } }, { "ivec4", { B_INT, 1, 4 } },
        { "mat2", { B_FLOAT, 2, 2 } }, { "mat3", { B_FLOAT, 3, 3 } }, { "mat4", { B_FLOAT, 4, 4 } },
    };
    if (t->kind != T_ID) return false;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(names); i++) if (eq(t, names[i].n)) { *out = names[i].t; return true; }
    return false;
}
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
    for (int i = 0; i < comps(v.t); i++) {
        for (int k = 0; k < i; k++) if (lv->at[k] == lv->at[i]) fail(c, "a component is assigned to twice");
        put(c, q->slot + lv->at[i], q->level, v.c[i]);
    }
}
static i32 declare(sl_t *c, const tok_t *name, type_t t, i32 level, bool ro)
{
    if (c->nvar == MAX_VAR || c->nslot + 16 > MAX_SLOT) fail(c, "too many variables");
    var_t *v = &c->v[c->nvar];
    *v = (var_t){ name ? name->s : "", name ? name->len : 0, ro, t, c->nslot, level };
    for (int i = 0; i < comps(t); i++) c->slot[c->nslot++] = kbits(c, 0);
    return c->nvar++;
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

static u32 cost_of(const sl_ins_t *s)
{
    return s->op == SL_SEL ? 2 : s->op == SL_LOOP || s->op == SL_ENDSKIP || s->op == SL_NOP ? 0 : s->op == SL_ENDLOOP || s->op == SL_SKIP ? 5 : s->op >= SL_RCP && s->op <= SL_LOG2 ? 2 : 1;
}
static u32 cost(const sl_ins_t *s, i32 n)
{
    u64 sum = 0, k = 1, stack[MAX_LEVEL];
    int d = 0;
    for (i32 i = 0; i < n; i++) {
        if (s[i].op == SL_LOOP) { stack[d++] = k; k = CZ_MIN(k * (u64)s[i].c, 1u << 24); }
        sum += k * cost_of(&s[i]);
        if (s[i].op == SL_ENDLOOP) k = stack[--d];
    }
    return (u32)CZ_MIN(sum, 0xffffffffull);
}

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
        if (s->d == x && s->op >= SL_MOV && s->op <= SL_SEL) { if (s->op != SL_MOV && !depth) at = i; break; }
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
    if (k.x < 0 || cost(c->ins + m->n, c->n - m->n) < SKIP_FROM) return;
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
static val_t assignment(sl_t *c);
static val_t call(sl_t *c, i32 f, val_t *a);

static val_t arith(sl_t *c, char op, val_t a, val_t b)
{
    if (a.t.base == B_BOOL || b.t.base == B_BOOL || !a.t.base || !b.t.base) fail(c, "'%c' does not work on %s and %s", op, tname(a.t), tname(b.t));
    const int na = comps(a.t), nb = comps(b.t);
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
       F_TRUNC, F_ROUND, F_FRACT, F_MOD, F_MIN, F_MAX, F_CLAMP, F_MIX, F_STEP, F_SMOOTH, F_RADIANS, F_DEGREES, F_TANH, F_FMA,
       F_LENGTH, F_DISTANCE, F_DOT, F_CROSS, F_NORMALIZE, F_REFLECT, F_REFRACT, F_FACE };
static const struct { const char *name; u8 lo, hi; } builtins[] = {
    [F_SIN] = { "sin", 1, 1 }, [F_COS] = { "cos", 1, 1 }, [F_TAN] = { "tan", 1, 1 }, [F_ASIN] = { "asin", 1, 1 }, [F_ACOS] = { "acos", 1, 1 },
    [F_ATAN] = { "atan", 1, 2 }, [F_POW] = { "pow", 2, 2 }, [F_EXP] = { "exp", 1, 1 }, [F_LOG] = { "log", 1, 1 }, [F_EXP2] = { "exp2", 1, 1 },
    [F_LOG2] = { "log2", 1, 1 }, [F_SQRT] = { "sqrt", 1, 1 }, [F_RSQ] = { "inversesqrt", 1, 1 }, [F_ABS] = { "abs", 1, 1 }, [F_SIGN] = { "sign", 1, 1 },
    [F_FLOOR] = { "floor", 1, 1 }, [F_CEIL] = { "ceil", 1, 1 }, [F_TRUNC] = { "trunc", 1, 1 }, [F_ROUND] = { "round", 1, 1 }, [F_FRACT] = { "fract", 1, 1 },
    [F_MOD] = { "mod", 2, 2 }, [F_MIN] = { "min", 2, 2 }, [F_MAX] = { "max", 2, 2 }, [F_CLAMP] = { "clamp", 3, 3 }, [F_MIX] = { "mix", 3, 3 },
    [F_STEP] = { "step", 2, 2 }, [F_SMOOTH] = { "smoothstep", 3, 3 }, [F_RADIANS] = { "radians", 1, 1 }, [F_DEGREES] = { "degrees", 1, 1 },
    [F_TANH] = { "tanh", 1, 1 }, [F_FMA] = { "fma", 3, 3 },
    [F_LENGTH] = { "length", 1, 1 }, [F_DISTANCE] = { "distance", 2, 2 }, [F_DOT] = { "dot", 2, 2 }, [F_CROSS] = { "cross", 2, 2 },
    [F_NORMALIZE] = { "normalize", 1, 1 }, [F_REFLECT] = { "reflect", 2, 2 }, [F_REFRACT] = { "refract", 3, 3 }, [F_FACE] = { "faceforward", 3, 3 },
};

static i32 each(sl_t *c, u32 f, i32 x, i32 y, i32 z)
{
    switch (f) {
    case F_SIN: return sin1(c, x, 0);
    case F_COS: return sin1(c, x, .25f);
    case F_TAN: return div1(c, sin1(c, x, 0), sin1(c, x, .25f));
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
    case F_SMOOTH: { const i32 t = FMIN(FMAX(div1(c, SUB(z, x), SUB(y, x)), KF(0)), KF(1)); return MUL(MUL(t, t), SUB(KF(3), MUL(t, KF(2)))); }
    case F_RADIANS: return MUL(x, KF(0.01745329252f));
    case F_DEGREES: return MUL(x, KF(57.295779513f));
    case F_TANH: {              /* 1 - 2 / (e^2x + 1), no further than +-12    */
        const i32 e = op1(c, SL_EXP2, MUL(FMIN(FMAX(x, KF(-12)), KF(12)), KF(2.88539008f)));
        return SUB(KF(1), MUL(KF(2), op1(c, SL_RCP, ADD(e, KF(1)))));
    }
    default: return ADD(MUL(x, y), z);
    }
}

static val_t builtin(sl_t *c, u32 f, val_t *a, int n)
{
    const char *name = builtins[f].name;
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
    if (a->t.base == B_BOOL) return sel(c, a->cc, x, KF(1), KF(0));
    if (want_t.base == B_INT && a->t.base == B_FLOAT) x = trunc1(c, x);
    return x;
}
static val_t construct(sl_t *c, type_t t, val_t *a, int n)
{
    val_t r = val(t);
    if (t.base == B_VOID) fail(c, "void is not a value");
    if (!n) fail(c, "%s() needs a value", tname(t));
    if (t.base == B_BOOL) {
        if (n != 1 || comps(a[0].t) != 1) fail(c, "bool() takes one number");
        if (a[0].t.base == B_BOOL) return a[0];
        const mask_t z = equal(c, a[0].c[0], KF(0));
        return truth(mnot(z));
    }
    const int need = comps(t);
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
        if (a[j].t.base == B_VOID) fail(c, "void is not a value");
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

static val_t named_with(sl_t *c, val_t *a)
{
    const tok_t *t = PEEK;
    type_t ty;
    if (type_of(t, &ty)) {
        next(c);
        if (is(c, "[")) fail(c, "arrays are not available");
        const int n = arguments(c, a);
        return construct(c, ty, a, n);
    }
    if (eq(t, "true") || eq(t, "false")) { next(c); return truth((mask_t){ kbits(c, eq(t, "true") ? ~0u : 0), SL_ZC }); }
    if (!eq(t + 1, "(")) {
        const i32 i = find_var(c, t);
        if (i < 0) {
            if (eq(t, "iMouse") || eq(t, "iDate") || eq(t, "iChannel0")) fail(c, "%.*s is not available; there are iTime, iResolution and iFrame", t->len, t->s);
            fail(c, "%.*s is not declared", t->len, t->s);
        }
        next(c);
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
    if (found) fail(c, "%.*s() does not take these arguments", t->len, t->s);
    for (u32 i = 0; i < CZ_ARRAY_SIZE(builtins); i++) if (eq(t, builtins[i].name)) {
        if (n < builtins[i].lo || n > builtins[i].hi) fail(c, "%s() takes %d arguments", builtins[i].name, builtins[i].lo);
        return builtin(c, i, a, n);
    }
    if (t->len >= 7 && !memcmp(t->s, "texture", 7)) fail(c, "a shader has no textures: compute the pattern");
    if (eq(t, "dFdx") || eq(t, "dFdy") || eq(t, "fwidth")) fail(c, "%.*s is not available: use 1.0 / iResolution.y as the size of a pixel", t->len, t->s);
    fail(c, "there is no function %.*s", t->len, t->s);
}

static val_t named(sl_t *c)
{
    if (c->nargs + 16 + MAX_PARAM > (i32)CZ_ARRAY_SIZE(c->args)) fail(c, "calls are nested too deep");
    c->nargs += 16;
    const val_t v = named_with(c, &c->args[c->nargs - 16]);
    c->nargs -= 16;
    return v;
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
        if (v.t.base == B_BOOL || !v.t.base) fail(c, "'-' does not work on %s", tname(v.t));
        if (*t->s == '-') for (int i = 0; i < comps(v.t); i++) v.c[i] = NEG(v.c[i]);
    } else if (take(c, "!")) {
        v = unary(c);
        v = truth(mnot(mask_of(c, &v)));
    } else if (is(c, "++") || is(c, "--")) {
        next(c);
        val_t lv = unary(c), one = scalar(KF(1));
        one.t.base = lv.t.base == B_INT ? B_INT : B_FLOAT;
        v = arith(c, *t->s, lv, one);
        assign(c, &lv, v);
        v.var = -1;
    } else {
        if (take(c, "(")) { v = expr(c); want(c, ")"); v.var = -1; }
        else if (t->kind == T_NUM || t->kind == T_INT) { next(c); v = scalar(K(c, t->f)); if (t->kind == T_INT) v.t = t_int; }
        else if (t->kind == T_ID) v = named(c);
        else fail(c, "a value expected before '%.*s'", t->kind == T_END ? 3 : t->len, t->s);
        for (;;) {
            if (take(c, ".")) {
                static const char sets[3][5] = { "xyzw", "rgba", "stpq" };
                const tok_t *s = PEEK;
                val_t r = val((type_t){ v.t.base, 1, (u8)s->len });
                r.var = v.var;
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
                const val_t x = expr(c);
                want(c, "]");
                const bool mat = v.t.cols > 1;
                const int most = mat ? v.t.cols : v.t.rows, n = mat ? v.t.rows : 1;
                if (comps(x.t) != 1 || x.c[0] >= 0) fail(c, "the index must be a constant");
                const float at = num(c, x.c[0]);
                if (most < 2 || !(at >= 0 && at < (float)most)) fail(c, "the index is outside %s", tname(v.t));
                val_t r = val((type_t){ v.t.base, 1, (u8)n });
                r.var = v.var;
                for (int i = 0; i < n; i++) { r.c[i] = v.c[(int)at * n + i]; r.at[i] = v.at[(int)at * n + i]; }
                v = r;
            } else if (is(c, "++") || is(c, "--")) {
                val_t one = scalar(KF(1));
                one.t.base = v.t.base == B_INT ? B_INT : B_FLOAT;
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
    static const struct { const char *s; int p; } ops[] = { { "||", 1 }, { "^^", 2 }, { "&&", 3 }, { "==", 4 }, { "!=", 4 }, { "<", 5 }, { ">", 5 }, { "<=", 5 }, { ">=", 5 },
                                                           { "+", 6 }, { "-", 6 }, { "*", 7 }, { "/", 7 }, { "%", 7 } };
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
        if (!p || p < least) {
            if (t->kind == T_OP && (eq(t, "&") || eq(t, "|") || eq(t, "^") || eq(t, "<<") || eq(t, ">>"))) fail(c, "there are no operations on bits");
            return a;
        }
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
        if (p >= 6) { a = arith(c, *t->s, a, b); continue; }
        if (p == 5) {
            if (comps(a.t) != 1 || comps(b.t) != 1 || a.t.base == B_BOOL || b.t.base == B_BOOL) fail(c, "'%.*s' compares two numbers, not %s and %s", t->len, t->s, tname(a.t), tname(b.t));
            const i32 x = a.c[0], y = b.c[0];
            mask_t m = *t->s == '<' ? (t->len == 1 ? less(c, x, y) : mnot(less(c, y, x))) : t->len == 1 ? less(c, y, x) : mnot(less(c, x, y));
            a = truth(m);
            continue;
        }
        mask_t m;
        if (a.t.base == B_BOOL && b.t.base == B_BOOL) m = (mask_t){ op2(c, SL_XOR, whole(c, mask_of(c, &a)), whole(c, mask_of(c, &b))), SL_ZS };
        else {
            if (!a.t.base || a.t.base == B_BOOL || b.t.base == B_BOOL || a.t.cols != b.t.cols || a.t.rows != b.t.rows)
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
        if (x.t.base == B_BOOL) { x.c[0] = whole(c, mask_of(c, &x)); y.c[0] = whole(c, mask_of(c, &y)); }
        if (!x.t.base) fail(c, "void is not a value");
        for (int i = 0; i < comps(x.t); i++) a.c[i] = sel(c, m.cc, m.x, x.c[i], y.c[i]);
    } else if (take(c, "=")) {
        const val_t v = assignment(c);
        assign(c, &a, v);
        a = v;
        a.var = -1;
    } else if (t->kind == T_OP && t->len == 2 && t->s[1] == '=' && strchr("+-*/%", *t->s)) {
        next(c);
        const val_t v = assignment(c);
        val_t r = arith(c, *t->s, a, v);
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
        const i32 v = declare(c, &f->p[i].name, f->p[i].t, c->level, false);
        if (f->p[i].io != 2) set_var(c, v, a[i]);       /* in, inout           */
    }
    c->calls++;
    c->fbase = ret + 1;
    c->flevel = c->level;
    c->fret = ret;
    c->rtype = f->ret;
    c->loop = -1;
    c->pos = f->body;
    statement(c);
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
    while (!take(c, "}")) {
        if (PEEK->kind == T_END) fail(c, "'}' is missing");
        statement(c);
    }
    c->nvar = nvar;
    c->nslot = nslot;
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

static void declaration(sl_t *c, type_t t, bool ro)
{
    if (!t.base) fail(c, "a variable cannot be void");
    do {
        const tok_t *name = PEEK;
        if (name->kind != T_ID) fail(c, "a name expected before '%.*s'", name->len, name->s);
        next(c);
        if (is(c, "[")) fail(c, "arrays are not available: use a function with if, or vec4 and mat4");
        val_t v = val(t);
        const bool set = take(c, "=");
        if (set) v = assignment(c);
        else if (ro) fail(c, "a const needs a value");
        const i32 at = declare(c, name, t, c->level, ro);
        if (set) set_var(c, at, v);
    } while (take(c, ","));
    want(c, ";");
}

static bool qualifiers(sl_t *c, bool *ro)       /* const, precision            */
{
    bool any = false;
    for (;; any = true) {
        if (take(c, "const")) *ro = true;
        else if (!take(c, "highp") && !take(c, "mediump") && !take(c, "lowp")) return any;
    }
}

static void body_of(sl_t *c, i32 pos)           /* one round of a loop         */
{
    c->pos = pos;
    enter(c, NULL);
    const i32 nvar = c->nvar, nslot = c->nslot;
    statement(c);
    c->nvar = nvar;
    c->nslot = nslot;
    leave(c);
}

static void for_loop(sl_t *c)
{
    static const char *const how = "for needs the form: for (int i = 0; i < 20; i++), with constants";
    const i32 nvar0 = c->nvar, nslot0 = c->nslot, outer = c->loop;
    want(c, "(");
    type_t t;
    if (!type_of(PEEK, &t) || comps(t) != 1 || t.base == B_BOOL) fail(c, "%s", how);
    next(c);
    enter(c, NULL);
    const i32 L = c->level, var = c->nvar;
    declaration(c, t, false);
    if (c->nvar != var + 1) fail(c, "%s", how);
    const i32 iv_at = c->v[var].slot, cond = c->pos;
    if (c->slot[iv_at] >= 0) fail(c, "%s", how);

    /* its rounds, by doing only the head */
    float first = num(c, c->slot[iv_at]), second = first, last = first;
    i32 step = 0, body = 0, rounds = 0;
    const i32 nk = c->nk;
    bool even = true;                           /* the same step every time    */
    past(c, "(", ";");
    step = c->pos;
    past(c, "(", ")");
    body = c->pos;
    for (;; rounds++) {
        c->pos = cond;
        const val_t v = expr(c);
        if (!type_eq(v.t, t_bool) || v.c[0] >= 0) fail_at(c, c->tok[cond].line, "%s", how);
        if (!sl_cond(v.cc, bits(c, v.c[0]))) break;
        if (rounds == MAX_TRIPS) fail_at(c, c->tok[cond].line, "more than %d rounds: an endless loop?", MAX_TRIPS);
        c->pos = step;
        if (!is(c, ")")) (void)expr(c);
        const i32 x = c->slot[iv_at];
        if (x >= 0) fail_at(c, c->tok[cond].line, "%s", how);
        const float f = num(c, x);
        if (!rounds) second = f;
        else if (fabsf(f - (last + (second - first))) > 1e-3f * fabsf(second - first)) even = false;
        last = f;
        c->nk = nk;                             /* the constants of one round at a time */
        c->slot[iv_at] = K(c, f);
    }
    if (!even) fail_at(c, c->tok[cond].line, "the loop variable must change by the same amount each time");
    c->nk = nk;
    c->slot[iv_at] = K(c, first);
    c->v[var].ro = true;
    c->loop = L;

    /* once for nothing: how long is it, and what does it change? */
    const mark_t m = mark(c);
    u8 *was = (u8 *)(c->save + c->nsave);
    const i32 room = (m.nslot + 3) / 4;
    if (c->nsave + room > SAVE_WORDS) fail(c, "blocks are nested too deep");
    memcpy(was, c->touched, (size_t)m.nslot);
    c->nsave += room;
    memset(c->touched, 0, (size_t)m.nslot);
    u8 cuts[MAX_LEVEL];
    memcpy(cuts, c->cut, sizeof(cuts));
    memset(c->cut, 0, sizeof(c->cut));
    body_of(c, body);
    const i32 after = c->pos, size = c->n - m.n;
    rewind_to(c, &m);

    if (rounds == 1 || (i64)size * rounds <= UNROLL) {
        for (i32 i = 0; i < m.nslot; i++) c->touched[i] |= was[i];
        for (i32 i = 0; i < L; i++) c->cut[i] |= cuts[i];
        float at = first;
        for (i32 i = 0; i < rounds; i++) {
            c->slot[iv_at] = K(c, at);
            body_of(c, body);
            at += second - first;
        }
    } else if (rounds > 1) {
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
        const i32 iv = c->nv++, left = c->nv++;
        add(c, SL_MOV, 0, iv, K(c, first), 0, 0);
        add(c, SL_MOV, 0, left, kbits(c, (u32)rounds), 0, 0);
        c->slot[iv_at] = iv;
        const i32 start = c->n;
        add(c, SL_LOOP, 0, -1, 0, 0, rounds);
        body_of(c, body);
        i32 iv2 = value(c, SL_FADD, 0, iv, K(c, second - first), 0), left2 = value(c, SL_IADD, 0, left, kbits(c, ~0u), 0);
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
        const mask_t m = mask_of(c, &v);
        want(c, ")");
        branch(c, m);
        if (take(c, "else")) branch(c, mnot(m));
    } else if (take(c, "for")) for_loop(c);
    else if (is(c, "while") || is(c, "do")) fail(c, "no %.*s: use for (int i = 0; i < 64; i++) with break", t->len, t->s);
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
    } else if (is(c, "discard")) fail(c, "no discard: every pixel gets a colour, use that of the background");
    else if (is(c, "struct")) fail(c, "structs are not available: use separate variables");
    else if (is(c, "switch")) fail(c, "switch is not available: use if");
    else {
        const bool q = qualifiers(c, &ro);
        if (type_of(PEEK, &ty) && !eq(PEEK + 1, "(")) { next(c); declaration(c, ty, ro); }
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
        if (!type_of(PEEK, &f.p[f.np].t) || !f.p[f.np].t.base) fail(c, "a type expected before '%.*s'", PEEK->len, PEEK->s);
        next(c);
        static const tok_t nameless = { .kind = T_ID, .s = "", .len = 0 };
        f.p[f.np].name = PEEK->kind == T_ID ? *PEEK : nameless;
        if (PEEK->kind == T_ID) next(c);
        if (is(c, "[")) fail(c, "arrays are not available");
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

static void program(sl_t *c)
{
    const val_t at = input(c, SL_VARY, 0, (type_t){ B_FLOAT, 1, 2 });
    val_t v = input(c, SL_UNIF, SL_U_W, (type_t){ B_FLOAT, 1, 2 });
    v.t.rows = 3;
    v.c[2] = KF(1);
    builtin_var(c, "iResolution", v);
    builtin_var(c, "iTime", input(c, SL_UNIF, SL_U_TIME, t_float));
    builtin_var(c, "iFrame", input(c, SL_UNIF, SL_U_FRAME, t_int));
    /* the uniforms come first, wherever they are declared */
    for (i32 i = 0; i < c->ntok; i++) if (eq(&c->tok[i], "uniform")) {
        c->pos = i + 1;
        bool ro = true;
        type_t t;
        qualifiers(c, &ro);
        if (!type_of(PEEK, &t) || !t.base || t.base == B_BOOL) {
            if (PEEK->len >= 7 && !memcmp(PEEK->s, "sampler", 7)) fail(c, "a shader has no textures: compute the pattern");
            fail(c, "a uniform is float, int, vec2..4 or mat2..4");
        }
        do {
            next(c);
            const tok_t *name = PEEK;
            if (name->kind != T_ID) fail(c, "a name expected before '%.*s'", name->len, name->s);
            next(c);
            if (is(c, "[")) fail(c, "arrays are not available: use vec4 or mat4");
            if (find_var(c, name) >= 0) {       /* a built-in one, as on Shadertoy */
                if (find_var(c, name) > 2) fail(c, "%.*s is declared twice", name->len, name->s);
                continue;
            }
            if (c->user + (u32)comps(t) > SL_MAX_UNIFORMS) fail(c, "more than %d floats of uniforms", SL_MAX_UNIFORMS);
            const val_t u = input(c, SL_UNIF, c->user, t);
            c->user += (u32)comps(t);
            set_var(c, declare(c, name, t, 0, true), u);
        } while (is(c, ","));
        if (!is(c, ";")) fail(c, "';' expected before '%.*s'", PEEK->len, PEEK->s);
    }
    /* the V3D interpolates the coordinates only roughly (run 63): the pixel's number is exact */
    v = val((type_t){ B_FLOAT, 1, 4 });
    const i32 xy[2] = { op2(c, SL_FADD, trunc1(c, at.c[0]), KF(.5f)), op2(c, SL_FADD, trunc1(c, at.c[1]), KF(.5f)) };
    v.c[0] = xy[0]; v.c[1] = xy[1];
    v.c[2] = KF(.5f); v.c[3] = KF(1);
    builtin_var(c, "gl_FragCoord", v);
    c->nglobal = c->nvar;
    static const tok_t frag = { .kind = T_ID, .s = "gl_FragColor", .len = 12 };
    const type_t vec4 = { B_FLOAT, 1, 4 };
    c->out = declare(c, &frag, vec4, 0, false);
    c->nglobal = c->nvar;
    c->pos = 0;
    while (PEEK->kind != T_END) {
        bool ro = false;
        type_t t;
        if (take(c, ";")) continue;
        if (take(c, "uniform")) { while (!take(c, ";")) next(c); continue; }
        if (take(c, "precision")) { while (PEEK->kind != T_END && !take(c, ";")) next(c); continue; }
        if (take(c, "layout")) { want(c, "("); past(c, "(", ")"); continue; }
        if (is(c, "varying") || is(c, "in") || is(c, "attribute")) fail(c, "nothing comes from a vertex shader: use gl_FragCoord.xy / iResolution.xy");
        if (is(c, "struct")) fail(c, "structs are not available: use separate variables");
        const bool out = take(c, "out");
        qualifiers(c, &ro);
        if (!type_of(PEEK, &t)) fail(c, "a type expected before '%.*s'", PEEK->len, PEEK->s);
        next(c);
        const tok_t *name = PEEK;
        if (name->kind == T_ID && eq(name + 1, "(")) { next(c); next(c); function(c, t, name); continue; }
        if (out) {
            if (name->kind != T_ID || t.base != B_FLOAT || t.cols != 1 || t.rows < 3) fail(c, "the output is a vec4");
            next(c);
            want(c, ";");
            c->out = declare(c, name, t, 0, false);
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
    if (entry < 0 || c->f[entry].body < 0) fail(c, "void main() with gl_FragColor, or void mainImage(out vec4 color, in vec2 at), is missing");
    val_t a[MAX_PARAM];
    if (toy) {
        const func_t *f = &c->f[entry];
        const type_t vec2 = { B_FLOAT, 1, 2 };
        if (f->np != 2 || !f->p[0].io || !type_eq(f->p[0].t, vec4) || !type_eq(f->p[1].t, vec2)) fail(c, "mainImage is void mainImage(out vec4 color, in vec2 at)");
        a[0] = read_var(c, c->out);
        a[1] = val(vec2);
        a[1].c[0] = xy[0]; a[1].c[1] = xy[1];
    }
    (void)call(c, entry, a);
    const val_t r = read_var(c, c->out);
    add(c, SL_COLOR, 0, -1, r.c[0], r.c[1], r.c[2]);
}

/* ---- what is left at the end ------------------------------------------------------------------------ */
static int reads(const sl_ins_t *s, i32 r[3])
{
    r[0] = s->a; r[1] = s->b; r[2] = s->c;
    switch (s->op) {
    case SL_NOP: case SL_UNIF: case SL_VARY: case SL_LOOP: case SL_ENDSKIP: return 0;
    case SL_MOV: case SL_FTOI: case SL_ITOF: case SL_RCP: case SL_RSQ: case SL_EXP2: case SL_LOG2: case SL_ENDLOOP: case SL_SKIP: return 1;
    case SL_SEL: case SL_COLOR: return 3;
    default: return 2;
    }
}

static void sweep(sl_t *c)                      /* operations nobody needs     */
{
    u8 *live = cz_calloc((size_t)c->nv + (size_t)c->n + 1, 1), *keep = live ? live + c->nv : NULL;
    if (!live) fail(c, "out of memory");
    for (bool more = true; more;) {
        more = false;
        i32 open[MAX_LEVEL], d = 0;             /* the ends of the regions     */
        bool used[MAX_LEVEL];
        for (i32 i = c->n - 1; i >= 0; i--) {
            const sl_ins_t *s = &c->ins[i];
            bool on = keep[i] || s->op == SL_COLOR || s->op == SL_VARY || (s->d >= 0 && live[s->d]);
            if (s->op == SL_ENDLOOP || s->op == SL_ENDSKIP) {
                open[d] = i;
                used[d++] = keep[i];
            } else if (s->op == SL_LOOP || s->op == SL_SKIP) {
                on = used[--d];
                if (on && !keep[open[d]]) { keep[open[d]] = 1; more = true; }
                if (on && d) used[d - 1] = true;
            } else if (on && d) used[d - 1] = true;
            if (!on || keep[i] == 2) continue;
            keep[i] = 2;
            more = true;
        }
        for (i32 i = 0; i < c->n; i++) if (keep[i]) {
            i32 r[3];
            for (int k = 0, m = reads(&c->ins[i], r); k < m; k++) if (r[k] >= 0 && !live[r[k]]) { live[r[k]] = 1; more = true; }
        }
    }
    i32 n = 0;
    for (i32 i = 0; i < c->n; i++) if (keep[i]) c->ins[n++] = c->ins[i];
    c->n = n;
    cz_free(live);
}

static void finish(sl_t *c, sl_prog_t *p)
{
    sweep(c);
    i32 open[MAX_LEVEL], d = 0;                 /* the two ends know each other */
    for (i32 i = 0; i < c->n; i++) {
        sl_ins_t *s = &c->ins[i];
        if (s->op == SL_LOOP || s->op == SL_SKIP) open[d++] = i;
        if (s->op == SL_ENDLOOP || s->op == SL_ENDSKIP) { s->b = open[--d]; c->ins[s->b].b = i; }
    }
    for (i32 i = 0; i < c->n; i++) if (c->ins[i].op == SL_UNIF) p->input[p->inputs++] = (u8)c->ins[i].a;
    p->cost = cost(c->ins, c->n);
    if (p->cost > SL_MAX_COST) fail_at(c, 0, "too slow: up to %u instructions for a pixel, %u are allowed; fewer loop rounds", (unsigned)p->cost, SL_MAX_COST);
    p->n = (u32)c->n;
    p->nv = (u32)c->nv;
    p->nk = (u32)c->nk;
    p->uniforms = c->user;
    p->ins = cz_malloc((size_t)c->n * sizeof(*p->ins));
    p->k = cz_malloc((size_t)CZ_MAX(c->nk, 1) * sizeof(*p->k));
    if (!p->ins || !p->k) fail_at(c, 0, "out of memory");
    memcpy(p->ins, c->ins, (size_t)c->n * sizeof(*p->ins));
    memcpy(p->k, c->k, (size_t)c->nk * sizeof(*p->k));
}

sl_prog_t *sl_compile(const char *src, size_t len, tgl_error_t *err)
{
    memset(err, 0, sizeof(*err));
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
    if (ok) return p;
    sl_free(p);
    return NULL;
}

void sl_free(sl_prog_t *p)
{
    if (!p) return;
    cz_free(p->ins);
    cz_free(p->k);
    cz_free(p->code);
    cz_free(p);
}
