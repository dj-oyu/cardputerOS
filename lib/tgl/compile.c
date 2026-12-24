/* TinyGL sketches: a one-pass compiler from a C subset to stack code.
 *
 * Expressions are described by val_t: a constant, a variable or an address
 * that is already on the operand stack.  Code for a load is only emitted when
 * the value is needed, so constants fold and an lvalue can still be stored to.
 * Any error leaves through longjmp; everything lives in one arena. */
#include "tgl_priv.h"
#include <cz/mem.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- types ------------------------------------------------------------------ */
enum { T_VOID, T_BOOL, T_I8, T_U8, T_I16, T_U16, T_I32, T_U32, T_F32, T_PTR, T_ARRAY, T_STRUCT };
typedef struct type type_t;
typedef struct field { struct field *next; const char *name; int len; type_t *type; u32 off; } field_t;
struct type {
    int kind;
    u32 size, align, count;
    type_t *base;
    field_t *fields;
    const char *tag; int tag_len;
    bool complete;
    type_t *next;                       /* struct tags                       */
};
static type_t t_void = {.kind=T_VOID, .size=1, .align=1}, t_bool = {.kind=T_BOOL, .size=1, .align=1},
    t_i8 = {.kind=T_I8, .size=1, .align=1}, t_u8 = {.kind=T_U8, .size=1, .align=1},
    t_i16 = {.kind=T_I16, .size=2, .align=2}, t_u16 = {.kind=T_U16, .size=2, .align=2},
    t_int = {.kind=T_I32, .size=4, .align=4}, t_uint = {.kind=T_U32, .size=4, .align=4},
    t_float = {.kind=T_F32, .size=4, .align=4};

/* ---- tokens ------------------------------------------------------------------ */
enum { K_EOF, K_ID, K_NUM, K_FNUM, K_STR, K_PUNCT };
typedef struct {
    int kind, line, col, len;
    const char *s;
    u32 u;                              /* K_NUM value, K_PUNCT: characters   */
    float f;
    bool uns;
} token_t;
#define P1(a)       ((u32)(u8)(a))
#define P2(a, b)    (P1(a) | P1(b) << 8)
#define P3(a, b, c) (P2(a, b) | P1(c) << 16)

typedef struct macro { struct macro *next; const char *name; int len; const char *body, *end; bool busy; } macro_t;
#define MACRO_DEPTH 16
typedef struct {
    const char *p, *end, *bol;
    int line;
    int depth;
    struct { const char *p, *end; macro_t *m; } up[MACRO_DEPTH];
    int mline, mcol;                    /* where the outermost macro is used  */
} lexer_t;

/* ---- compiler state ------------------------------------------------------------ */
enum { S_VAR, S_FUNC, S_TYPEDEF, S_ENUM };
typedef struct sym {
    struct sym *next;
    const char *name; int len, kind;
    type_t *type;                       /* function: the return type          */
    bool global, defined;
    i32 off;                            /* address, frame offset, enum value, function index */
    type_t **params; int nparams;
    int line, col;
} sym_t;
enum { V_CONST, V_LOCAL, V_GLOBAL, V_MEM, V_RV };
typedef struct { int kind; type_t *type; tgl_cell_t c; i32 off; } val_t;
typedef struct chunk { struct chunk *next; } chunk_t;
typedef struct patch { struct patch *next; u32 at; } patch_t;
typedef struct swcase { struct swcase *next; i32 value; u32 at; } case_t;

typedef struct {
    jmp_buf jump;
    tgl_error_t *err;
    chunk_t *chunks; u8 *arena; u32 room;
    lexer_t lx;
    token_t t;
    macro_t *macros;
    sym_t *syms;
    type_t *tags;
    tgl_prog_t *p;
    u32 cap_code, cap_data, cap_funcs;
    u32 label;                          /* no peephole across this position   */
    u32 last, prev;                     /* the two newest instructions        */
    int depth;                          /* operand stack now                  */
    int nest;
    /* the function being compiled */
    sym_t *func;
    int fi;
    u32 frame;
    patch_t **brk, **cont;
    case_t **cases; i32 *dflt;
} cc_t;

static CZ_NORETURN void fail_at(cc_t *c, int line, int col, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    c->err->line = line;
    c->err->col = col;
    vsnprintf(c->err->msg, sizeof(c->err->msg), fmt, ap);
    va_end(ap);
    longjmp(c->jump, 1);
}
#define fail(c, ...) fail_at(c, (c)->t.line, (c)->t.col, __VA_ARGS__)

static void *arena(cc_t *c, u32 n)
{
    n = (n + 15u) & ~15u;
    if (n > c->room) {
        const u32 size = CZ_MAX(n, 16384u);
        chunk_t *k = cz_malloc(16u + size);
        if (!k) fail(c, "out of memory");
        k->next = c->chunks;
        c->chunks = k;
        c->arena = (u8 *)k + 16;
        c->room = size;
    }
    void *p = c->arena;
    c->arena += n;
    c->room -= n;
    memset(p, 0, n);
    return p;
}

static void grow(cc_t *c, void **p, u32 *cap, u32 need, u32 item)
{
    if (need <= *cap) return;
    u32 n = CZ_MAX(*cap * 2u, CZ_MAX(need, 256u));
    void *q = cz_realloc(*p, (size_t)n * item);
    if (!q) fail(c, "out of memory");
    *p = q;
    *cap = n;
}

/* ---- lexer ------------------------------------------------------------------- */
static bool id0(int ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; }
static bool digit(int ch) { return ch >= '0' && ch <= '9'; }
static bool same(const char *a, int n, const char *b, int m) { return n == m && !memcmp(a, b, (size_t)n); }

static void where(cc_t *c, const char *p, int *line, int *col)
{
    lexer_t *l = &c->lx;
    *line = l->depth ? l->mline : l->line;
    *col = l->depth ? l->mcol : (int)(p - l->bol) + 1;
}

static CZ_NORETURN void lex_fail(cc_t *c, const char *p, const char *msg)
{
    int line, col;
    where(c, p, &line, &col);
    fail_at(c, line, col, "%s", msg);
}

/* Skip blanks and comments. stop: do not pass the end of the line. */
static void blanks(cc_t *c, bool stop)
{
    lexer_t *l = &c->lx;
    while (l->p < l->end) {
        const char *p = l->p;
        if (*p == '\n') {
            if (stop) return;
            l->p++;
            if (!l->depth) { l->line++; l->bol = l->p; }
        } else if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f') {
            l->p++;
        } else if (*p == '\\' && p + 1 < l->end && (p[1] == '\n' || (p[1] == '\r' && p + 2 < l->end && p[2] == '\n'))) {
            l->p += p[1] == '\n' ? 2 : 3;
            if (!l->depth) { l->line++; l->bol = l->p; }
        } else if (*p == '/' && p + 1 < l->end && p[1] == '/') {
            while (l->p < l->end && *l->p != '\n') l->p++;
        } else if (*p == '/' && p + 1 < l->end && p[1] == '*') {
            l->p += 2;
            for (;;) {
                if (l->p + 1 >= l->end) lex_fail(c, p, "comment is not closed");
                if (l->p[0] == '*' && l->p[1] == '/') break;
                if (*l->p++ == '\n' && !l->depth) { l->line++; l->bol = l->p; }
            }
            l->p += 2;
        } else return;
    }
}

static void directive(cc_t *c)
{
    lexer_t *l = &c->lx;
    const char *hash = l->p++;
    blanks(c, true);
    const char *w = l->p;
    while (l->p < l->end && id0(*l->p)) l->p++;
    const int n = (int)(l->p - w);
    if (same(w, n, "define", 6)) {
        blanks(c, true);
        macro_t *m = arena(c, sizeof(*m));
        m->name = l->p;
        while (l->p < l->end && (id0(*l->p) || digit(*l->p))) l->p++;
        m->len = (int)(l->p - m->name);
        if (!m->len || digit(*m->name)) lex_fail(c, hash, "#define needs a name");
        if (l->p < l->end && *l->p == '(')
            lex_fail(c, hash, "macros with parameters are not supported; write a function");
        m->body = l->p;
        for (;;) {                      /* to the end of the line, comments skipped */
            blanks(c, true);
            if (l->p >= l->end || *l->p == '\n') break;
            if (*l->p == '"' || *l->p == '\'') {
                const char q = *l->p++;
                while (l->p < l->end && *l->p != q && *l->p != '\n') l->p += *l->p == '\\' && l->p + 1 < l->end ? 2 : 1;
                if (l->p < l->end && *l->p == q) l->p++;
            } else l->p++;
        }
        m->end = l->p;
        m->next = c->macros;
        c->macros = m;
    } else if (same(w, n, "include", 7) || same(w, n, "pragma", 6) || !n) {
        /* everything a sketch can call is built in */
        while (l->p < l->end && *l->p != '\n') l->p++;
    } else {
        lex_fail(c, hash, "only #define NAME value and #include are supported");
    }
}

static int escape(cc_t *c)
{
    lexer_t *l = &c->lx;
    if (l->p >= l->end) lex_fail(c, l->p, "unexpected end of file");
    int ch = (u8)*l->p++;
    if (ch != '\\') return ch;
    if (l->p >= l->end) lex_fail(c, l->p, "unexpected end of file");
    ch = (u8)*l->p++;
    switch (ch) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '0': return 0;
    case '\\': case '\'': case '"': return ch;
    case 'x': {
        int v = 0, n = 0;
        while (l->p < l->end && n < 2) {
            const int h = *l->p | 32;
            if (digit(*l->p)) v = v * 16 + *l->p - '0';
            else if (h >= 'a' && h <= 'f') v = v * 16 + h - 'a' + 10;
            else break;
            l->p++;
            n++;
        }
        if (n) return v;
    } /* fall through */
    default: lex_fail(c, l->p - 1, "unknown escape sequence");
    }
}

static void number(cc_t *c)
{
    lexer_t *l = &c->lx;
    token_t *t = &c->t;
    char buf[64];
    int n = 0;
    bool real = false;
    const char *s = l->p;
    const bool hex = *s == '0' && s + 1 < l->end && (s[1] | 32) == 'x';
    while (l->p < l->end) {
        const int ch = *l->p;
        if (!hex && (ch == '.' || (ch | 32) == 'e')) real = true;
        else if (!hex && (ch == '+' || ch == '-') && (l->p[-1] | 32) == 'e' && l->p > s) { }
        else if (!id0(ch) && !digit(ch)) break;
        if (n >= (int)sizeof(buf) - 1) lex_fail(c, s, "number is too long");
        buf[n++] = (char)ch;
        l->p++;
    }
    buf[n] = 0;
    char *end;
    if (real) {
        t->kind = K_FNUM;
        t->f = strtof(buf, &end);
        if ((*end | 32) == 'f' || (*end | 32) == 'l') end++;
    } else {
        t->kind = K_NUM;
        const unsigned long long v = strtoull(buf, &end, 0);
        if (v > 0xffffffffull) lex_fail(c, s, "integer does not fit in 32 bits");
        t->u = (u32)v;
        t->uns = v > 0x7fffffffull;
        if (!hex && (*end | 32) == 'f' && !end[1]) { t->kind = K_FNUM; t->f = (float)v; end++; }
        while (*end && ((*end | 32) == 'u' || (*end | 32) == 'l')) { t->uns |= (*end | 32) == 'u'; end++; }
    }
    if (*end || end == buf) lex_fail(c, s, "bad number");
}

