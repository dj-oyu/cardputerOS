/* The first interpreter of lib/tgl: it runs the compiler's stack code word by
 * word, without lower.c.  Slow and simple, it is the reference for the
 * register code: ref.c runs every sketch of the suite here too. */
#include "../../../lib/tgl/tgl_priv.h"
#include <string.h>

#define FUEL 512
#define TGL_CELLS 1024u
/* the register code's frames, so that addresses match */
#define TOTAL(f) (((f)->frame + ((f)->cells + 1u) * 4u + 15u) & ~15u)

static i32 to_int(float f) { return f != f ? 0 : f <= -2147483648.f ? INT32_MIN : f >= 2147483648.f ? INT32_MAX : (i32)f; }
static u32 to_uint(float f) { return !(f > 0) ? 0 : f >= 4294967296.f ? 0xffffffffu : (u32)f; }

int ref_vm_call(tgl_vm_t *vm, int func, const tgl_cell_t *args, u32 nargs)
{
    static const void *const go[] = {
#define X(n) &&L_##n,
        TGL_OPS(X)
#undef X
    };
    const tgl_prog_t *p = vm->p;
    const u32 *code = p->code, *pc;
    u8 *mem = vm->mem, *fp;
    static tgl_cell_t cells[TGL_CELLS];
    tgl_cell_t *sp = cells;         /* the next free cell                 */
    u32 frame = TGL_NULL + ((p->ndata + 15u) & ~15u), depth = 0, w;
    int fuel = FUEL;
    const tgl_func_t *f;
    if (vm->trapped) return -1;
    for (u32 i = 0; i < nargs; i++) *sp++ = args[i];

    w = (u32)func << 8;
    pc = code + p->funcs[func].entry;
    goto enter;

#define A       ((i32)w >> 8)
#define NEXT    do { w = *pc++; goto *go[w & 255u]; } while (0)
#define TRAP(...) do { vm->pc = (u32)(pc - 1 - code); tgl_trap(vm, __VA_ARGS__); return -1; } while (0)
#define ADDR(q, a, n) do { \
        const u32 a_ = (a); \
        if (__builtin_expect(a_ < TGL_NULL || (u64)a_ + (n) > vm->size, 0)) { \
            vm->pc = (u32)(pc - 1 - code); \
            tgl_mem(vm, a_, (n)); \
            return -1; \
        } \
        (q) = mem + a_; } while (0)
#define POLL    do { if (__builtin_expect(--fuel <= 0, 0)) { \
        fuel = FUEL; \
        vm->pc = (u32)(pc - 1 - code); \
        if (vm->poll && vm->poll(vm)) { tgl_trap(vm, "stopped"); return -1; } } } while (0)
#define LOAD(type, field) do { u8 *q; type t; ADDR(q, sp[-1].u, sizeof(t)); memcpy(&t, q, sizeof(t)); sp[-1].field = t; NEXT; } while (0)
#define STORE(type, keep) do { u8 *q; ADDR(q, sp[-2].u, sizeof(type)); const type t = (type)sp[-1].u; \
        memcpy(q, &t, sizeof(t)); if (keep) { sp[-2] = sp[-1]; sp--; } else sp -= 2; NEXT; } while (0)
#define BIN(field, e) do { const __typeof__(sp->field) a = sp[-2].field, b = sp[-1].field; sp--; sp[-1].field = (e); NEXT; } while (0)
#define CMP(field, op) do { const bool r = sp[-2].field op sp[-1].field; sp--; sp[-1].i = r; NEXT; } while (0)

