/* The CZ_HEAVY_COMPILE workload: a small compiler, shaped like `make -j`.
 *
 *   file unit     source text -> tokens -> AST with constant folding ->
 *                 register code, symbol table and relocations (an "object")
 *   package unit  links the objects of 16 files and runs the result in a VM
 *   program unit  combines all packages
 *
 * Compilers want malloc and global state, and pool units may have neither:
 * each core has an arena, which a unit resets when it starts, and everything
 * else is in the unit's own object slot.  Files differ a lot in size.
 *
 * The language is a subset of C (u32 only; no pointers, division or side
 * effects in expressions), so the host test can give the same sources to the
 * host's C compiler and compare what the programs return. */
#include "compile.h"
#include <string.h>

#define SRC_MAX    (32u * 1024u)
#define CODE_MAX   8192u                 /* words per file      */
#define FUNCS_MAX  64u
#define ARENA_SIZE (1024u * 1024u)
#define CORES      4
#define LOCALS_MAX 64
#define ENTRY_ARG  7u

typedef struct { u32 name, at; } ref_t;      /* name: hash of the identifier */
typedef struct {
    u32   src_len;                           /* 0: did not fit */
    u32   err;                               /* line of the first error */
    u32   ncode, nsyms, nrels;
    ref_t syms[FUNCS_MAX], rels[FUNCS_MAX];
    u32   code[CODE_MAX];
    char  src[SRC_MAX];
} obj_t;

struct compile_mem {
    u8    arena[CORES][ARENA_SIZE] CZ_ALIGNED(64);
    struct { u32 value, steps, ok; } pkg[COMPILE_PKGS * 8];
    obj_t obj[];
};

static u32 mix(u32 h, u32 v) { return (h ^ v) * 16777619u; }
#define MIX_INIT 2166136261u

/* ---- arena ---------------------------------------------------------------- */
typedef struct { u8 *p, *end; } arena_t;

static void *arena_get(arena_t *a, size_t n)
{
    n = (n + 7u) & ~(size_t)7u;
    if (n > (size_t)(a->end - a->p))
        return NULL;
    void *r = a->p;
    a->p += n;
    return r;
}

/* ---- source generator (core 0, once) -------------------------------------- */
typedef struct {
    char *s;
    u32   n;
    u64   rng;
    int   pkg, file, func;
    int   nvars, next_var;
    int   var[LOCALS_MAX];                   /* the numbers of those in scope */
    int   loops;
    bool  called;
} gen_t;

static u32 rnd(gen_t *g, u32 n)
{
    g->rng ^= g->rng >> 12;
    g->rng ^= g->rng << 25;
    g->rng ^= g->rng >> 27;
    return (u32)((g->rng * 0x2545F4914F6CDD1Dull) >> 33) % n;
}

static void out(gen_t *g, const char *s)
{
    while (*s) {
        if (g->n < SRC_MAX)
            g->s[g->n] = *s;
        g->n++;
        s++;
    }
}

static char *utoa10(u32 v, char *end)        /* end: past the last character */
{
    *--end = 0;
    do
        *--end = (char)('0' + v % 10);
    while (v /= 10);
    return end;
}

static void out_u(gen_t *g, u32 v)
{
    char b[12];
    out(g, utoa10(v, b + sizeof b));
}

static void out_func(gen_t *g, int file, int func)       /* func -1: the last one */
{
    out(g, "p");
    out_u(g, (u32)g->pkg);
    out(g, "_file");
    out_u(g, (u32)file);
    out(g, func < 0 ? "_end" : "_fn");
    if (func >= 0)
        out_u(g, (u32)func);
}

static void out_var(gen_t *g, int v)
{
    out(g, "val");
    out_u(g, (u32)v);
}

static void gen_cmp(gen_t *g, int depth);