static void next(cc_t *c)
{
    lexer_t *l = &c->lx;
    token_t *t = &c->t;
again:
    blanks(c, false);
    if (l->p >= l->end) {
        if (l->depth) {
            l->depth--;
            l->up[l->depth].m->busy = false;
            l->p = l->up[l->depth].p;
            l->end = l->up[l->depth].end;
            goto again;
        }
        where(c, l->p, &t->line, &t->col);
        t->kind = K_EOF;
        t->u = 0;
        t->s = "end of file";
        t->len = 11;
        return;
    }
    const char *s = l->p;
    if (*s == '#' && !l->depth) {
        const char *b = l->bol;
        while (b < s && (*b == ' ' || *b == '\t')) b++;
        if (b == s) { directive(c); goto again; }
    }
    where(c, s, &t->line, &t->col);
    t->s = s;
    t->uns = false;
    t->u = 0;
    if (id0(*s)) {
        while (l->p < l->end && (id0(*l->p) || digit(*l->p))) l->p++;
        t->len = (int)(l->p - s);
        t->kind = K_ID;
        for (macro_t *m = c->macros; m; m = m->next) {
            if (!same(s, t->len, m->name, m->len)) continue;
            if (m->busy) break;
            if (l->depth == MACRO_DEPTH) lex_fail(c, s, "macros are nested too deep");
            if (!l->depth) { l->mline = t->line; l->mcol = t->col; }
            l->up[l->depth].p = l->p;
            l->up[l->depth].end = l->end;
            l->up[l->depth++].m = m;
            m->busy = true;
            l->p = m->body;
            l->end = m->end;
            goto again;
        }
        return;
    }
    if (digit(*s) || (*s == '.' && s + 1 < l->end && digit(s[1]))) {
        number(c);
        t->len = (int)(l->p - s);
        return;
    }
    if (*s == '\'') {
        l->p++;
        t->kind = K_NUM;
        t->u = (u32)escape(c);
        if (l->p >= l->end || *l->p++ != '\'') lex_fail(c, s, "bad character constant");
        t->len = (int)(l->p - s);
        return;
    }
    if (*s == '"') {
        l->p++;
        while (l->p < l->end && *l->p != '"') {
            if (*l->p == '\n') lex_fail(c, s, "string is not closed");
            l->p += *l->p == '\\' && l->p + 1 < l->end ? 2 : 1;
        }
        if (l->p >= l->end) lex_fail(c, s, "string is not closed");
        l->p++;
        t->kind = K_STR;
        t->len = (int)(l->p - s);
        return;
    }
    static const char *const multi[] = {
        "<<=", ">>=", "...", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
        "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
    };
    t->kind = K_PUNCT;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(multi); i++) {
        const u32 n = (u32)strlen(multi[i]);
        if ((size_t)(l->end - s) >= n && !memcmp(s, multi[i], n)) {
            t->u = n == 2 ? P2(s[0], s[1]) : P3(s[0], s[1], s[2]);
            t->len = (int)n;
            l->p += n;
            return;
        }
    }
    if (!*s || !strchr("+-*/%&|^~!<>=?:;,.()[]{}", *s)) lex_fail(c, s, "unexpected character");
    t->u = P1(*s);
    t->len = 1;
    l->p++;
}

static bool is(cc_t *c, u32 p) { return c->t.kind == K_PUNCT && c->t.u == p; }
static bool accept(cc_t *c, u32 p) { if (!is(c, p)) return false; next(c); return true; }
static void expect(cc_t *c, u32 p)
{
    if (is(c, p)) { next(c); return; }
    const char s[4] = { (char)p, (char)(p >> 8), (char)(p >> 16), 0 };
    fail(c, "expected '%s' before '%.*s'", s, CZ_MIN(c->t.len, 32), c->t.s);
}
static bool word(cc_t *c, const char *w) { return c->t.kind == K_ID && same(c->t.s, c->t.len, w, (int)strlen(w)); }
static bool accept_word(cc_t *c, const char *w) { if (!word(c, w)) return false; next(c); return true; }
static void enter(cc_t *c) { if (++c->nest > 100) fail(c, "nested too deep"); }
static void leave(cc_t *c) { c->nest--; }

/* Look ahead and come back: the lexer, the token and the macros in use.  Kept
 * in the arena, because the callers recurse. */
typedef struct { lexer_t lx; token_t t; } mark_t;
static mark_t *mark(cc_t *c)
{
    mark_t *m = arena(c, sizeof(*m));
    m->lx = c->lx;
    m->t = c->t;
    return m;
}
static void back(cc_t *c, const mark_t *m)
{
    for (macro_t *k = c->macros; k; k = k->next) k->busy = false;
    c->lx = m->lx;
    c->t = m->t;
    for (int i = 0; i < c->lx.depth; i++) c->lx.up[i].m->busy = true;
}

/* ---- code -------------------------------------------------------------------- */
/* How each operation changes the operand stack.  Jumps, calls and natives are
 * handled where they are emitted. */
static int effect(int op)
{
    switch (op) {
    case OP_CONST: case OP_CONST32: case OP_LEA: case OP_LDL: case OP_DUP: return 1;
    case OP_STL: case OP_POP: case OP_ST32K: case OP_ST16K: case OP_ST8K: case OP_COPY: case OP_IDX:
    case OP_JZ: case OP_JNZ: case OP_RETV: return -1;
    case OP_ST32: case OP_ST16: case OP_ST8: return -2;
    default: return (op >= OP_ADD && op <= OP_SAR) || (op >= OP_EQ && op <= OP_DIVF) ||
                    (op >= OP_EQF && op <= OP_GEF) ? -1 : 0;
    }
}

static u32 word_out(cc_t *c, u32 w)
{
    tgl_prog_t *p = c->p;
    if (p->ncode >= (1u << 18)) fail(c, "the program is too large");
    const u32 old = c->cap_code;
    grow(c, (void **)&p->code, &c->cap_code, p->ncode + 1, 4);
    if (c->cap_code != old) {
        u16 *q = cz_realloc(p->lines, (size_t)c->cap_code * 2);
        if (!q) { c->cap_code = old; fail(c, "out of memory"); }
        p->lines = q;
    }
    p->lines[p->ncode] = (u16)CZ_MIN(c->t.line, 65535);
    p->code[p->ncode] = w;
    return p->ncode++;
}

static void stack(cc_t *c, int d)
{
    c->depth += d;
    tgl_func_t *f = &c->p->funcs[c->fi];
    if (c->depth > f->cells) f->cells = (u16)c->depth;
    if (c->depth > 200) fail(c, "expression is too complex");
}

static u32 emit(cc_t *c, int op, i32 a)
{
    if (!c->func) fail(c, "a global needs a constant initial value");
    if (a < -(1 << 23) || a >= (1 << 23)) fail(c, "value is out of range");
    const u32 at = word_out(c, (u32)op | (u32)a << 8);
    c->prev = c->last;
    c->last = at;
    stack(c, effect(op));
    return at;
}

static u32 here(cc_t *c) { return c->label = c->p->ncode; }
/* Forget the code from at on (it only computed constants). */
static void rewind_to(cc_t *c, u32 at, int depth)
{
    c->p->ncode = at;
    c->depth = depth;
    c->last = c->prev = ~0u;
}
static void target(cc_t *c, u32 at, u32 to) { c->p->code[at] = (c->p->code[at] & 255u) | to << 8; }
static void land(cc_t *c, u32 at) { target(c, at, here(c)); }

static void push_const(cc_t *c, tgl_cell_t v)
{
    if (v.i >= -(1 << 23) && v.i < (1 << 23)) emit(c, OP_CONST, v.i);
    else { emit(c, OP_CONST32, 0); word_out(c, v.u); }
}

/* Drop the value of a finished expression. */
static void discard(cc_t *c, val_t *v)
{
    if (v->kind != V_RV && v->kind != V_MEM) return;
    if (v->kind == V_RV && v->type->kind == T_VOID) return;
    tgl_prog_t *p = c->p;
    if (p->ncode > c->label && c->last == p->ncode - 1) {
        u32 *w = &p->code[c->last];
        const int op = *w & 255u;
        const int to = op == OP_STLK ? OP_STL : op == OP_ST32K ? OP_ST32 : op == OP_ST16K ? OP_ST16 :
                       op == OP_ST8K ? OP_ST8 : 0;
        if (to) { *w = (*w & ~255u) | (u32)to; c->depth--; return; }
        /* i++; loads the old value for nothing */
        if (op == OP_ADDI && p->ncode > c->label + 1 && c->prev == c->last - 1 && (w[-1] & 255u) == OP_LDL) {
            rewind_to(c, c->prev, c->depth - 1);
            return;
        }
    }
    emit(c, OP_POP, 0);
}

/* ---- values -------------------------------------------------------------------- */
static bool is_int(const type_t *t) { return t->kind >= T_BOOL && t->kind <= T_U32; }
static bool is_num(const type_t *t) { return t->kind >= T_BOOL && t->kind <= T_F32; }
static bool is_scalar(const type_t *t) { return is_num(t) || t->kind == T_PTR; }
static bool is_ptr(const type_t *t) { return t->kind == T_PTR; }
static bool is_lvalue(const val_t *v) { return v->kind == V_LOCAL || v->kind == V_GLOBAL || v->kind == V_MEM; }

static type_t *ptr_to(cc_t *c, type_t *t)
{
    type_t *p = arena(c, sizeof(*p));
    *p = (type_t){.kind=T_PTR, .size=4, .align=4, .base=t};
    return p;
}

static const char *type_name(const type_t *t)
{
    static const char *const n[] = {"void", "bool", "char", "unsigned char", "short", "unsigned short", "int",
                                    "unsigned", "float", "pointer", "array", "struct"};
    return n[t->kind];
}

/* Address of an lvalue as a value (constant for globals). */
static void address(cc_t *c, val_t *v, type_t *type)
{
    if (v->kind == V_GLOBAL) { v->kind = V_CONST; v->c.u = (u32)v->off; }
    else {
        if (v->kind == V_LOCAL) emit(c, OP_LEA, v->off);
        v->kind = V_RV;
    }
    v->type = type;
}

static const u8 load_op[] = { [T_BOOL]=OP_LDU8, [T_I8]=OP_LDI8, [T_U8]=OP_LDU8, [T_I16]=OP_LDI16, [T_U16]=OP_LDU16,
                              [T_I32]=OP_LD32, [T_U32]=OP_LD32, [T_F32]=OP_LD32, [T_PTR]=OP_LD32 };