L_CONST:   sp->i = A; sp++; NEXT;
L_CONST32: sp->u = *pc++; sp++; NEXT;
L_LEA:     sp->u = (u32)(fp - mem) + (u32)A; sp++; NEXT;
L_LDL:     memcpy(sp, fp + A, 4); sp++; NEXT;
L_STL:     sp--; memcpy(fp + A, sp, 4); NEXT;
L_STLK:    memcpy(fp + A, sp - 1, 4); NEXT;
L_DUP:     sp[0] = sp[-1]; sp++; NEXT;
L_POP:     sp--; NEXT;
L_SWAP:    { const tgl_cell_t t = sp[-1]; sp[-1] = sp[-2]; sp[-2] = t; NEXT; }
L_LD32:    LOAD(u32, u);
L_LDU8:    LOAD(u8, u);
L_LDI8:    LOAD(i8, i);
L_LDU16:   LOAD(u16, u);
L_LDI16:   LOAD(i16, i);
L_ST32:    STORE(u32, false);
L_ST32K:   STORE(u32, true);
L_ST16:    STORE(u16, false);
L_ST16K:   STORE(u16, true);
L_ST8:     STORE(u8, false);
L_ST8K:    STORE(u8, true);
L_COPY:    { u8 *d, *s; ADDR(s, sp[-1].u, (u32)A); ADDR(d, sp[-2].u, (u32)A); memmove(d, s, (u32)A); sp--; NEXT; }
L_ZERO:    { u8 *d; ADDR(d, sp[-1].u, (u32)A); memset(d, 0, (u32)A); NEXT; }
L_ADD:     BIN(u, a + b);
L_SUB:     BIN(u, a - b);
L_MUL:     BIN(u, a * b);
L_DIVI:    if (!sp[-1].i) TRAP("division by zero");
           BIN(i, b == -1 ? (i32)(0u - (u32)a) : a / b);
L_MODI:    if (!sp[-1].i) TRAP("division by zero");
           BIN(i, b == -1 ? 0 : a % b);
L_DIVU:    if (!sp[-1].u) TRAP("division by zero");
           BIN(u, a / b);
L_MODU:    if (!sp[-1].u) TRAP("division by zero");
           BIN(u, a % b);
L_AND:     BIN(u, a & b);
L_OR:      BIN(u, a | b);
L_XOR:     BIN(u, a ^ b);
L_SHL:     BIN(u, a << (b & 31));
L_SHR:     BIN(u, a >> (b & 31));
L_SAR:     BIN(i, a >> (b & 31));
L_NEG:     sp[-1].u = 0u - sp[-1].u; NEXT;
L_NOT:     sp[-1].u = ~sp[-1].u; NEXT;
L_LNOT:    sp[-1].i = !sp[-1].i; NEXT;
L_EQ:      CMP(u, ==);
L_NE:      CMP(u, !=);
L_LT:      CMP(i, <);
L_LE:      CMP(i, <=);
L_GT:      CMP(i, >);
L_GE:      CMP(i, >=);
L_LTU:     CMP(u, <);
L_LEU:     CMP(u, <=);
L_GTU:     CMP(u, >);
L_GEU:     CMP(u, >=);
L_ADDF:    BIN(f, a + b);
L_SUBF:    BIN(f, a - b);
L_MULF:    BIN(f, a * b);
L_DIVF:    BIN(f, b != 0 ? a / b : a == 0 || a != a ? __builtin_nanf("") :
                  !__builtin_signbit(a) == !__builtin_signbit(b) ? __builtin_inff() : -__builtin_inff());
L_NEGF:    sp[-1].f = -sp[-1].f; NEXT;
L_EQF:     CMP(f, ==);
L_NEF:     CMP(f, !=);
L_LTF:     CMP(f, <);
L_LEF:     CMP(f, <=);
L_GTF:     CMP(f, >);
L_GEF:     CMP(f, >=);
L_I2F:     sp[-1].f = (float)sp[-1].i; NEXT;
L_U2F:     sp[-1].f = (float)sp[-1].u; NEXT;
L_I2F1:    sp[-2].f = (float)sp[-2].i; NEXT;
L_U2F1:    sp[-2].f = (float)sp[-2].u; NEXT;
L_F2I:     sp[-1].i = to_int(sp[-1].f); NEXT;
L_F2U:     sp[-1].u = to_uint(sp[-1].f); NEXT;
L_BOOL:    sp[-1].i = sp[-1].i != 0; NEXT;
L_BOOLF:   sp[-1].i = sp[-1].f != 0; NEXT;
L_SX8:     sp[-1].i = (i8)sp[-1].u; NEXT;
L_ZX8:     sp[-1].u = (u8)sp[-1].u; NEXT;
L_SX16:    sp[-1].i = (i16)sp[-1].u; NEXT;
L_ZX16:    sp[-1].u = (u16)sp[-1].u; NEXT;
L_ADDI:    sp[-1].u += (u32)A; NEXT;
L_CHK:     if (__builtin_expect(sp[-1].u >= (u32)A, 0)) TRAP("index %d is outside the array (0..%d)", sp[-1].i, A - 1);
           NEXT;