static void gen_expr(gen_t *g, int depth)
{
    static const char *const ops[] = { " + ", " - ", " * ", " & ", " | ", " ^ " };
    u32 r = rnd(g, 10);
    if (depth == 0 || r == 0) {
        if (g->nvars && rnd(g, 3)) {
            out_var(g, g->var[rnd(g, (u32)g->nvars)]);
        } else {
            out_u(g, rnd(g, 4) ? rnd(g, 100) : rnd(g, 1000000000));
            out(g, "u");
        }
    } else if (r == 1) {
        out(g, "~");
        gen_expr(g, 0);
    } else if (r == 2) {
        out(g, "(0u + (");
        gen_cmp(g, depth - 1);
        out(g, "))");
    } else if (r == 3) {
        out(g, "(");
        gen_expr(g, depth - 1);
        out(g, rnd(g, 2) ? " << " : " >> ");
        out_u(g, 1 + rnd(g, 15));
        out(g, "u)");
    } else {
        out(g, "(");
        gen_expr(g, depth - 1);
        out(g, ops[rnd(g, 6)]);
        gen_expr(g, depth - 1);
        /* sometimes a third operand, to need the precedences */
        if (rnd(g, 3) == 0) {
            out(g, ops[rnd(g, 6)]);
            gen_expr(g, depth > 1 ? depth - 2 : 0);
        }
        out(g, ")");
    }
}

static void gen_cmp(gen_t *g, int depth)
{
    static const char *const ops[] = { " < ", " == ", " != ", " > " };
    gen_expr(g, depth);
    out(g, ops[rnd(g, 4)]);
    gen_expr(g, depth);
}

static void indent(gen_t *g, int level)
{
    while (level-- > 0)
        out(g, "    ");
}

static int new_var(gen_t *g, int level)      /* "u32 valN = " */
{
    int v = g->next_var++;
    indent(g, level);
    out(g, "u32 ");
    out_var(g, v);
    out(g, " = ");
    return v;
}

static void gen_block(gen_t *g, int level, int stmts);

static void gen_if(gen_t *g, int level)
{
    indent(g, level);
    out(g, "if (");
    gen_cmp(g, 2);
    if (rnd(g, 2)) {
        out(g, rnd(g, 2) ? " && " : " || ");
        gen_cmp(g, 1);
    }
    out(g, ") {\n");
    gen_block(g, level + 1, 1 + (int)rnd(g, 3));
    if (rnd(g, 2)) {
        indent(g, level);
        out(g, "} else {\n");
        gen_block(g, level + 1, 1 + (int)rnd(g, 3));
    }
    indent(g, level);
    out(g, "}\n");
}

static void gen_while(gen_t *g, int level)
{
    /* the counter is not in var[], so nothing else assigns it */
    int v = new_var(g, level);
    out(g, "0u;\n");
    indent(g, level);
    out(g, "while (");
    out_var(g, v);
    out(g, " < ");
    out_u(g, 2 + rnd(g, 6));
    out(g, "u) {\n");
    g->loops++;
    gen_block(g, level + 1, 1 + (int)rnd(g, 3));
    g->loops--;
    indent(g, level + 1);
    out_var(g, v);
    out(g, " = ");
    out_var(g, v);
    out(g, " + 1u;\n");
    indent(g, level);
    out(g, "}\n");
}

static void gen_stmt(gen_t *g, int level)
{
    u32 r = rnd(g, 10);
    if (r < 3 && g->nvars < 20) {
        int v = new_var(g, level);
        gen_expr(g, 3);
        out(g, ";\n");
        g->var[g->nvars++] = v;
        return;
    }
    if (r == 3 && level < 4) {
        gen_if(g, level);
        return;
    }
    if (r == 4 && level < 4 && g->loops < 2) {
        gen_while(g, level);
        return;
    }
    if (r == 5) {
        indent(g, level);
        out(g, "/* a comment, as in real sources: mix the values again */\n");
    }
    indent(g, level);
    out_var(g, g->var[rnd(g, (u32)g->nvars)]);
    out(g, " = ");
    gen_expr(g, 4);
    /* One call per function and none in loops: the run time stays linear.
     * The callee is the previous function, or the last of the previous file. */
    if (!g->called && !g->loops && level == 1 && (g->func || g->file)) {
        g->called = true;
        out(g, " ^ ");
        if (g->func)
            out_func(g, g->file, g->func - 1);
        else
            out_func(g, g->file - 1, -1);
        out(g, "(");
        gen_expr(g, 2);
        out(g, ", ");
        gen_expr(g, 1);
        out(g, ")");
    }
    out(g, ";\n");
}