/* Bring v onto the operand stack, except constants.  Arrays become pointers. */
static void decay(cc_t *c, val_t *v)
{
    if (v->type->kind == T_ARRAY) { address(c, v, ptr_to(c, v->type->base)); return; }
    if (!is_lvalue(v)) return;
    if (v->type->kind == T_STRUCT) { address(c, v, v->type); return; }
    if (v->type->kind == T_VOID) fail(c, "a void value cannot be used");
    if (v->kind == V_LOCAL && v->type->size == 4) emit(c, OP_LDL, v->off);
    else {
        if (v->kind == V_LOCAL) emit(c, OP_LEA, v->off);
        if (v->kind == V_GLOBAL) emit(c, OP_CONST, v->off);
        emit(c, load_op[v->type->kind], 0);
    }
    v->kind = V_RV;
}

static void rvalue(cc_t *c, val_t *v)
{
    decay(c, v);
    if (v->type->kind == T_VOID) fail(c, "a void value cannot be used");
    if (v->kind == V_CONST) { push_const(c, v->c); v->kind = V_RV; }
}

static i32 f2i(float f) { return !(f > -2147483648.f) ? (f != f ? 0 : INT32_MIN) : f >= 2147483648.f ? INT32_MAX : (i32)f; }
static u32 f2u(float f) { return !(f > 0) ? 0 : f >= 4294967296.f ? 0xffffffffu : (u32)f; }

static tgl_cell_t const_as(tgl_cell_t v, const type_t *from, const type_t *to)
{
    if (to->kind == T_F32) {
        if (from->kind == T_U32) v.f = (float)v.u;
        else if (from->kind != T_F32) v.f = (float)v.i;
        return v;
    }
    if (to->kind == T_BOOL) { v.i = from->kind == T_F32 ? v.f != 0 : v.i != 0; return v; }
    if (from->kind == T_F32) { if (to->kind == T_U32) v.u = f2u(v.f); else v.i = f2i(v.f); }
    switch (to->kind) {
    case T_I8: v.i = (i8)v.i; break;
    case T_U8: v.i = (u8)v.i; break;
    case T_I16: v.i = (i16)v.i; break;
    case T_U16: v.i = (u16)v.i; break;
    default: break;
    }
    return v;
}

/* Convert the value on top (or the constant) to type to. */
static void convert(cc_t *c, val_t *v, type_t *to, bool cast)
{
    decay(c, v);
    type_t *from = v->type;
    if (from == to) return;
    if (to->kind == T_VOID && cast) { discard(c, v); v->kind = V_RV; v->type = to; return; }
    if (from->kind == T_STRUCT || to->kind == T_STRUCT || from->kind == T_VOID || to->kind == T_VOID || to->kind == T_ARRAY)
        fail(c, "cannot convert %s to %s", type_name(from), type_name(to));
    if (is_ptr(from) != is_ptr(to) && !cast) {
        const bool null = v->kind == V_CONST && !v->c.u && is_int(from);
        if (!null && to->kind != T_BOOL) fail(c, "cannot convert %s to %s", type_name(from), type_name(to));
    }
    if ((is_ptr(from) && to->kind == T_F32) || (is_ptr(to) && from->kind == T_F32))
        fail(c, "cannot convert %s to %s", type_name(from), type_name(to));
    if (is_ptr(from) && is_ptr(to) && !cast) {
        const type_t *a = from->base, *b = to->base;
        while (is_ptr(a) && is_ptr(b)) { a = a->base; b = b->base; }
        const bool like = a == b || a->kind == T_VOID || b->kind == T_VOID || (a->size == 1 && b->size == 1) ||
                          (is_int(a) && is_int(b) && a->size == b->size) || (a->kind == b->kind && a->kind != T_STRUCT);
        if (!like) fail(c, "pointer types do not match (%s * and %s *)", type_name(a), type_name(b));
    }
    if (v->kind == V_CONST) v->c = const_as(v->c, from, to);
    else if (to->kind == T_BOOL) { if (from->kind != T_BOOL) emit(c, from->kind == T_F32 ? OP_BOOLF : OP_BOOL, 0); }
    else if (to->kind == T_F32) emit(c, from->kind == T_U32 ? OP_U2F : OP_I2F, 0);
    else {
        if (from->kind == T_F32) emit(c, to->kind == T_U32 ? OP_F2U : OP_F2I, 0);
        if (to->size < 4)
            emit(c, to->kind == T_I8 ? OP_SX8 : to->kind == T_U8 ? OP_ZX8 : to->kind == T_I16 ? OP_SX16 : OP_ZX16, 0);
    }
    v->type = to;
}

/* v = lvalue (its address is on the stack for V_MEM), rhs on the stack. */
static void store(cc_t *c, val_t *v)
{
    const u32 size = v->type->size;
    if (v->kind == V_LOCAL && size == 4) emit(c, OP_STLK, v->off);
    else {
        if (v->kind != V_MEM) {
            if (v->kind == V_LOCAL) emit(c, OP_LEA, v->off); else emit(c, OP_CONST, v->off);
            emit(c, OP_SWAP, 0);
        }
        emit(c, size == 4 ? OP_ST32K : size == 2 ? OP_ST16K : OP_ST8K, 0);
    }
    v->kind = V_RV;
}

static void check_assign(cc_t *c, const val_t *v)
{
    if (!is_lvalue(v) || v->type->kind == T_ARRAY) fail(c, "this cannot be assigned to");
}

/* ---- binary operators ------------------------------------------------------------ */
static u32 add_data(cc_t *c, u32 n, u32 align)
{
    tgl_prog_t *p = c->p;
    const u32 at = (p->ndata + align - 1) & ~(align - 1);
    if (n > TGL_DATA_MAX || at + n > TGL_DATA_MAX) fail(c, "global data is limited to 4 MiB");
    grow(c, (void **)&p->data, &c->cap_data, at + n, 1);
    memset(p->data + p->ndata, 0, at + n - p->ndata);
    p->ndata = at + n;
    return TGL_NULL + at;
}

static type_t *common(cc_t *c, const type_t *a, const type_t *b)
{
    if (!is_num(a) || !is_num(b)) fail(c, "invalid operands (%s and %s)", type_name(a), type_name(b));
    return a->kind == T_F32 || b->kind == T_F32 ? &t_float : a->kind == T_U32 || b->kind == T_U32 ? &t_uint : &t_int;
}

static bool fold(cc_t *c, u32 op, const type_t *t, tgl_cell_t a, tgl_cell_t b, tgl_cell_t *r)
{
    if (t->kind == T_F32) {
        switch (op) {
        case '+': r->f = a.f + b.f; return true;
        case '-': r->f = a.f - b.f; return true;
        case '*': r->f = a.f * b.f; return true;
        case '/': r->f = b.f == 0 ? (a.f == 0 || a.f != a.f ? __builtin_nanf("") : (__builtin_signbit(a.f) != __builtin_signbit(b.f)) ? -__builtin_inff() : __builtin_inff()) : a.f / b.f; return true;
        case '<': r->i = a.f < b.f; return true;
        case '>': r->i = a.f > b.f; return true;
        case P2('<','='): r->i = a.f <= b.f; return true;
        case P2('>','='): r->i = a.f >= b.f; return true;
        case P2('=','='): r->i = a.f == b.f; return true;
        case P2('!','='): r->i = a.f != b.f; return true;
        default: return false;
        }
    }
    const bool u = t->kind != T_I32;
    switch (op) {
    case '+': r->u = a.u + b.u; return true;
    case '-': r->u = a.u - b.u; return true;
    case '*': r->u = a.u * b.u; return true;
    case '/': case '%':
        if (!b.u) fail(c, "division by zero");
        if (u) r->u = op == '/' ? a.u / b.u : a.u % b.u;
        else if (b.i == -1) r->u = op == '/' ? 0u - a.u : 0;
        else r->i = op == '/' ? a.i / b.i : a.i % b.i;
        return true;
    case '&': r->u = a.u & b.u; return true;
    case '|': r->u = a.u | b.u; return true;
    case '^': r->u = a.u ^ b.u; return true;
    case P2('<','<'): r->u = a.u << (b.u & 31); return true;
    case P2('>','>'): if (u) r->u = a.u >> (b.u & 31); else r->i = a.i >> (b.u & 31); return true;
    case '<': r->i = u ? a.u < b.u : a.i < b.i; return true;
    case '>': r->i = u ? a.u > b.u : a.i > b.i; return true;
    case P2('<','='): r->i = u ? a.u <= b.u : a.i <= b.i; return true;
    case P2('>','='): r->i = u ? a.u >= b.u : a.i >= b.i; return true;
    case P2('=','='): r->i = a.u == b.u; return true;
    case P2('!','='): r->i = a.u != b.u; return true;
    default: return false;
    }
}

static int binary_op(u32 op, const type_t *t)
{
    const bool f = t->kind == T_F32, u = t->kind != T_I32;
    switch (op) {
    case '+': return f ? OP_ADDF : OP_ADD;
    case '-': return f ? OP_SUBF : OP_SUB;
    case '*': return f ? OP_MULF : OP_MUL;
    case '/': return f ? OP_DIVF : u ? OP_DIVU : OP_DIVI;
    case '%': return f ? -1 : u ? OP_MODU : OP_MODI;
    case '&': return f ? -1 : OP_AND;
    case '|': return f ? -1 : OP_OR;
    case '^': return f ? -1 : OP_XOR;
    case P2('<','<'): return f ? -1 : OP_SHL;
    case P2('>','>'): return f ? -1 : u ? OP_SHR : OP_SAR;
    case '<': return f ? OP_LTF : u ? OP_LTU : OP_LT;
    case '>': return f ? OP_GTF : u ? OP_GTU : OP_GT;
    case P2('<','='): return f ? OP_LEF : u ? OP_LEU : OP_LE;
    case P2('>','='): return f ? OP_GEF : u ? OP_GEU : OP_GE;
    case P2('=','='): return f ? OP_EQF : OP_EQ;
    default: return f ? OP_NEF : OP_NE;
    }
}
static bool compares(u32 op)
{
    return op == '<' || op == '>' || op == P2('<','=') || op == P2('>','=') || op == P2('=','=') || op == P2('!','=');
}

/* pointer +- integer: base below, index on top (or constant). */
static void step(cc_t *c, val_t *l, val_t *r, bool minus)
{
    if (l->type->base->kind == T_VOID || !l->type->base->size) fail(c, "pointer to an incomplete type");
    if (!is_int(r->type)) fail(c, "invalid operands (pointer and %s)", type_name(r->type));
    const u32 size = l->type->base->size;
    if (r->kind == V_CONST) {
        if (l->kind == V_CONST) { l->c.u += minus ? 0u - r->c.u * size : r->c.u * size; return; }
        emit(c, OP_ADDI, (i32)(minus ? 0u - r->c.u * size : r->c.u * size));
        return;
    }
    if (minus) emit(c, OP_NEG, 0);
    emit(c, OP_IDX, (i32)size);
}