L_IDX:     sp--; sp[-1].u += sp->u * (u32)A; NEXT;
L_INCL:    { u32 v; memcpy(&v, fp + (w >> 8 & 0xfffu), 4); v += (u32)((i32)w >> 20); memcpy(fp + (w >> 8 & 0xfffu), &v, 4); NEXT; }
L_INC: {
        const int kind = A & 15;        /* the compiler's T_* numbers         */
        const u32 n = kind <= 3 ? 1 : kind <= 5 ? 2 : 4;
        u8 *q;
        u32 v = 0;
        ADDR(q, sp[-1].u, n);
        memcpy(&v, q, n);
        if (kind == 2) v = (u32)(i32)(i8)v;
        if (kind == 4) v = (u32)(i32)(i16)v;
        const u32 old = v;
        v += (u32)(A >> 5);
        if (kind == 2) v = (u32)(i32)(i8)v;
        if (kind == 3) v = (u8)v;
        if (kind == 4) v = (u32)(i32)(i16)v;
        if (kind == 5) v = (u16)v;
        memcpy(q, &v, n);
        sp[-1].u = A & 16 ? old : v;
        NEXT;
    }
L_INCF: {
        u8 *q;
        float v;
        ADDR(q, sp[-1].u, 4);
        memcpy(&v, q, 4);
        const float old = v;
        v += (float)(A >> 5);
        memcpy(q, &v, 4);
        sp[-1].f = A & 16 ? old : v;
        NEXT;
    }
L_JMP:     pc = code + A; NEXT;
L_JZ:      if (!(--sp)->i) pc = code + A;
           NEXT;
L_JNZ:     if ((--sp)->i) pc = code + A;
           NEXT;
L_LOOP:    POLL;
           pc = code + A;
           NEXT;
L_CALL:
    POLL;
    if (depth + 1 >= TGL_DEPTH) TRAP("calls are nested too deep (endless recursion?)");
enter:
    f = &p->funcs[A];
    /* params are on the stack; the callee may need f->cells more */
    if ((u32)(sp - cells) + f->cells + 2u > TGL_CELLS || frame + TOTAL(f) > vm->size)
        TRAP("the stack is full (endless recursion?)");
    vm->calls[depth].pc = (u32)(pc - code);
    vm->calls[depth].fp = depth ? (u32)(fp - mem) : 0;
    vm->calls[depth].func = (u32)A;
    depth++;
    fp = mem + frame;
    sp -= f->params;
    if (f->frame) {
        memcpy(fp, sp, f->params * 4u);
        memset(fp + f->params * 4u, 0, f->frame - f->params * 4u);
    }
    frame += TOTAL(f);
    pc = code + f->entry;
    NEXT;
L_RETV:
L_RET:
    /* a returned value is on top, and the caller's cells are right below */
    depth--;
    frame -= TOTAL(&p->funcs[vm->calls[depth].func]);
    if (!depth) return 0;
    fp = mem + vm->calls[depth].fp;
    pc = code + vm->calls[depth].pc;
    NEXT;
L_NATIVE: {
        const u32 n = *pc & 255u, floats = *pc >> 8;
        tgl_cell_t r = { .u = 0 };
        vm->pc = (u32)(pc - 1 - code);
        pc++;
        sp -= n;
        const tgl_native_t *t = &tgl_natives[A];
        t->fn(vm, sp, &r, n, floats);
        if (__builtin_expect(vm->trapped, 0)) return -1;
        if (t->sig[0] != 'v') *sp++ = r;
        NEXT;
    }
}