static void gen_block(gen_t *g, int level, int stmts)
{
    int n = g->nvars;
    while (stmts-- > 0)
        gen_stmt(g, level);
    g->nvars = n;
}

static void gen_file(obj_t *o, int file)
{
    gen_t g = { .s = o->src, .rng = 0x636f6d70696c65ull + (u64)file * 0x9E3779B97F4A7C15ull,
                .pkg = file / COMPILE_FILES, .file = file % COMPILE_FILES };
    u32 r = rnd(&g, 1000), target = 1000 + r * r / 1000 * 22;       /* 1-23 KB, most of them small */
    bool last = false;
    for (g.func = 0; !last; g.func++) {
        last = g.n >= target || g.func == (int)FUNCS_MAX - 1;
        out(&g, "u32 ");
        out_func(&g, g.file, last ? -1 : g.func);
        out(&g, "(u32 val0, u32 val1)\n{\n");
        g.nvars = g.next_var = 2;
        g.var[0] = 0;
        g.var[1] = 1;
        g.called = false;
        gen_block(&g, 1, 3 + (int)rnd(&g, 6));
        while (!g.called && (g.func || g.file))
            gen_block(&g, 1, 1);
        out(&g, "    return ");
        gen_expr(&g, 3);
        out(&g, ";\n}\n\n");
    }
    o->src_len = g.n < SRC_MAX ? g.n : 0;
    if (g.n < SRC_MAX)
        o->src[g.n] = 0;
}

/* ---- lexer ------------------------------------------------------------------ */
enum {
    T_EOF, T_NUM, T_NAME, T_U32, T_WHILE, T_IF, T_ELSE, T_RETURN,
    T_ADD, T_SUB, T_MUL, T_AND, T_OR, T_XOR, T_SHL, T_SHR, T_LT, T_GT, T_EQ, T_NE, T_LAND, T_LOR,
    T_NOT, T_ASSIGN, T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_COMMA, T_SEMI,
    /* AST only */
    N_CALL, N_VAR, N_BLOCK, N_ERROR,
};

typedef struct node {
    u8  op;
    u32 val;                                  /* number, register, name hash */
    struct node *a, *b, *c, *next;
} node_t;

typedef struct {
    obj_t   *o;
    arena_t  mem;
    const char *p;
    u32      line, err;
    int      tok;
    u32      val;                             /* number or name hash */
    u32      local[LOCALS_MAX];               /* names; the index is the register */
    int      nlocals;
    node_t   error_node;                      /* stands in after an error */
} cc_t;

static void fail(cc_t *c)
{
    if (!c->err)
        c->err = c->line;
    c->tok = T_EOF;
    c->p = "";
}

static bool is_name(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
}

static u32 name_hash(const char *s, size_t n)
{
    u32 h = MIX_INIT;
    for (size_t i = 0; i < n; i++)
        h = mix(h, (u8)s[i]);
    return h;
}

static int keyword(const char *s, size_t n)
{
    static const struct { const char *s; u8 len, tok; } kw[] = {
        { "u32", 3, T_U32 }, { "while", 5, T_WHILE }, { "if", 2, T_IF }, { "else", 4, T_ELSE },
        { "return", 6, T_RETURN },
    };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(kw); i++)
        if (kw[i].len == n && !memcmp(kw[i].s, s, n))
            return kw[i].tok;
    return T_NAME;
}