/* l op r, l on the stack or both constant; the result replaces l. */
static void apply(cc_t *c, u32 op, val_t *l, val_t *r)
{
    decay(c, r);
    type_t *lt = l->type, *rt = r->type;
    if (is_ptr(lt) || is_ptr(rt)) {
        if (l->kind == V_CONST && !(is_ptr(lt) && is_int(rt) && (op == '+' || op == '-'))) {
            /* both constant: l was not pushed */
            push_const(c, l->c);
            l->kind = V_RV;
        }
        if (is_ptr(lt) && !is_ptr(rt) && (op == '+' || op == '-')) { step(c, l, r, op == '-'); return; }
        if (!is_ptr(lt) && op == '+') {
            rvalue(c, r);
            emit(c, OP_SWAP, 0);
            val_t i = { V_RV, lt, {0}, 0 };
            step(c, r, &i, false);
            *l = *r;
            return;
        }
        rvalue(c, r);
        if (op == '-' && is_ptr(lt) && is_ptr(rt)) {
            const u32 size = lt->base->size;
            if (!size || rt->base->size != size) fail(c, "pointer types do not match");
            emit(c, OP_SUB, 0);
            emit(c, OP_CONST, (i32)size);
            emit(c, OP_DIVI, 0);
            l->type = &t_int;
            return;
        }
        if (!compares(op)) fail(c, "invalid operands (%s and %s)", type_name(lt), type_name(rt));
        emit(c, binary_op(op, &t_uint), 0);
        l->type = &t_int;
        return;
    }
    const bool shift = op == P2('<','<') || op == P2('>','>');
    type_t *t = common(c, lt, rt);
    if (shift) { if (t->kind != T_F32) t = lt->kind == T_U32 ? &t_uint : &t_int; }
    const int code = binary_op(op, t);
    if (code < 0) fail(c, "this operator needs integers");
    if (l->kind == V_CONST && r->kind == V_CONST) {
        const tgl_cell_t a = const_as(l->c, lt, t), b = shift ? r->c : const_as(r->c, rt, t);
        if (!fold(c, op, t, a, b, &l->c)) fail(c, "internal error");
        l->type = compares(op) ? &t_int : t;
        return;
    }
    if (t->kind == T_F32 && lt->kind != T_F32) {
        if (r->kind == V_CONST) emit(c, lt->kind == T_U32 ? OP_U2F : OP_I2F, 0);
        else emit(c, lt->kind == T_U32 ? OP_U2F1 : OP_I2F1, 0);
    }
    if (!shift) convert(c, r, t, false);
    if (r->kind == V_CONST && t->kind != T_F32 && (op == '+' || op == '-') && r->c.i > -(1 << 20) && r->c.i < (1 << 20))
        emit(c, OP_ADDI, op == '+' ? r->c.i : -r->c.i);
    else { rvalue(c, r); emit(c, code, 0); }
    l->type = compares(op) ? &t_int : t;
}

/* ---- declarations used by expressions ------------------------------------------ */
static void expr(cc_t *c, val_t *v);
static void assign(cc_t *c, val_t *v);
static bool starts_type(cc_t *c);
static type_t *base_type(cc_t *c, bool *is_typedef, bool *is_static);
static type_t *declarator(cc_t *c, type_t *t, token_t *name);
static void init_value(cc_t *c, type_t *t, bool global, i32 off);
static type_t *size_array(cc_t *c, type_t *t);
static i32 local(cc_t *c, const type_t *t);

static i32 const_int(cc_t *c)
{
    const token_t at = c->t;
    val_t v;
    const u32 n = c->p->ncode;
    assign(c, &v);
    if (v.kind != V_CONST || !is_int(v.type) || c->p->ncode != n) fail_at(c, at.line, at.col, "expected a constant integer");
    return v.c.i;
}

static sym_t *lookup(cc_t *c, const char *s, int n)
{
    for (sym_t *y = c->syms; y; y = y->next)
        if (same(s, n, y->name, y->len)) return y;
    return NULL;
}

/* ---- calls ----------------------------------------------------------------------- */
static type_t *native_type(cc_t *c, char s)
{
    switch (s) {
    case 'v': return &t_void;
    case 'i': return &t_int;
    case 'u': return &t_uint;
    case 'f': return &t_float;
    case 'p': return ptr_to(c, &t_float);
    case 's': return ptr_to(c, &t_i8);
    default: return ptr_to(c, &t_void);
    }
}

static void call_native(cc_t *c, val_t *v, u32 index, const token_t *at)
{
    const tgl_native_t *n = &tgl_natives[index];
    const char *s = n->sig + 1;
    u32 count = 0, floats = 0;
    expect(c, '(');
    while (!is(c, ')')) {
        if (count) expect(c, ',');
        if (!*s) fail(c, "too many arguments: %s", n->decl);
        val_t a;
        assign(c, &a);
        if (*s == '.') {
            decay(c, &a);
            if (!is_scalar(a.type)) fail(c, "cannot print a %s", type_name(a.type));
            if (count >= 24) fail(c, "too many arguments");
            if (a.type->kind == T_F32) floats |= 1u << count;
        } else convert(c, &a, native_type(c, *s++), false);
        rvalue(c, &a);
        count++;
    }
    if (*s && *s != '.') fail_at(c, at->line, at->col, "too few arguments: %s", n->decl);
    expect(c, ')');
    /* the call's line is the one of its name */
    const u32 pos = emit(c, OP_NATIVE, (i32)index);
    c->p->lines[pos] = (u16)CZ_MIN(at->line, 65535);
    word_out(c, count | floats << 8);
    stack(c, -(int)count);
    v->kind = V_RV;
    v->type = native_type(c, n->sig[0]);
    if (n->sig[0] != 'v') stack(c, 1);
}

static void call(cc_t *c, val_t *v, sym_t *f, const token_t *at)
{
    int n = 0;
    expect(c, '(');
    while (!is(c, ')')) {
        if (n) expect(c, ',');
        if (n >= f->nparams) fail(c, "too many arguments to '%.*s'", f->len, f->name);
        val_t a;
        assign(c, &a);
        convert(c, &a, f->params[n++], false);
        rvalue(c, &a);
    }
    if (n < f->nparams) fail(c, "too few arguments to '%.*s'", f->len, f->name);
    expect(c, ')');
    const u32 pos = emit(c, OP_CALL, f->off);
    c->p->lines[pos] = (u16)CZ_MIN(at->line, 65535);
    stack(c, -n);
    v->kind = V_RV;
    v->type = f->type;
    if (f->type->kind != T_VOID) stack(c, 1);
}

/* ---- expressions ------------------------------------------------------------------ */
static u32 string(cc_t *c)
{
    u32 at = 0, n = 0;
    while (c->t.kind == K_STR) {        /* adjacent strings join              */
        const lexer_t save = c->lx;
        const token_t tok = c->t;
        c->lx.p = tok.s + 1;
        c->lx.end = tok.s + tok.len - 1;
        while (c->lx.p < c->lx.end) {
            const u8 ch = (u8)escape(c);
            const u32 q = add_data(c, 1, 1);
            if (!n++) at = q;
            c->p->data[q - TGL_NULL] = ch;
        }
        c->lx = save;
        next(c);
    }
    const u32 q = add_data(c, 1, 1);
    return n ? at : q;
}

static void primary(cc_t *c, val_t *v)
{
    const token_t t = c->t;
    *v = (val_t){ .kind = V_CONST, .type = &t_int };
    if (t.kind == K_NUM) { v->c.u = t.u; if (t.uns) v->type = &t_uint; next(c); return; }
    if (t.kind == K_FNUM) { v->c.f = t.f; v->type = &t_float; next(c); return; }
    if (t.kind == K_STR) { v->c.u = string(c); v->type = ptr_to(c, &t_i8); return; }
    if (accept(c, '(')) { expr(c, v); expect(c, ')'); return; }
    if (t.kind != K_ID) fail(c, "expected an expression before '%.*s'", CZ_MIN(t.len, 32), t.s);
    next(c);
    sym_t *y = lookup(c, t.s, t.len);
    if (y) {
        if (y->kind == S_TYPEDEF) fail_at(c, t.line, t.col, "unexpected type name '%.*s'", t.len, t.s);
        if (y->kind == S_ENUM) { v->c.i = y->off; return; }
        if (y->kind == S_FUNC) {
            if (!is(c, '(')) fail_at(c, t.line, t.col, "function pointers are not supported");
            call(c, v, y, &t);
            return;
        }
        v->kind = y->global ? V_GLOBAL : V_LOCAL;
        v->type = y->type;
        v->off = y->off;
        return;
    }
    if (is(c, '('))
        for (u32 i = 0; i < tgl_native_count; i++)
            if (same(t.s, t.len, tgl_natives[i].name, (int)strlen(tgl_natives[i].name))) { call_native(c, v, i, &t); return; }
    for (u32 i = 0; i < tgl_const_count; i++)
        if (same(t.s, t.len, tgl_consts[i].name, (int)strlen(tgl_consts[i].name))) { v->c.i = tgl_consts[i].value; return; }
    if (same(t.s, t.len, "true", 4)) { v->c.i = 1; return; }
    if (same(t.s, t.len, "false", 5) || same(t.s, t.len, "NULL", 4)) return;
    if (same(t.s, t.len, "M_PI", 4)) { v->c.f = 3.14159265f; v->type = &t_float; return; }
    fail_at(c, t.line, t.col, is(c, '(') ? "unknown function '%.*s'" : "unknown name '%.*s'", CZ_MIN(t.len, 48), t.s);
}

/* The lvalue v of type array or pointer, indexed by [i]. */
static void index_value(cc_t *c, val_t *v)
{
    const bool arr = v->type->kind == T_ARRAY;
    const u32 count = v->type->count;
    if (!arr && !is_ptr(v->type)) fail(c, "only arrays and pointers can be indexed");
    if (!arr) decay(c, v);
    type_t *base = v->type->base;
    if (base->kind == T_VOID || !base->size) fail(c, "pointer to an incomplete type");
    /* a variable's address goes below the index, but only if one is computed */
    const val_t old = *v;
    const u32 before = c->p->ncode;
    const int depth = c->depth;
    if (v->kind == V_LOCAL) emit(c, OP_LEA, v->off);
    if (v->kind == V_GLOBAL) emit(c, OP_CONST, v->off);
    if (v->kind == V_CONST) push_const(c, v->c);
    const u32 pushed = c->p->ncode;
    val_t i;
    expr(c, &i);
    decay(c, &i);
    if (!is_int(i.type)) fail(c, "an array index must be an integer");
    expect(c, ']');
    if (i.kind == V_CONST) {
        if (arr && i.c.u >= count)
            fail(c, "index %d is outside the array (0..%u)", i.c.i, count - 1);
        if (old.kind == V_LOCAL || old.kind == V_GLOBAL) {
            if (c->p->ncode == pushed) {
                rewind_to(c, before, depth);
                *v = old;
                v->off += (i32)(i.c.u * base->size);
                v->type = base;
                return;
            }
        }
        const i64 d = (i64)i.c.i * base->size;
        if (d) emit(c, OP_ADDI, d > INT32_MAX || d < INT32_MIN ? INT32_MAX : (i32)d);
    } else {
        if (arr) emit(c, OP_CHK, (i32)count);
        emit(c, OP_IDX, (i32)base->size);
    }
    v->kind = V_MEM;
    v->type = base;
}