static void next(cc_t *c)
{
    const char *p = c->p;
    for (;;) {
        while (*p == ' ' || *p == '\n')
            c->line += *p++ == '\n';
        if (p[0] != '/' || p[1] != '*')
            break;
        for (p += 2; *p && (p[0] != '*' || p[1] != '/'); p++)
            c->line += *p == '\n';
        if (!*p) {
            fail(c);
            return;
        }
        p += 2;
    }
    char ch = *p;
    if (ch >= '0' && ch <= '9') {
        u32 v = 0;
        while (*p >= '0' && *p <= '9')
            v = v * 10 + (u32)(*p++ - '0');
        c->p = p + (*p == 'u');
        c->val = v;
        c->tok = T_NUM;
        return;
    }
    if (is_name(ch)) {
        const char *s = p;
        while (is_name(*p))
            p++;
        c->tok = keyword(s, (size_t)(p - s));
        if (c->tok == T_NAME)
            c->val = name_hash(s, (size_t)(p - s));
        c->p = p;
        return;
    }
    int t;
    p += ch != 0;
    char ch2 = ch ? *p : 0;
    switch (ch) {
    case 0:   t = T_EOF; break;
    case '+': t = T_ADD; break;
    case '-': t = T_SUB; break;
    case '*': t = T_MUL; break;
    case '^': t = T_XOR; break;
    case '~': t = T_NOT; break;
    case '(': t = T_LPAREN; break;
    case ')': t = T_RPAREN; break;
    case '{': t = T_LBRACE; break;
    case '}': t = T_RBRACE; break;
    case ',': t = T_COMMA; break;
    case ';': t = T_SEMI; break;
    case '&': t = ch2 == '&' ? T_LAND : T_AND; p += t == T_LAND; break;
    case '|': t = ch2 == '|' ? T_LOR : T_OR; p += t == T_LOR; break;
    case '=': t = ch2 == '=' ? T_EQ : T_ASSIGN; p += t == T_EQ; break;
    case '<': t = ch2 == '<' ? T_SHL : T_LT; p += t == T_SHL; break;
    case '>': t = ch2 == '>' ? T_SHR : T_GT; p += t == T_SHR; break;
    default:
        if (ch != '!' || ch2 != '=') {
            fail(c);
            return;
        }
        t = T_NE;
        p++;
        break;
    }
    c->tok = t;
    c->p = p;
}

/* ---- parser ------------------------------------------------------------------ */
static bool accept(cc_t *c, int tok)
{
    if (c->tok != tok)
        return false;
    next(c);
    return true;
}

static void need(cc_t *c, int tok)
{
    if (!accept(c, tok))
        fail(c);
}

static u32 need_name(cc_t *c)
{
    u32 h = c->val;
    need(c, T_NAME);
    return h;
}

/* Never NULL.  After an error every node is the same dummy. */
static node_t *node(cc_t *c, int op, node_t *a, node_t *b, u32 val)
{
    node_t *n = c->err ? NULL : arena_get(&c->mem, sizeof *n);
    if (!n) {
        fail(c);
        c->error_node = (node_t){ .op = N_ERROR };
        return &c->error_node;
    }
    *n = (node_t){ .op = (u8)op, .a = a, .b = b, .val = val };
    return n;
}

static node_t *number(cc_t *c, u32 v) { return node(c, T_NUM, NULL, NULL, v); }

static u32 find_local(cc_t *c, u32 name)
{
    for (int i = c->nlocals - 1; i >= 0; i--)
        if (c->local[i] == name)
            return (u32)i;
    fail(c);
    return 0;
}

/* A new local gets the next register; leaving its block frees it. */
static u32 add_local(cc_t *c, u32 name)
{
    if (c->nlocals == LOCALS_MAX) {
        fail(c);
        return 0;
    }
    c->local[c->nlocals] = name;
    return (u32)c->nlocals++;
}

static u32 eval(int op, u32 a, u32 b)
{
    switch (op) {
    case T_ADD: return a + b;
    case T_SUB: return a - b;
    case T_MUL: return a * b;
    case T_AND: return a & b;
    case T_OR:  return a | b;
    case T_XOR: return a ^ b;
    case T_SHL: return a << (b & 31);
    case T_SHR: return a >> (b & 31);
    case T_LT:  return a < b;
    case T_GT:  return a > b;
    case T_EQ:  return a == b;
    default:    return a != b;
    }
}

static bool commutes(int op)                  /* and is associative */
{
    return op == T_ADD || op == T_MUL || op == T_AND || op == T_OR || op == T_XOR;
}

/* Fold constants and identities.  Expressions have no side effects (a call
 * only computes), so dropping an operand is fine. */
static node_t *binary(cc_t *c, int op, node_t *a, node_t *b)
{
    if (op == T_LAND || op == T_LOR)
        return node(c, op, a, b, 0);
    if (a->op == T_NUM && b->op == T_NUM)
        return number(c, eval(op, a->val, b->val));
    if (a->op == T_NUM && commutes(op)) {     /* constant to the right */
        node_t *t = a;
        a = b;
        b = t;
    }
    if (b->op == T_NUM) {
        if (b->val == 0) {
            if (op == T_ADD || op == T_SUB || op == T_OR || op == T_XOR || op == T_SHL || op == T_SHR)
                return a;
            if (op == T_MUL || op == T_AND)
                return b;
        }
        if (b->val == 1 && op == T_MUL)
            return a;
        if (a->op == op && commutes(op) && a->b->op == T_NUM)      /* (x + 1) + 2 -> x + 3 */
            return binary(c, op, a->a, number(c, eval(op, a->b->val, b->val)));
    }
    if (a->op == N_VAR && b->op == N_VAR && a->val == b->val) {
        if (op == T_SUB || op == T_XOR || op == T_LT || op == T_GT || op == T_NE)
            return number(c, 0);
        if (op == T_AND || op == T_OR)
            return a;
    }
    return node(c, op, a, b, 0);
}

static node_t *expr(cc_t *c, int min_prec);

static node_t *primary(cc_t *c)
{
    u32 v = c->val;
    if (accept(c, T_NUM))
        return number(c, v);
    if (accept(c, T_NOT)) {
        node_t *a = primary(c);
        return a->op == T_NUM ? number(c, ~a->val) : node(c, T_NOT, a, NULL, 0);
    }
    if (accept(c, T_LPAREN)) {
        node_t *n = expr(c, 1);
        need(c, T_RPAREN);
        return n;
    }
    u32 name = need_name(c);
    if (!accept(c, T_LPAREN))
        return node(c, N_VAR, NULL, NULL, c->err ? 0 : find_local(c, name));
    node_t *args = NULL, **tail = &args;      /* a list of cells: a folded node may be shared */
    if (c->tok != T_RPAREN) {
        do {
            node_t *cell = node(c, T_COMMA, expr(c, 1), NULL, 0);
            *tail = cell;
            tail = &cell->next;
        } while (accept(c, T_COMMA));
    }
    need(c, T_RPAREN);
    return node(c, N_CALL, args, NULL, name);
}

static node_t *expr(cc_t *c, int min_prec)
{
    static const u8 prec[N_ERROR + 1] = {
        [T_LOR] = 1, [T_LAND] = 2, [T_OR] = 3, [T_XOR] = 4, [T_AND] = 5, [T_EQ] = 6, [T_NE] = 6,
        [T_LT] = 7, [T_GT] = 7, [T_SHL] = 8, [T_SHR] = 8, [T_ADD] = 9, [T_SUB] = 9, [T_MUL] = 10,
    };
    node_t *a = primary(c);
    while (prec[c->tok] >= min_prec) {
        int op = c->tok;
        next(c);
        a = binary(c, op, a, expr(c, prec[op] + 1));
    }
    return a;
}

static node_t *block(cc_t *c);

static node_t *condition(cc_t *c)
{
    need(c, T_LPAREN);
    node_t *n = expr(c, 1);
    need(c, T_RPAREN);
    return n;
}

static node_t *stmt(cc_t *c)
{
    if (accept(c, T_IF)) {
        node_t *cond = condition(c);
        node_t *n = node(c, T_IF, cond, block(c), 0);
        if (accept(c, T_ELSE))
            n->c = block(c);
        return n;
    }
    if (accept(c, T_WHILE)) {
        node_t *cond = condition(c);
        return node(c, T_WHILE, cond, block(c), 0);
    }
    if (accept(c, T_RETURN)) {
        node_t *e = expr(c, 1);
        need(c, T_SEMI);
        return node(c, T_RETURN, e, NULL, 0);
    }
    bool decl = accept(c, T_U32);
    u32 name = need_name(c);
    need(c, T_ASSIGN);
    node_t *e = expr(c, 1);
    need(c, T_SEMI);
    return node(c, T_ASSIGN, e, NULL, c->err ? 0 : decl ? add_local(c, name) : find_local(c, name));
}

/* val: the registers in use inside the block; temporaries start there. */
static node_t *block(cc_t *c)
{
    node_t *head = NULL, **tail = &head;
    int outer = c->nlocals;
    need(c, T_LBRACE);
    while (c->tok != T_RBRACE && !c->err) {
        node_t *n = stmt(c);
        *tail = n;
        tail = &n->next;
    }
    need(c, T_RBRACE);
    node_t *b = node(c, N_BLOCK, head, NULL, (u32)c->nlocals);
    c->nlocals = outer;
    return b;
}