static void member(cc_t *c, val_t *v)
{
    if (v->type->kind != T_STRUCT || !is_lvalue(v)) fail(c, "this is not a struct");
    if (c->t.kind != K_ID) fail(c, "expected a member name");
    for (field_t *f = v->type->fields; f; f = f->next) {
        if (!same(c->t.s, c->t.len, f->name, f->len)) continue;
        if (v->kind == V_MEM) { if (f->off) emit(c, OP_ADDI, (i32)f->off); }
        else v->off += (i32)f->off;
        v->type = f->type;
        next(c);
        return;
    }
    fail(c, "the struct has no member '%.*s'", CZ_MIN(c->t.len, 48), c->t.s);
}

/* ++ and --.  post: the result is the old value. */
static void bump(cc_t *c, val_t *v, int d, bool post)
{
    check_assign(c, v);
    type_t *t = v->type;
    if (!is_scalar(t) || t->kind == T_BOOL) fail(c, "++ and -- need a number or a pointer");
    if (is_ptr(t)) d *= (int)t->base->size;
    if (v->kind == V_LOCAL && t->size == 4 && t->kind != T_F32 && d > -2048 && d < 2048 && v->off < 4096) {
        const u32 at = emit(c, OP_INCL, 0);     /* offset 12 bits, step 12 bits */
        c->p->code[at] = OP_INCL | (u32)v->off << 8 | (u32)(d & 0xfff) << 20;
        if (post) {
            emit(c, OP_LDL, v->off);
            emit(c, OP_ADDI, -d);
            v->kind = V_RV;
        }                               /* else: still the variable, loaded if needed */
        return;
    }
    if (v->kind != V_MEM) { if (v->kind == V_LOCAL) emit(c, OP_LEA, v->off); else emit(c, OP_CONST, v->off); }
    if (d < -(1 << 18) || d >= (1 << 18)) fail(c, "value is out of range");
    /* operand: kind in bits 0-3, post in 4, step above */
    emit(c, t->kind == T_F32 ? OP_INCF : OP_INC, (is_ptr(t) ? T_U32 : t->kind) | (post ? 16 : 0) | d * 32);
    v->kind = V_RV;
}

static void postfix(cc_t *c, val_t *v)
{
    primary(c, v);
    for (;;) {
        if (accept(c, '[')) index_value(c, v);
        else if (accept(c, '.')) member(c, v);
        else if (accept(c, P2('-','>'))) {
            if (!is_ptr(v->type) && v->type->kind != T_ARRAY) fail(c, "-> needs a pointer");
            decay(c, v);
            if (v->kind == V_CONST) { v->kind = V_GLOBAL; v->off = v->c.i; }
            else v->kind = V_MEM;
            v->type = v->type->base;
            member(c, v);
        }
        else if (is(c, P2('+','+')) || is(c, P2('-','-'))) {
            const int d = is(c, P2('+','+')) ? 1 : -1;
            next(c);
            bump(c, v, d, true);
        }
        else return;
    }
}

static void truth(cc_t *c, val_t *v)
{
    decay(c, v);
    if (!is_scalar(v->type)) fail(c, "a %s is not a condition", type_name(v->type));
    if (v->type->kind == T_F32) convert(c, v, &t_bool, true);
}

static void unary(cc_t *c, val_t *v)
{
    enter(c);
    if (accept(c, '-')) {
        unary(c, v);
        decay(c, v);
        if (!is_num(v->type)) fail(c, "- needs a number");
        const bool f = v->type->kind == T_F32;
        if (v->kind == V_CONST) { if (f) v->c.f = -v->c.f; else v->c.u = 0u - v->c.u; }
        else emit(c, f ? OP_NEGF : OP_NEG, 0);
        if (!f && v->type->kind != T_U32) v->type = &t_int;
    } else if (accept(c, '+')) {
        unary(c, v);
        decay(c, v);
        if (!is_num(v->type)) fail(c, "+ needs a number");
        if (v->type->size < 4) v->type = &t_int;
    } else if (accept(c, '~')) {
        unary(c, v);
        decay(c, v);
        if (!is_int(v->type)) fail(c, "~ needs an integer");
        if (v->kind == V_CONST) v->c.u = ~v->c.u; else emit(c, OP_NOT, 0);
        if (v->type->kind != T_U32) v->type = &t_int;
    } else if (accept(c, '!')) {
        unary(c, v);
        truth(c, v);
        if (v->kind == V_CONST) v->c.i = !v->c.i; else emit(c, OP_LNOT, 0);
        v->type = &t_int;
    } else if (accept(c, '*')) {
        unary(c, v);
        decay(c, v);
        if (!is_ptr(v->type) || v->type->base->kind == T_VOID) fail(c, "* needs a pointer to a value");
        if (v->kind == V_CONST) { v->kind = V_GLOBAL; v->off = v->c.i; }
        else v->kind = V_MEM;
        v->type = v->type->base;
        if (v->kind == V_GLOBAL && (v->off < 0 || v->off >= (1 << 23))) fail(c, "invalid address");
    } else if (accept(c, '&')) {
        unary(c, v);
        if (!is_lvalue(v)) fail(c, "& needs a variable");
        const u32 n = c->p->ncode;
        /* &a[count] is a valid address (one past the end) */
        if (v->kind == V_MEM && n >= c->label + 2 && c->last == n - 1 && c->prev == n - 2 &&
            (c->p->code[n - 1] & 255u) == OP_IDX && (c->p->code[n - 2] & 255u) == OP_CHK)
            c->p->code[n - 2] += 1u << 8;
        address(c, v, ptr_to(c, v->type));
    } else if (is(c, P2('+','+')) || is(c, P2('-','-'))) {
        const int d = is(c, P2('+','+')) ? 1 : -1;
        next(c);
        unary(c, v);
        bump(c, v, d, false);
    } else if (accept_word(c, "sizeof")) {
        const u32 n = c->p->ncode, label = c->label;
        const int depth = c->depth;
        type_t *t;
        bool paren = false;
        if (is(c, '(')) {
            const mark_t *m = mark(c);
            next(c);
            paren = starts_type(c);
            if (!paren) back(c, m);
        }
        if (paren) {
            t = declarator(c, base_type(c, NULL, NULL), NULL);
            expect(c, ')');
        } else {
            unary(c, v);
            t = v->type;
        }
        rewind_to(c, n, depth);         /* nothing is evaluated               */
        c->label = label;
        if (!t->size) fail(c, "sizeof an incomplete type");
        *v = (val_t){ .kind = V_CONST, .type = &t_uint, .c.u = t->size };
    } else if (is(c, '(')) {
        const mark_t *m = mark(c);
        next(c);
        if (starts_type(c)) {
            type_t *t = declarator(c, base_type(c, NULL, NULL), NULL);
            expect(c, ')');
            if (is(c, '{')) {           /* (float[]){1, 1, 1, 0}              */
                const bool global = !c->func;
                t = size_array(c, t);
                const i32 off = global ? (i32)add_data(c, t->size, t->align) : local(c, t);
                if (!global) emit(c, OP_LEA, off), emit(c, OP_ZERO, (i32)t->size), emit(c, OP_POP, 0);
                init_value(c, t, global, off);
                *v = (val_t){ .kind = global ? V_GLOBAL : V_LOCAL, .type = t, .off = off };
            } else {
                unary(c, v);
                convert(c, v, t, true);
            }
        } else {
            back(c, m);
            postfix(c, v);
        }
    } else postfix(c, v);
    leave(c);
}

static int precedence(cc_t *c)
{
    if (c->t.kind != K_PUNCT) return 0;
    switch (c->t.u) {
    case '*': case '/': case '%': return 10;
    case '+': case '-': return 9;
    case P2('<','<'): case P2('>','>'): return 8;
    case '<': case '>': case P2('<','='): case P2('>','='): return 7;
    case P2('=','='): case P2('!','='): return 6;
    case '&': return 5;
    case '^': return 4;
    case '|': return 3;
    case P2('&','&'): return 2;
    case P2('|','|'): return 1;
    default: return 0;
    }
}

static void binary(cc_t *c, val_t *l, int min)
{
    enter(c);
    unary(c, l);
    for (int prec; (prec = precedence(c)) >= min && prec;) {
        const u32 op = c->t.u;
        next(c);
        val_t r;
        if (prec <= 2) {                /* && and ||                          */
            const bool and = prec == 2;
            truth(c, l);
            if (l->kind == V_CONST && (!c->func || (l->c.i != 0) == and)) {
                /* true && x, false || x: the value is x's truth */
                const bool lv = l->c.i != 0;
                binary(c, &r, prec + 1);
                truth(c, &r);
                if (r.kind == V_CONST) l->c.i = and ? lv && r.c.i : lv || r.c.i;
                else { emit(c, OP_BOOL, 0); l->kind = V_RV; }
                l->type = &t_int;
                continue;
            }
            rvalue(c, l);
            emit(c, OP_BOOL, 0);
            emit(c, OP_DUP, 0);
            const u32 j = emit(c, and ? OP_JZ : OP_JNZ, 0);
            emit(c, OP_POP, 0);
            binary(c, &r, prec + 1);
            truth(c, &r);
            rvalue(c, &r);
            emit(c, OP_BOOL, 0);
            land(c, j);
            l->type = &t_int;
            continue;
        }
        decay(c, l);
        if (l->type->kind == T_VOID || l->type->kind == T_STRUCT) fail(c, "invalid operands (%s)", type_name(l->type));
        const u32 before = c->p->ncode, label = c->label;
        const int depth = c->depth;
        const bool k = l->kind == V_CONST;
        if (k && c->func) push_const(c, l->c);
        const u32 pushed = c->p->ncode;
        binary(c, &r, prec + 1);
        decay(c, &r);
        if (k) {
            if (r.kind == V_CONST && c->p->ncode == pushed && c->label <= CZ_MAX(label, before)) {
                rewind_to(c, before, depth);
            } else l->kind = V_RV;
        }
        apply(c, op, l, &r);
    }
    leave(c);
}