/* ---- code generator ------------------------------------------------------------ */
/* u32 instructions: op, a, b, c (a byte each); jumps have a 16-bit distance
 * in b:c.  LDK and CALL are followed by a word: the constant, the address.
 * T_ADD..T_NE are the three-register operations. */
enum { I_MOV = 64, I_LDI, I_LDK, I_NOT, I_NEZ, I_JZ, I_JNZ, I_JMP, I_CALL, I_RET };

static void word(cc_t *c, u32 w)
{
    if (c->o->ncode == CODE_MAX)
        fail(c);
    else
        c->o->code[c->o->ncode++] = w;
}

static void ins(cc_t *c, int op, u32 a, u32 b, u32 d)
{
    if ((a | b | d) > 255)
        fail(c);
    word(c, (u32)op << 24 | (a & 255) << 16 | (b & 255) << 8 | (d & 255));
}

static u32 jump(cc_t *c, int op, u32 a)       /* returns the place to patch */
{
    ins(c, op, a, 0, 0);
    return c->o->ncode - 1;
}

static void patch(cc_t *c, u32 at, u32 target)
{
    if (!c->err)
        c->o->code[at] = (c->o->code[at] & 0xFFFF0000u) | ((target - at - 1) & 0xFFFFu);
}

static void gen_to(cc_t *c, const node_t *n, u32 t);

/* Compute n; returns the register that holds it: t, or a local's own.
 * Registers from t on are free. */
static u32 gen_val(cc_t *c, const node_t *n, u32 t)
{
    if (n->op == N_VAR)
        return n->val;
    gen_to(c, n, t);
    return t;
}

static void gen_to(cc_t *c, const node_t *n, u32 t)
{
    if (c->err)
        return;
    switch (n->op) {
    case T_NUM:
        if (n->val < 0x10000) {
            ins(c, I_LDI, t, n->val >> 8, n->val & 255);
        } else {
            ins(c, I_LDK, t, 0, 0);
            word(c, n->val);
        }
        break;
    case N_VAR:
        ins(c, I_MOV, t, n->val, 0);
        break;
    case T_NOT:
        ins(c, I_NOT, t, gen_val(c, n->a, t), 0);
        break;
    case T_LAND:
    case T_LOR: {
        ins(c, I_NEZ, t, gen_val(c, n->a, t), 0);
        u32 j = jump(c, n->op == T_LAND ? I_JZ : I_JNZ, t);
        ins(c, I_NEZ, t, gen_val(c, n->b, t), 0);
        patch(c, j, c->o->ncode);
        break;
    }
    case N_CALL: {
        u32 i = t;                            /* the arguments become the callee's r0.. */
        for (const node_t *a = n->a; a; a = a->next)
            gen_to(c, a->a, i++);
        ins(c, I_CALL, t, 0, 0);
        if (c->o->nrels == FUNCS_MAX) {
            fail(c);
            break;
        }
        c->o->rels[c->o->nrels++] = (ref_t){ n->val, c->o->ncode };
        word(c, 0);
        break;
    }
    default: {
        u32 a = gen_val(c, n->a, t), b = gen_val(c, n->b, a == t ? t + 1 : t);
        ins(c, n->op, t, a, b);
        break;
    }
    }
}

static void gen_stmts(cc_t *c, const node_t *blk)
{
    u32 t = blk->val, j, e, top;
    for (const node_t *n = blk->a; n && !c->err; n = n->next) {
        switch (n->op) {
        case T_ASSIGN:
            /* through a temporary: while the result is computed, the
             * expression may still need the variable's old value */
            e = gen_val(c, n->a, t);
            if (e != n->val)
                ins(c, I_MOV, n->val, e, 0);
            break;
        case T_IF:
            j = jump(c, I_JZ, gen_val(c, n->a, t));
            gen_stmts(c, n->b);
            if (n->c) {
                e = jump(c, I_JMP, 0);
                patch(c, j, c->o->ncode);
                gen_stmts(c, n->c);
                j = e;
            }
            patch(c, j, c->o->ncode);
            break;
        case T_WHILE:
            top = c->o->ncode;
            j = jump(c, I_JZ, gen_val(c, n->a, t));
            gen_stmts(c, n->b);
            patch(c, jump(c, I_JMP, 0), top);
            patch(c, j, c->o->ncode);
            break;
        default:
            ins(c, I_RET, gen_val(c, n->a, t), 0, 0);
            break;
        }
    }
}