static void conditional(cc_t *c, val_t *v)
{
    binary(c, v, 1);
    if (!accept(c, '?')) return;
    truth(c, v);
    if (v->kind == V_CONST && !c->func) {
        const bool yes = v->c.i != 0;
        val_t a, b;
        expr(c, &a);
        expect(c, ':');
        conditional(c, &b);
        *v = yes ? a : b;
        return;
    }
    rvalue(c, v);
    const int depth = c->depth - 1;
    const u32 no = emit(c, OP_JZ, 0);
    val_t a, b;
    expr(c, &a);
    decay(c, &a);
    const bool none = a.type->kind == T_VOID;
    if (!none) rvalue(c, &a);
    /* the type of both sides is known only after the second one: each side
     * leaves its value, then the first side jumps back to its conversion */
    const u32 fix = emit(c, OP_JMP, 0);
    land(c, no);
    expect(c, ':');
    c->depth = depth;
    conditional(c, &b);
    decay(c, &b);
    if (none != (b.type->kind == T_VOID)) fail(c, "the two sides of ?: do not match");
    if (none) { land(c, fix); *v = b; return; }
    type_t *t;
    if (is_num(a.type) && is_num(b.type)) t = common(c, a.type, b.type);
    else if (is_ptr(a.type)) t = a.type;
    else if (is_ptr(b.type)) t = b.type;
    else if (a.type == b.type) { rvalue(c, &b); land(c, fix); v->type = a.type; v->kind = V_RV; return; }
    else fail(c, "the two sides of ?: do not match");
    convert(c, &b, t, is_ptr(t) && b.kind == V_CONST);
    rvalue(c, &b);
    if (a.type->kind != t->kind && t->kind == T_F32) {
        const u32 end = emit(c, OP_JMP, 0);
        land(c, fix);
        a.kind = V_RV;
        convert(c, &a, t, false);
        land(c, end);
    } else {
        if (is_ptr(t) && !is_ptr(a.type) && !is_int(a.type)) fail(c, "the two sides of ?: do not match");
        land(c, fix);
    }
    v->kind = V_RV;
    v->type = t;
}

/* The destination's address is on the stack and stays there. */
static void copy_struct(cc_t *c, type_t *t, val_t *r)
{
    if (r->type != t || r->kind == V_CONST) fail(c, "the struct types do not match");
    if (is_lvalue(r)) {
        address(c, r, t);
        if (r->kind == V_CONST) push_const(c, r->c);
    }
    emit(c, OP_COPY, (i32)t->size);
}

static void assign(cc_t *c, val_t *v)
{
    enter(c);
    conditional(c, v);
    static const u32 ops[] = { P2('+','='), P2('-','='), P2('*','='), P2('/','='), P2('%','='), P2('&','='),
                               P2('|','='), P2('^','='), P3('<','<','='), P3('>','>','=') };
    if (is(c, '=')) {
        check_assign(c, v);
        next(c);
        val_t r;
        if (v->type->kind == T_STRUCT) {
            type_t *t = v->type;
            address(c, v, t);
            if (v->kind == V_CONST) { push_const(c, v->c); v->kind = V_RV; }
            assign(c, &r);
            copy_struct(c, t, &r);
            v->kind = V_MEM;
            v->type = t;
        } else {
            assign(c, &r);
            convert(c, &r, v->type, false);
            rvalue(c, &r);
            store(c, v);
        }
        leave(c);
        return;
    }
    for (u32 i = 0; i < CZ_ARRAY_SIZE(ops); i++) {
        if (!is(c, ops[i])) continue;
        check_assign(c, v);
        if (!is_scalar(v->type)) fail(c, "this operator needs numbers");
        next(c);
        val_t dst = *v, r;
        if (v->kind == V_MEM) {
            emit(c, OP_DUP, 0);
            emit(c, load_op[v->type->kind], 0);
            v->kind = V_RV;
        } else decay(c, v);
        assign(c, &r);
        apply(c, i < 8 ? ops[i] & 255u : ops[i] & 0xffffu, v, &r);
        convert(c, v, dst.type, false);
        rvalue(c, v);
        store(c, &dst);
        v->type = dst.type;
        break;
    }
    leave(c);
}

static void expr(cc_t *c, val_t *v)
{
    assign(c, v);
    while (accept(c, ',')) { discard(c, v); assign(c, v); }
}

/* ---- types and declarations ------------------------------------------------------- */
static sym_t *declare(cc_t *c, const token_t *name, int kind, type_t *type)
{
    sym_t *y = arena(c, sizeof(*y));
    *y = (sym_t){ .next = c->syms, .name = name->s, .len = name->len, .kind = kind, .type = type,
                  .line = name->line, .col = name->col };
    c->syms = y;
    return y;
}

static const char *const type_words[] = {
    "void", "bool", "_Bool", "char", "short", "int", "long", "unsigned", "signed", "float", "double", "struct", "enum",
    "const", "static", "typedef", "volatile", "register", "inline", "extern", "int8_t", "uint8_t", "int16_t", "uint16_t",
    "int32_t", "uint32_t", "size_t", "union", "GLfloat", "GLint", "GLuint", "GLubyte", "GLenum", "GLdouble",
};

static bool starts_type(cc_t *c)
{
    if (c->t.kind != K_ID) return false;
    sym_t *y = lookup(c, c->t.s, c->t.len);
    if (y) return y->kind == S_TYPEDEF;
    for (u32 i = 0; i < CZ_ARRAY_SIZE(type_words); i++) if (word(c, type_words[i])) return true;
    return false;
}

static type_t *aggregate(cc_t *c)
{
    type_t *t = NULL;
    if (c->t.kind == K_ID) {
        for (type_t *k = c->tags; k; k = k->next) if (same(c->t.s, c->t.len, k->tag, k->tag_len)) { t = k; break; }
        if (!t) {
            t = arena(c, sizeof(*t));
            *t = (type_t){ .kind = T_STRUCT, .align = 1, .tag = c->t.s, .tag_len = c->t.len, .next = c->tags };
            c->tags = t;
        }
        next(c);
        if (!is(c, '{')) return t;
        if (t->complete) fail(c, "the struct is defined twice");
    } else {
        t = arena(c, sizeof(*t));
        *t = (type_t){ .kind = T_STRUCT, .align = 1 };
    }
    expect(c, '{');
    field_t **tail = &t->fields;
    u32 size = 0;
    while (!accept(c, '}')) {
        if (!starts_type(c)) fail(c, "expected a member declaration");
        type_t *base = base_type(c, NULL, NULL);
        do {
            token_t name;
            type_t *ft = declarator(c, base, &name);
            if (!ft->size || ft->kind == T_VOID) fail_at(c, name.line, name.col, "the member has an incomplete type");
            for (field_t *f = t->fields; f; f = f->next)
                if (same(f->name, f->len, name.s, name.len)) fail_at(c, name.line, name.col, "the member is defined twice");
            field_t *f = arena(c, sizeof(*f));
            size = (size + ft->align - 1) & ~(ft->align - 1);
            *f = (field_t){ .name = name.s, .len = name.len, .type = ft, .off = size };
            size += ft->size;
            if (size > TGL_DATA_MAX) fail(c, "the struct is too large");
            t->align = CZ_MAX(t->align, ft->align);
            *tail = f;
            tail = &f->next;
        } while (accept(c, ','));
        expect(c, ';');
    }
    if (!size) fail(c, "the struct has no members");
    t->size = (size + t->align - 1) & ~(t->align - 1);
    t->complete = true;
    return t;
}

static void enumerate(cc_t *c)
{
    if (c->t.kind == K_ID) next(c);
    if (!accept(c, '{')) return;
    i32 v = 0;
    while (!is(c, '}')) {
        if (c->t.kind != K_ID) fail(c, "expected a name");
        const token_t name = c->t;
        next(c);
        if (accept(c, '=')) v = const_int(c);
        declare(c, &name, S_ENUM, &t_int)->off = v;
        v = (i32)((u32)v + 1u);
        if (!accept(c, ',')) break;
    }
    expect(c, '}');
}

static type_t *base_type(cc_t *c, bool *is_typedef, bool *is_static)
{
    type_t *t = NULL;
    int uns = -1;
    bool any = false, small = false;
    for (;; any = true) {
        type_t *was = t;
        if (accept_word(c, "const") || accept_word(c, "volatile") || accept_word(c, "register") || accept_word(c, "inline")) continue;
        if (word(c, "extern") || word(c, "union")) fail(c, "'%.*s' is not supported", c->t.len, c->t.s);
        if (word(c, "typedef")) { if (!is_typedef) fail(c, "typedef is not allowed here"); *is_typedef = true; next(c); continue; }
        if (word(c, "static")) { if (!is_static) fail(c, "static is not allowed here"); *is_static = true; next(c); continue; }
        if (accept_word(c, "unsigned")) { uns = 1; continue; }
        if (accept_word(c, "signed")) { uns = 0; continue; }
        if (accept_word(c, "long")) { if (!t) t = &t_int; continue; }
        if (accept_word(c, "void")) t = &t_void;
        else if (accept_word(c, "bool") || accept_word(c, "_Bool")) t = &t_bool;
        else if (accept_word(c, "char")) { t = &t_i8; small = true; }
        else if (accept_word(c, "short")) { t = &t_i16; small = true; continue; }
        else if (accept_word(c, "int")) { if (!small && !t) t = &t_int; continue; }
        else if (accept_word(c, "int8_t")) t = &t_i8;
        else if (accept_word(c, "uint8_t") || accept_word(c, "GLubyte")) t = &t_u8;
        else if (accept_word(c, "int16_t")) t = &t_i16;
        else if (accept_word(c, "uint16_t")) t = &t_u16;
        else if (accept_word(c, "int32_t") || accept_word(c, "GLint")) t = &t_int;
        else if (accept_word(c, "uint32_t") || accept_word(c, "size_t") || accept_word(c, "GLuint") ||
                 accept_word(c, "GLenum")) t = &t_uint;
        else if (accept_word(c, "float") || accept_word(c, "double") || accept_word(c, "GLfloat") ||
                 accept_word(c, "GLdouble")) t = &t_float;
        else if (accept_word(c, "struct")) t = aggregate(c);
        else if (accept_word(c, "enum")) { enumerate(c); t = &t_int; }
        else if (!t && uns < 0 && c->t.kind == K_ID) {
            sym_t *y = lookup(c, c->t.s, c->t.len);
            if (!y || y->kind != S_TYPEDEF) break;
            t = y->type;
            next(c);
        }
        else break;
        if (was && was != t) fail(c, "two types in one declaration");
    }
    if (!t && uns < 0) fail(c, any ? "expected a type" : "expected a declaration before '%.*s'", CZ_MIN(c->t.len, 32), c->t.s);
    if (!t) t = &t_int;
    if (uns >= 0) t = t == &t_i8 ? (uns ? &t_u8 : &t_i8) : t == &t_i16 ? (uns ? &t_u16 : &t_i16) : t == &t_int ? (uns ? &t_uint : &t_int) : t;
    return t;
}

static type_t *array_of(cc_t *c, type_t *base, u32 count)
{
    if (!base->size || base->kind == T_VOID) fail(c, "array of an incomplete type");
    if ((u64)base->size * count > TGL_DATA_MAX) fail(c, "the array is too large");
    type_t *t = arena(c, sizeof(*t));
    *t = (type_t){ .kind = T_ARRAY, .size = base->size * count, .align = base->align, .base = base, .count = count };
    return t;
}

static type_t *dimensions(cc_t *c, type_t *t)
{
    if (!accept(c, '[')) return t;
    enter(c);
    i32 n = 0;
    if (!is(c, ']')) {
        n = const_int(c);
        if (n <= 0) fail(c, "an array needs at least one element");
    }
    expect(c, ']');
    type_t *r = array_of(c, dimensions(c, t), (u32)n);
    leave(c);
    return r;
}