static u32 compile_file(obj_t *o, u8 *arena)
{
    cc_t c = { .o = o, .mem = { arena, arena + ARENA_SIZE }, .p = o->src, .line = 1 };
    o->ncode = o->nsyms = o->nrels = 0;
    if (o->src_len)
        next(&c);
    else
        fail(&c);
    /* parse the whole file first, as compilers with whole-file passes do */
    node_t *funcs = NULL, **tail = &funcs;
    while (c.tok != T_EOF && !c.err) {
        need(&c, T_U32);
        u32 name = need_name(&c);
        c.nlocals = 0;
        need(&c, T_LPAREN);
        do {
            need(&c, T_U32);
            add_local(&c, need_name(&c));
        } while (accept(&c, T_COMMA));
        need(&c, T_RPAREN);
        node_t *f = node(&c, N_BLOCK, block(&c), NULL, name);
        *tail = f;
        tail = &f->next;
    }
    for (const node_t *f = funcs; f && !c.err; f = f->next) {
        if (o->nsyms == FUNCS_MAX) {
            fail(&c);
            break;
        }
        o->syms[o->nsyms++] = (ref_t){ f->val, o->ncode };
        gen_stmts(&c, f->a);
    }
    o->err = c.err;
    u32 h = mix(MIX_INIT, c.err);
    for (u32 i = 0; i < o->ncode; i++)
        h = mix(h, o->code[i]);
    return h;
}

/* ---- linker and VM --------------------------------------------------------------- */
#define SYMTAB   4096u                        /* > 2 * 16 * 64, a power of 2 */
#define VM_REGS  (64u * 1024u)
#define VM_CALLS 4096u
#define VM_STEPS 50000000u

static ref_t *lookup(ref_t *tab, u32 name)
{
    u32 i = name & (SYMTAB - 1);
    while (tab[i].name && tab[i].name != name)
        i = (i + 1) & (SYMTAB - 1);
    return &tab[i];
}

/* Run code from pc with the registers r.  False: ran into a limit. */
static bool vm_run(const u32 *code, u32 pc, u32 *r, ref_t *calls, u32 *steps)
{
    u32 *const base = r;
    u32 depth = 0, n = 0;
    while (n++ < VM_STEPS) {
        u32 w = code[pc++], op = w >> 24, a = w >> 16 & 255, b = w >> 8 & 255, c = w & 255;
        u32 distance = (u32)(int16_t)(w & 0xFFFF);
        switch (op) {
        case I_MOV: r[a] = r[b]; break;
        case I_LDI: r[a] = w & 0xFFFF; break;
        case I_LDK: r[a] = code[pc++]; break;
        case I_NOT: r[a] = ~r[b]; break;
        case I_NEZ: r[a] = r[b] != 0; break;
        case I_JZ:  pc += r[a] ? 0 : distance; break;
        case I_JNZ: pc += r[a] ? distance : 0; break;
        case I_JMP: pc += distance; break;
        case I_CALL:                          /* the callee's registers start at r[a] */
            if (depth == VM_CALLS || (u32)(r - base) + a + 256 > VM_REGS)
                return false;
            calls[depth++] = (ref_t){ a, pc + 1 };
            pc = code[pc];
            r += a;
            break;
        case I_RET:
            r[0] = r[a];
            if (!depth) {
                *steps = n;
                return true;
            }
            depth--;
            r -= calls[depth].name;
            pc = calls[depth].at;
            break;
        default:
            r[a] = eval((int)op, r[b], r[c]);
            break;
        }
    }
    return false;
}

void compile_entry_name(int pkg, char o[32])
{
    char b[12];
    strcpy(o, "p");
    strcat(o, utoa10((u32)pkg, b + sizeof b));
    strcat(o, "_file");
    strcat(o, utoa10(COMPILE_FILES - 1, b + sizeof b));
    strcat(o, "_end");
}