/* name NULL: an abstract type (cast, sizeof). */
static type_t *declarator(cc_t *c, type_t *t, token_t *name)
{
    while (accept(c, '*')) {
        t = ptr_to(c, t);
        while (accept_word(c, "const") || accept_word(c, "restrict")) { }
    }
    if (is(c, '(') && name) fail(c, "function pointers are not supported");
    if (name) {
        if (c->t.kind != K_ID) fail(c, "expected a name before '%.*s'", CZ_MIN(c->t.len, 32), c->t.s);
        if (starts_type(c)) fail(c, "'%.*s' is a type", CZ_MIN(c->t.len, 48), c->t.s);
        *name = c->t;
        next(c);
    }
    return dimensions(c, t);
}

static i32 local(cc_t *c, const type_t *t)
{
    const u32 off = (c->frame + 3u) & ~3u;
    c->frame = off + t->size;
    if (c->frame > TGL_STACK / 2) fail(c, "local variables are too large; make the array static");
    tgl_func_t *f = &c->p->funcs[c->fi];
    f->frame = CZ_MAX(f->frame, (c->frame + 3u) & ~3u);
    return (i32)off;
}

/* The number of elements of `T name[] = {...}`, counted ahead of the parse. */
static type_t *size_array(cc_t *c, type_t *t)
{
    if (t->kind != T_ARRAY || t->count) return t;
    u32 n = 0;
    if (c->t.kind == K_STR && t->base->size == 1) {
        const u32 end = c->p->ndata;    /* measure by building it once        */
        const mark_t *m = mark(c);
        string(c);
        n = c->p->ndata - end;
        c->p->ndata = end;
        back(c, m);
    } else {
        if (!is(c, '{')) fail(c, "the array needs a size or a { } list");
        const mark_t *m = mark(c);
        int depth = 0;
        bool item = false, flat = false;
        u32 commas = 0;
        next(c);
        flat = !is(c, '{') && !is_scalar(t->base) && c->t.kind != K_STR;
        for (;; next(c)) {
            if (c->t.kind == K_EOF) fail_at(c, m->t.line, m->t.col, "'{' is not closed");
            if (is(c, '{') || is(c, '(') || is(c, '[')) depth++;
            if (is(c, '}') || is(c, ')') || is(c, ']')) { if (!depth) break; depth--; }
            if (!depth && is(c, ',')) { commas++; item = false; } else item = true;
        }
        n = commas + (item ? 1u : 0u);
        if (flat) {                     /* braces of the rows left out        */
            const type_t *b = t->base;
            while (b->kind == T_ARRAY) b = b->base;
            const u32 row = is_scalar(b) ? t->base->size / b->size : 1u;
            n = (n + row - 1) / row;
        }
        back(c, m);
    }
    if (!n) fail(c, "an array needs at least one element");
    return array_of(c, t->base, n);
}

/* { a, b, {c} } into memory at off.  Missing values stay zero. */
static void init_value(cc_t *c, type_t *t, bool global, i32 off)
{
    enter(c);
    if (t->kind == T_ARRAY && t->base->size == 1 && c->t.kind == K_STR) {
        const u32 from = string(c), n = TGL_NULL + c->p->ndata - from;
        if (n - 1 > t->count) fail(c, "the string is longer than the array");
        const u32 copy = CZ_MIN(n, t->count);
        if (global) memmove(c->p->data + off - TGL_NULL, c->p->data + from - TGL_NULL, copy);
        else {
            emit(c, OP_LEA, off);
            emit(c, OP_CONST, (i32)from);
            emit(c, OP_COPY, (i32)copy);
            emit(c, OP_POP, 0);
        }
    } else if (t->kind == T_ARRAY || t->kind == T_STRUCT) {
        const bool brace = accept(c, '{');
        if (!brace && t->kind == T_STRUCT && !global && c->t.kind == K_ID) {
            /* struct copy: T a = b */
            sym_t *y = lookup(c, c->t.s, c->t.len);
            if (y && y->kind == S_VAR && y->type->kind != T_ARRAY && !is_scalar(y->type)) {
                val_t r;
                emit(c, OP_LEA, off);
                assign(c, &r);
                copy_struct(c, t, &r);
                emit(c, OP_POP, 0);
                leave(c);
                return;
            }
        }
        const field_t *f = t->fields;
        for (u32 i = 0;; i++) {
            if (is(c, '}')) break;
            if (is(c, '.') || is(c, '[')) fail(c, "designated initializers are not supported");
            if (t->kind == T_ARRAY ? i >= t->count : !f) {
                if (brace) fail(c, "too many values in the initializer");
                break;
            }
            init_value(c, t->kind == T_ARRAY ? t->base : f->type, global,
                       off + (i32)(t->kind == T_ARRAY ? i * t->base->size : f->off));
            if (f) f = f->next;
            const bool full = t->kind == T_ARRAY ? i + 1 >= t->count : !f;
            if (!brace && full) break;
            if (!accept(c, ',')) break;
        }
        if (brace) expect(c, '}');
    } else {
        const bool brace = accept(c, '{');
        val_t v;
        if (!global) {
            val_t dst = { .kind = V_LOCAL, .type = t, .off = off };
            assign(c, &v);
            convert(c, &v, t, false);
            rvalue(c, &v);
            store(c, &dst);
            dst.type = t;
            discard(c, &dst);
        } else {
            /* static locals too: their value must be known now */
            const u32 n = c->p->ncode;
            assign(c, &v);
            if (v.type->kind == T_ARRAY) decay(c, &v);
            if (v.kind != V_CONST || c->p->ncode != n) fail(c, "a global needs a constant initial value");
            convert(c, &v, t, false);
            memcpy(c->p->data + off - TGL_NULL, &v.c, t->size);
        }
        if (brace) { accept(c, ','); expect(c, '}'); }
    }
    leave(c);
}

static void variable(cc_t *c, type_t *t, const token_t *name, bool is_static, sym_t *scope)
{
    if (t->kind == T_VOID || (!t->size && t->kind != T_ARRAY)) fail_at(c, name->line, name->col, "'%.*s' has an incomplete type", name->len, name->s);
    for (sym_t *y = c->syms; y != scope; y = y->next)
        if (same(y->name, y->len, name->s, name->len)) fail_at(c, name->line, name->col, "'%.*s' is declared twice", name->len, name->s);
    const bool init = accept(c, '=');
    if (t->kind == T_ARRAY && !t->count) {
        if (!init) fail(c, "the array needs a size or a { } list");
        t = size_array(c, t);
    }
    const bool global = !c->func || is_static;
    const i32 off = global ? (i32)add_data(c, t->size, t->align) : local(c, t);
    /* like C, the name is known inside its own initializer */
    sym_t *y = declare(c, name, S_VAR, t);
    y->global = global;
    y->off = off;
    if (!init) return;
    if (!global && t->kind == T_STRUCT && !is(c, '{')) {
        val_t r;
        emit(c, OP_LEA, off);
        assign(c, &r);
        copy_struct(c, t, &r);
        emit(c, OP_POP, 0);
        return;
    }
    if (!global && !is_scalar(t)) {
        emit(c, OP_LEA, off);
        emit(c, OP_ZERO, (i32)t->size);
        emit(c, OP_POP, 0);
    }
    if (t->kind == T_ARRAY && !is(c, '{') && c->t.kind != K_STR) fail(c, "an array needs a { } list");
    init_value(c, t, global, off);
}

/* A declaration inside a function. */
static void declaration(cc_t *c, sym_t *scope)
{
    bool td = false, st = false;
    type_t *base = base_type(c, &td, &st);
    if (accept(c, ';')) return;
    do {
        token_t name;
        type_t *t = declarator(c, base, &name);
        if (td) declare(c, &name, S_TYPEDEF, t);
        else variable(c, t, &name, st, scope);
    } while (accept(c, ','));
    expect(c, ';');
}

/* ---- statements -------------------------------------------------------------------- */
static void statement(cc_t *c);

static void jump_to(cc_t *c, patch_t **list)
{
    patch_t *p = arena(c, sizeof(*p));
    p->at = emit(c, OP_JMP, 0);
    p->next = *list;
    *list = p;
}
static void land_all(cc_t *c, patch_t *p)
{
    const u32 to = here(c);
    for (; p; p = p->next) target(c, p->at, to);
}

/* Jump taken when the condition is false; -1: never (constant true). */
static i64 condition(cc_t *c)
{
    val_t v;
    expr(c, &v);
    truth(c, &v);
    if (v.kind == V_CONST && v.c.i) return -1;
    rvalue(c, &v);
    return emit(c, OP_JZ, 0);
}

static void block(cc_t *c)
{
    sym_t *scope = c->syms;
    type_t *tags = c->tags;
    const u32 frame = c->frame;
    while (!accept(c, '}')) {
        if (c->t.kind == K_EOF) fail(c, "'}' is missing at the end of '%.*s'", c->func->len, c->func->name);
        if (starts_type(c)) declaration(c, scope);
        else statement(c);
        if (c->depth) fail(c, "internal error (stack %d)", c->depth);
    }
    c->syms = scope;
    c->tags = tags;
    c->frame = frame;
}

/* The jump back also counts the time, so a stuck loop is reported at its first line. */
static void repeat(cc_t *c, u32 top, int line) 
{
    const u32 at = emit(c, OP_LOOP, (i32)top);      /* may move p->lines */
    c->p->lines[at] = (u16)CZ_MIN(line, 65535);
}

static void loop_body(cc_t *c, patch_t **brk, patch_t **cont)
{
    patch_t **b = c->brk, **k = c->cont;
    c->brk = brk;
    c->cont = cont;
    statement(c);
    c->brk = b;
    c->cont = k;
}

static void statement(cc_t *c)
{
    const int line = c->t.line;
    enter(c);
    val_t v;
    patch_t *brk = NULL, *cont = NULL;
    if (accept(c, '{')) block(c);
    else if (accept(c, ';')) { }
    else if (accept_word(c, "if")) {
        expect(c, '(');
        const i64 no = condition(c);
        expect(c, ')');
        statement(c);
        if (accept_word(c, "else")) {
            const u32 end = emit(c, OP_JMP, 0);
            if (no >= 0) land(c, (u32)no);
            statement(c);
            land(c, end);
        } else if (no >= 0) land(c, (u32)no);
    } else if (accept_word(c, "while")) {
        expect(c, '(');
        const u32 top = here(c);
        const i64 no = condition(c);
        expect(c, ')');
        loop_body(c, &brk, &cont);
        land_all(c, cont);
        repeat(c, top, line);
        if (no >= 0) land(c, (u32)no);
        land_all(c, brk);
    } else if (accept_word(c, "do")) {
        const u32 top = here(c);
        loop_body(c, &brk, &cont);
        if (!accept_word(c, "while")) fail(c, "expected 'while' after do");
        expect(c, '(');
        land_all(c, cont);
        const i64 no = condition(c);
        expect(c, ')');
        expect(c, ';');
        repeat(c, top, line);
        if (no >= 0) land(c, (u32)no);
        land_all(c, brk);
    } else if (accept_word(c, "for")) {
        sym_t *scope = c->syms;
        const u32 frame = c->frame;
        expect(c, '(');
        if (starts_type(c)) declaration(c, scope);
        else {
            if (!is(c, ';')) { expr(c, &v); discard(c, &v); }
            expect(c, ';');
        }
        const u32 top = here(c);
        const i64 no = is(c, ';') ? -1 : condition(c);
        expect(c, ';');
        /* the step runs after the body: read past it now, compile it then */
        const mark_t *step_at = is(c, ')') ? NULL : mark(c);
        for (int open = 0; open || !is(c, ')'); next(c)) {
            if (c->t.kind == K_EOF || is(c, ';') || is(c, '{') || is(c, '}')) { expect(c, ')'); }
            open += is(c, '(') ? 1 : is(c, ')') ? -1 : 0;
        }
        expect(c, ')');
        loop_body(c, &brk, &cont);
        land_all(c, cont);
        if (step_at) {
            const mark_t *after = mark(c);
            back(c, step_at);
            expr(c, &v);
            discard(c, &v);
            if (!is(c, ')')) expect(c, ')');
            back(c, after);
        }
        repeat(c, top, line);
        if (no >= 0) land(c, (u32)no);
        land_all(c, brk);
        c->syms = scope;
        c->frame = frame;
    } else if (accept_word(c, "switch")) {
        const u32 frame = c->frame;
        const i32 tmp = local(c, &t_int);
        expect(c, '(');
        expr(c, &v);
        decay(c, &v);
        if (!is_int(v.type)) fail(c, "switch needs an integer");
        rvalue(c, &v);
        emit(c, OP_STL, tmp);
        expect(c, ')');
        const u32 go = emit(c, OP_JMP, 0);
        case_t *cases = NULL, **oc = c->cases;
        i32 dflt = -1, *od = c->dflt;
        c->cases = &cases;
        c->dflt = &dflt;
        loop_body(c, &brk, c->cont);
        c->cases = oc;
        c->dflt = od;
        jump_to(c, &brk);
        land(c, go);
        for (case_t *k = cases; k; k = k->next) {
            emit(c, OP_LDL, tmp);
            push_const(c, (tgl_cell_t){ .i = k->value });
            emit(c, OP_EQ, 0);
            emit(c, OP_JNZ, (i32)k->at);
        }
        if (dflt >= 0) emit(c, OP_JMP, dflt);
        land_all(c, brk);
        c->frame = frame;
    } else if (word(c, "case") || word(c, "default")) {
        if (!c->cases) fail(c, "'%.*s' outside switch", c->t.len, c->t.s);
        if (accept_word(c, "default")) {
            if (*c->dflt >= 0) fail(c, "two default labels");
            *c->dflt = (i32)here(c);
        } else {
            next(c);
            case_t *k = arena(c, sizeof(*k));
            k->value = const_int(c);
            for (case_t *o = *c->cases; o; o = o->next) if (o->value == k->value) fail(c, "the case is used twice");
            k->at = here(c);
            k->next = *c->cases;
            *c->cases = k;
        }
        expect(c, ':');
        if (!is(c, '}')) statement(c);
    } else if (word(c, "break") || word(c, "continue")) {
        patch_t **list = word(c, "break") ? c->brk : c->cont;
        if (!list) fail(c, "'%.*s' outside a loop", c->t.len, c->t.s);
        next(c);
        expect(c, ';');
        jump_to(c, list);
    } else if (accept_word(c, "return")) {
        if (c->func->type->kind == T_VOID) {
            if (!is(c, ';')) fail(c, "a void function cannot return a value");
            emit(c, OP_RET, 0);
        } else {
            if (is(c, ';')) fail(c, "'%.*s' must return a value", c->func->len, c->func->name);
            expr(c, &v);
            convert(c, &v, c->func->type, false);
            rvalue(c, &v);
            emit(c, OP_RETV, 0);
        }
        expect(c, ';');
    } else if (word(c, "goto") || word(c, "asm")) fail(c, "'%.*s' is not supported", c->t.len, c->t.s);
    else if (word(c, "else")) fail(c, "'else' without 'if'");
    else if (starts_type(c)) fail(c, "a declaration needs { } here");
    else {
        expr(c, &v);
        discard(c, &v);
        expect(c, ';');
    }
    leave(c);
}

static void function(cc_t *c, type_t *ret, const token_t *name)
{
    if (ret->kind == T_STRUCT || ret->kind == T_ARRAY) fail_at(c, name->line, name->col, "a function cannot return a %s; pass a pointer", type_name(ret));
    for (u32 i = 0; i < tgl_native_count; i++)
        if (same(name->s, name->len, tgl_natives[i].name, (int)strlen(tgl_natives[i].name)))
            fail_at(c, name->line, name->col, "'%.*s' is a built-in function", name->len, name->s);
    type_t *types[16];
    token_t names[16];
    int n = 0;
    expect(c, '(');
    if (word(c, "void")) {
        const mark_t *m = mark(c);
        next(c);
        if (!is(c, ')')) back(c, m);
    }
    while (!is(c, ')')) {
        if (n) expect(c, ',');
        if (n == 16) fail(c, "a function has at most 16 parameters");
        type_t *t = base_type(c, NULL, NULL);
        while (accept(c, '*')) { t = ptr_to(c, t); accept_word(c, "const"); }
        names[n] = (token_t){ .s = "", .line = c->t.line, .col = c->t.col };
        if (c->t.kind == K_ID) { names[n] = c->t; next(c); }
        t = dimensions(c, t);
        if (t->kind == T_ARRAY) t = ptr_to(c, t->base);
        if (t->kind == T_STRUCT) fail(c, "pass a pointer to the struct");
        if (t->kind == T_VOID) fail(c, "a parameter cannot be void");
        types[n++] = t;
    }
    expect(c, ')');
    sym_t *f = lookup(c, name->s, name->len);
    if (f) {
        bool match = f->kind == S_FUNC && f->nparams == n && f->type->kind == ret->kind;
        for (int i = 0; match && i < n; i++) match = f->params[i]->kind == types[i]->kind;
        if (!match) fail_at(c, name->line, name->col, "'%.*s' is declared differently on line %d", name->len, name->s, f->line);
        if (f->defined && is(c, '{')) fail_at(c, name->line, name->col, "'%.*s' is defined twice", name->len, name->s);
    } else {
        f = declare(c, name, S_FUNC, ret);
        f->params = arena(c, sizeof(type_t *) * 16);
        memcpy(f->params, types, sizeof(type_t *) * (u32)n);
        f->nparams = n;
        grow(c, (void **)&c->p->funcs, &c->cap_funcs, c->p->nfuncs + 1, sizeof(tgl_func_t));
        f->off = (i32)c->p->nfuncs;
        c->p->funcs[c->p->nfuncs++] = (tgl_func_t){ .params = (u16)n, .line = name->line };
    }
    if (accept(c, ';')) return;
    sym_t *scope = c->syms;
    f->defined = true;
    c->func = f;
    c->fi = f->off;
    c->frame = 0;
    c->depth = 0;
    c->p->funcs[c->fi].entry = here(c);
    c->p->funcs[c->fi].line = name->line;
    for (int i = 0; i < n; i++) {
        const i32 off = local(c, &t_int);       /* one cell each              */
        if (names[i].len) {
            sym_t *y = declare(c, &names[i], S_VAR, types[i]);
            y->off = off;
        }
    }
    expect(c, '{');
    block(c);
    if (ret->kind == T_VOID) emit(c, OP_RET, 0);
    else {                              /* fell off the end: return 0         */
        emit(c, OP_CONST, 0);
        emit(c, OP_RETV, 0);
    }
    c->p->funcs[c->fi].end = c->p->ncode;
    c->p->funcs[c->fi].value = ret->kind != T_VOID;
    c->func = NULL;
    c->syms = scope;
}

static void unit(cc_t *c)
{
    while (c->t.kind != K_EOF) {
        if (accept(c, ';')) continue;
        bool td = false, st = false;
        type_t *base = base_type(c, &td, &st);
        if (accept(c, ';')) continue;
        for (;;) {
            token_t name;
            type_t *t = declarator(c, base, &name);
            if (is(c, '(') && !td) { function(c, t, &name); break; }
            if (td) declare(c, &name, S_TYPEDEF, t);
            else variable(c, t, &name, false, NULL);
            if (accept(c, ',')) continue;
            expect(c, ';');
            break;
        }
    }
    for (sym_t *y = c->syms; y; y = y->next)
        if (y->kind == S_FUNC && !y->defined)
            fail_at(c, y->line, y->col, "'%.*s' is declared but not defined", y->len, y->name);
    static const char *const names[2][2] = { {"setup", "init"}, {"draw", "display"} };
    int *const out[2] = { &c->p->setup, &c->p->draw };
    for (int i = 0; i < 2; i++) {
        *out[i] = -1;
        for (int k = 0; k < 2 && *out[i] < 0; k++) {
            sym_t *y = lookup(c, names[i][k], (int)strlen(names[i][k]));
            if (!y || y->kind != S_FUNC) continue;
            if (y->nparams > i || (y->nparams && y->params[0]->kind != T_F32))
                fail_at(c, y->line, y->col, i ? "use 'void draw(float t)' or 'void draw(void)'" : "'%s' takes no parameters", names[i][k]);
            *out[i] = y->off;
            if (i) c->p->draw_t = y->nparams == 1;
        }
    }
    if (c->p->draw < 0) fail_at(c, 1, 1, "define 'void draw(float t)'; it is called once per frame");
}

tgl_prog_t *tgl_compile_stack(const char *src, size_t len, tgl_error_t *err)
{
    memset(err, 0, sizeof(*err));
    if (len > TGL_SOURCE_MAX) {
        snprintf(err->msg, sizeof(err->msg), "the source is larger than %u KiB", TGL_SOURCE_MAX >> 10);
        return NULL;
    }
    cc_t *c = cz_calloc(1, sizeof(*c));
    tgl_prog_t *p = cz_calloc(1, sizeof(*p));
    if (!c || !p) {
        strlcpy(err->msg, "out of memory", sizeof(err->msg));
        cz_free(c);
        cz_free(p);
        return NULL;
    }
    c->err = err;
    c->p = p;
    c->lx = (lexer_t){ .p = src, .end = src + len, .bol = src, .line = 1 };
    c->t.line = c->t.col = 1;
    bool ok = false;
    if (!setjmp(c->jump)) {
        next(c);
        unit(c);
        ok = true;
    }
    for (chunk_t *k = c->chunks, *n; k; k = n) { n = k->next; cz_free(k); }
    cz_free(c);
    if (ok) return p;
    tgl_prog_free(p);
    return NULL;
}

tgl_prog_t *tgl_compile(const char *src, size_t len, tgl_error_t *err)
{
    tgl_prog_t *p = tgl_compile_stack(src, len, err);
    if (p && !tgl_lower(p, err)) { tgl_prog_free(p); p = NULL; }
    return p;
}

void tgl_prog_free(tgl_prog_t *p)
{
    if (!p) return;
    cz_free(p->code);
    cz_free(p->ins);
    cz_free(p->k);
    cz_free(p->lines);
    cz_free(p->data);
    cz_free(p->funcs);
    cz_free(p);
}