static bool link_and_run(compile_mem_t *m, int pkg, u8 *arena, u32 *value, u32 *steps)
{
    arena_t a = { arena, arena + ARENA_SIZE };
    const obj_t *objs = &m->obj[pkg * COMPILE_FILES];
    ref_t *tab = arena_get(&a, SYMTAB * sizeof *tab);
    u32 *regs = arena_get(&a, VM_REGS * sizeof *regs);
    ref_t *calls = arena_get(&a, VM_CALLS * sizeof *calls);
    u32 total = 0, at[COMPILE_FILES];
    memset(tab, 0, SYMTAB * sizeof *tab);
    for (int f = 0; f < COMPILE_FILES; f++) {
        if (objs[f].err)
            return false;
        at[f] = total;
        for (u32 s = 0; s < objs[f].nsyms; s++) {
            ref_t *e = lookup(tab, objs[f].syms[s].name);
            if (e->name)
                return false;                 /* defined twice */
            *e = (ref_t){ objs[f].syms[s].name, total + objs[f].syms[s].at };
        }
        total += objs[f].ncode;
    }
    u32 *code = arena_get(&a, total * sizeof *code);
    if (!code)
        return false;
    for (int f = 0; f < COMPILE_FILES; f++) {
        memcpy(code + at[f], objs[f].code, objs[f].ncode * sizeof *code);
        for (u32 k = 0; k < objs[f].nrels; k++) {
            const ref_t *e = lookup(tab, objs[f].rels[k].name);
            if (!e->name)
                return false;                 /* undefined */
            code[at[f] + objs[f].rels[k].at] = e->at;
        }
    }
    char entry[32];
    compile_entry_name(pkg, entry);
    const ref_t *e = lookup(tab, name_hash(entry, strlen(entry)));
    if (!e->name)
        return false;
    regs[0] = (u32)pkg;
    regs[1] = ENTRY_ARG;
    if (!vm_run(code, e->at, regs, calls, steps))
        return false;
    *value = regs[0];
    return true;
}

/* ---- units --------------------------------------------------------------------- */
size_t compile_mem_size(int pkgs)
{
    return sizeof(compile_mem_t) + (size_t)pkgs * COMPILE_FILES * sizeof(obj_t);
}

void compile_init(void *mem, int pkgs)
{
    compile_mem_t *m = mem;
    for (int f = 0; f < pkgs * COMPILE_FILES; f++)
        gen_file(&m->obj[f], f);
}

int compile_units(int pkgs) { return pkgs * COMPILE_FILES + pkgs + 1; }

u32 compile_unit(void *mem, int pkgs, int i, int core)
{
    compile_mem_t *m = mem;
    int files = pkgs * COMPILE_FILES, k = i - files;
    if (i < files)
        return compile_file(&m->obj[i], m->arena[core]);
    if (k < pkgs) {
        u32 value = 0, steps = 0;
        bool ok = link_and_run(m, k, m->arena[core], &value, &steps);
        m->pkg[k].ok = ok;
        m->pkg[k].value = value;
        m->pkg[k].steps = steps;
        return mix(mix(mix(MIX_INIT, ok), value), steps);
    }
    u32 h = MIX_INIT;
    for (int p = 0; p < pkgs; p++)
        h = mix(mix(h, m->pkg[p].value), m->pkg[p].ok);
    return h;
}

int compile_ndeps(int pkgs, int i)
{
    int k = i - pkgs * COMPILE_FILES;
    return k < 0 ? 0 : k < pkgs ? COMPILE_FILES : pkgs;
}

int compile_succs(int pkgs, int i, int *o)
{
    int files = pkgs * COMPILE_FILES;
    if (i == files + pkgs)
        return 0;
    o[0] = i < files ? files + i / COMPILE_FILES : files + pkgs;
    return 1;
}

const char *compile_source(void *mem, int file, u32 *len)
{
    const obj_t *o = &((compile_mem_t *)mem)->obj[file];
    *len = o->src_len;
    return o->src;
}

bool compile_value(void *mem, int pkgs, int pkg, u32 *value)
{
    const compile_mem_t *m = mem;
    *value = m->pkg[pkg].value;
    return pkg < pkgs && m->pkg[pkg].ok;
}
