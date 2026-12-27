/* TinyGL sketches: the interpreter of the register code (tgl_priv.h).
 *
 * The compiler is trusted, the sketch is not: every pointer, array index,
 * division, call depth and stack is checked, and loops and calls count down
 * to a poll that yields, watches the time limit and can stop the sketch. */
#include "tgl_priv.h"
#include <cz/mem.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define FUEL 512            /* loops and calls between two polls */
#ifdef __aarch64__
#define JIT_RUNS 1
#else
#define JIT_RUNS 0          /* the host suite builds the code, no more */
#endif

int tgl_vm_init(tgl_vm_t *vm, const tgl_prog_t *p)
{
    vm->p = p;
    /* a multiple of 4 KiB is one compare in jit.c, which may touch 3 bytes past the end */
    vm->size = TGL_NULL + ((p->ndata + 4095u) & ~4095u) + TGL_STACK;
    vm->mem = cz_calloc(1, vm->size + 16u);
    vm->calls = cz_calloc(TGL_DEPTH, sizeof(*vm->calls));
    if (!vm->mem || !vm->calls) { tgl_vm_free(vm); return -CZ_ENOMEM; }
    if (p->ninit) memcpy(vm->mem + TGL_NULL, p->data, p->ninit);
    if (!vm->interpret && p->ins) tgl_jit(vm);
    vm->native = JIT_RUNS && vm->jit;
    return 0;
}

void tgl_vm_free(tgl_vm_t *vm)
{
    cz_free(vm->mem);
    cz_free(vm->calls);
#ifdef __aarch64__
    if (vm->jit) cz_exec_remove(vm->jit, vm->jit_bytes);
#endif
    cz_free(vm->jit);
    cz_free(vm->jit_at);
    cz_free(vm->save);
    vm->jit = vm->jit_at = NULL;
    vm->save = NULL;
    vm->mem = NULL;
    vm->calls = NULL;
}

void tgl_trap(tgl_vm_t *vm, const char *fmt, ...)
{
    if (vm->trapped) return;            /* the first reason counts            */
    vm->trapped = true;
    vm->placed = false;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(vm->err.msg, sizeof(vm->err.msg), fmt, ap);
    va_end(ap);
    vm->err.line = vm->pc < vm->p->nins ? vm->p->lines[vm->pc] : 0;
    vm->err.col = 1;
}

void *tgl_mem(tgl_vm_t *vm, u32 addr, u32 bytes)
{
    if (addr >= TGL_NULL && addr <= vm->size && bytes <= vm->size - addr) return vm->mem + addr;
    if (addr < TGL_NULL) tgl_trap(vm, "null pointer");
    else tgl_trap(vm, "pointer outside the sketch's memory");
    return NULL;
}

static i32 to_int(float f) { return f != f ? 0 : f <= -2147483648.f ? INT32_MIN : f >= 2147483648.f ? INT32_MAX : (i32)f; }
static u32 to_uint(float f) { return !(f > 0) ? 0 : f >= 4294967296.f ? 0xffffffffu : (u32)f; }

int tgl_vm_call(tgl_vm_t *vm, int func, const tgl_cell_t *args, u32 nargs)
{
    static const void *const go[] = {
#define X(n, t, e) &&L_##n, &&L_##n##K,
        TGL_BIN(X) TGL_DIV(X)
#undef X
#define X(n, t, e) &&L_C##n, &&L_C##n##K,
        TGL_CMP(X)
#undef X
#define X(n, t, e) &&L_J##n, &&L_J##n##K, &&L_J##n##P, &&L_J##n##KP,
        TGL_CMP(X)
#undef X
        &&L_JZ, &&L_JZ, &&L_JZP, &&L_JZP, &&L_JNZ, &&L_JNZ, &&L_JNZP, &&L_JNZP,
#define X(n) &&L_##n,
        TGL_UNARY(X) TGL_REST(X)
#undef X
    };
    const tgl_prog_t *p = vm->p;
    const u64 *const code = p->ins, *pc;
    const tgl_cell_t *const k = p->k;
    u8 *const mem = vm->mem;
    const u64 size = vm->size;
    tgl_cell_t *r;                      /* registers: the current frame      */
    u32 frame = TGL_NULL + ((p->ndata + 15u) & ~15u);       /* the next one  */
    u32 depth = 0;
    int fuel = FUEL;
    u64 w;
    const tgl_func_t *f = &p->funcs[func];
    if (vm->trapped) return -1;
    const bool machine = vm->native && nargs <= 1;
    if (frame + (u64)f->total > size) { vm->pc = f->entry; tgl_trap(vm, "the stack is full"); return -1; }
    if (machine) return tgl_jit_call(vm, func, args, nargs);
    r = (tgl_cell_t *)(mem + frame);
    memset(r, 0, f->frame);
    if (nargs) memcpy(r, args, nargs * sizeof(*r));
    vm->calls[0].func = (u32)func;
    frame += f->total;
    pc = code + f->entry;

#define A       ((u32)(w >> 16) & 0xffffu)
#define B       ((u32)(w >> 32) & 0xffffu)
#define C       ((u32)(w >> 48))
#define IMM     ((u32)(w >> 32))
#define GOAL    (code + ((u32)(w >> 48) | ((u32)w & 0xff00u) << 8))
#define NEXT    do { w = *pc++; goto *go[w & 255u]; } while (0)
#define HERE    (vm->pc = (u32)(pc - 1 - code))
#define TRAP(...) do { HERE; tgl_trap(vm, __VA_ARGS__); return -1; } while (0)
#define ADDR(q, a, n) do { \
        const u32 a_ = (a); \
        if (__builtin_expect(a_ < TGL_NULL || (u64)a_ + (n) > size, 0)) { \
            HERE; \
            tgl_mem(vm, a_, (n)); \
            return -1; \
        } \
        (q) = mem + a_; } while (0)
#define POLL    do { if (__builtin_expect(--fuel <= 0, 0)) { \
        fuel = FUEL; \
        HERE; \
        if (vm->poll && vm->poll(vm)) { tgl_trap(vm, "stopped"); return -1; } } } while (0)
    NEXT;

#define X(n, t, e) \
L_##n:      { const __typeof__(r->t) a = r[B].t, b = r[C].t; r[A].t = (e); NEXT; } \
L_##n##K:   { const __typeof__(r->t) a = r[B].t, b = k[C].t; r[A].t = (e); NEXT; }
    TGL_BIN(X)
#undef X
#define X(n, t, e) \
L_##n:      { const __typeof__(r->t) a = r[B].t, b = r[C].t; if (!b) TRAP("division by zero"); r[A].t = (e); NEXT; } \
L_##n##K:   { const __typeof__(r->t) a = r[B].t, b = k[C].t; if (!b) TRAP("division by zero"); r[A].t = (e); NEXT; }
    TGL_DIV(X)
#undef X
#define X(n, t, e) \
L_C##n:     { const __typeof__(r->t) a = r[B].t, b = r[C].t; r[A].i = (e); NEXT; } \
L_C##n##K:  { const __typeof__(r->t) a = r[B].t, b = k[C].t; r[A].i = (e); NEXT; } \
L_J##n:     { const __typeof__(r->t) a = r[A].t, b = r[B].t; if (e) pc = GOAL; NEXT; } \
L_J##n##K:  { const __typeof__(r->t) a = r[A].t, b = k[B].t; if (e) pc = GOAL; NEXT; } \
L_J##n##P:  { const __typeof__(r->t) a = r[A].t, b = r[B].t; if (e) { POLL; pc = GOAL; } NEXT; } \
L_J##n##KP: { const __typeof__(r->t) a = r[A].t, b = k[B].t; if (e) { POLL; pc = GOAL; } NEXT; }
    TGL_CMP(X)
#undef X
L_JZ:       if (!r[A].i) pc = GOAL;
            NEXT;
L_JNZ:      if (r[A].i) pc = GOAL;
            NEXT;
L_JZP:      if (!r[A].i) { POLL; pc = GOAL; }
            NEXT;
L_JNZP:     if (r[A].i) { POLL; pc = GOAL; }
            NEXT;
L_JMP:      pc = GOAL; NEXT;
L_LOOP:     POLL;
            pc = GOAL;
            NEXT;

L_NEG:      r[A].u = 0u - r[B].u; NEXT;
L_NOT:      r[A].u = ~r[B].u; NEXT;
L_LNOT:     r[A].i = !r[B].i; NEXT;
L_NEGF:     r[A].f = -r[B].f; NEXT;
L_I2F:      r[A].f = (float)r[B].i; NEXT;
L_U2F:      r[A].f = (float)r[B].u; NEXT;
L_F2I:      r[A].i = to_int(r[B].f); NEXT;
L_F2U:      r[A].u = to_uint(r[B].f); NEXT;
L_BOOL:     r[A].i = r[B].i != 0; NEXT;
L_BOOLF:    r[A].i = r[B].f != 0; NEXT;
L_SX8:      r[A].i = (i8)r[B].u; NEXT;
L_ZX8:      r[A].u = (u8)r[B].u; NEXT;
L_SX16:     r[A].i = (i16)r[B].u; NEXT;
L_ZX16:     r[A].u = (u16)r[B].u; NEXT;

L_MOV:      r[A] = r[B]; NEXT;
L_MOVI:     r[A].u = IMM; NEXT;
L_LEA:      r[A].u = (u32)((u8 *)r - mem) + IMM; NEXT;
L_ADDI:     r[A].u = r[B].u + (u32)(i32)(i16)C; NEXT;
L_RSUBFK:   r[A].f = k[C].f - r[B].f; NEXT;
L_RDIVFK:   r[A].f = tgl_divf(k[C].f, r[B].f); NEXT;

#define AT      (r[B].u + (u32)(i32)(i16)C)
#define LOADS(name, type, field) \
L_LD##name: { u8 *q; type v; ADDR(q, AT, sizeof(v)); memcpy(&v, q, sizeof(v)); r[A].field = v; NEXT; } \
L_LN##name: { type v; memcpy(&v, mem + AT, sizeof(v)); r[A].field = v; NEXT; } \
L_LG##name: { type v; memcpy(&v, mem + IMM, sizeof(v)); r[A].field = v; NEXT; }
    LOADS(32, u32, u) LOADS(U8, u8, u) LOADS(I8, i8, i) LOADS(U16, u16, u) LOADS(I16, i16, i)
#define STORES(name, type) \
L_ST##name: { u8 *q; const type v = (type)r[A].u; ADDR(q, AT, sizeof(v)); memcpy(q, &v, sizeof(v)); NEXT; } \
L_SN##name: { const type v = (type)r[A].u; memcpy(mem + AT, &v, sizeof(v)); NEXT; } \
L_SG##name: { const type v = (type)r[A].u; memcpy(mem + IMM, &v, sizeof(v)); NEXT; }
    STORES(32, u32) STORES(16, u16) STORES(8, u8)

#define RANGE(i, n) do { if (__builtin_expect((i) >= (n), 0)) \
        TRAP("index %d is outside the array (0..%d)", (int)(i), (int)(n) - 1); } while (0)
L_CHK:      RANGE(r[A].u, IMM); NEXT;
L_IDX:      r[A].u = r[B].u + r[C].u * ((u32)w >> 8 & 255u); NEXT;
L_ELEM:     { const u32 i = r[C].u; RANGE(i, (u32)(*pc >> 32)); r[A].u = r[B].u + (u32)pc[0] + i * (u32)pc[1]; pc += 2; NEXT; }
L_ELEMK:    { const u32 i = r[C].u; RANGE(i, (u32)(*pc >> 32)); r[A].u = (u32)*pc++ + i * B; NEXT; }
L_ELEMF:    { const u32 i = r[C].u; RANGE(i, (u32)(*pc >> 32)); r[A].u = (u32)((u8 *)r - mem) + (u32)*pc++ + i * B; NEXT; }
L_LDEK:     { const u32 i = r[C].u; RANGE(i, (u32)(*pc >> 32)); memcpy(&r[A], mem + (u32)*pc++ + i * B, 4); NEXT; }
L_LDEF:     { const u32 i = r[C].u; RANGE(i, (u32)(*pc >> 32)); memcpy(&r[A], (u8 *)r + (u32)*pc++ + i * B, 4); NEXT; }
L_COPY:     { const u32 n = (u32)*pc; u8 *d, *s; ADDR(s, r[B].u, n); ADDR(d, r[A].u, n); pc++; memmove(d, s, n); NEXT; }
L_ZERO:     { u8 *d; ADDR(d, r[A].u, IMM); memset(d, 0, IMM); NEXT; }
L_INC: {
        const u32 kind = (u32)w >> 8 & 15u;     /* the compiler's T_* numbers */
        const u32 n = kind <= 3 ? 1 : kind <= 5 ? 2 : 4;
        u8 *q;
        u32 v = 0;
        ADDR(q, r[B].u, n);
        memcpy(&v, q, n);
        if (kind == 2) v = (u32)(i32)(i8)v;
        if (kind == 4) v = (u32)(i32)(i16)v;
        const u32 old = v;
        v += (u32)*pc++;
        if (kind == 2) v = (u32)(i32)(i8)v;
        if (kind == 3) v = (u8)v;
        if (kind == 4) v = (u32)(i32)(i16)v;
        if (kind == 5) v = (u16)v;
        memcpy(q, &v, n);
        r[A].u = w & 16u << 8 ? old : v;
        NEXT;
    }
L_INCF: {
        u8 *q;
        float v;
        ADDR(q, r[B].u, 4);
        memcpy(&v, q, 4);
        const float old = v;
        v += (float)(i32)(u32)*pc++;
        memcpy(q, &v, 4);
        r[A].f = w & 16u << 8 ? old : v;
        NEXT;
    }

#define OPERAND(i) ({ const u32 o = (u32)(pc[(i) >> 2] >> (16 * ((i) & 3u))) & 0xffffu; o & 0x8000u ? k[o & 0x7fffu] : r[o]; })
L_CALL: {
        POLL;
        f = &p->funcs[B];
        const u32 n = C;
        if (depth + 1 >= TGL_DEPTH) TRAP("calls are nested too deep (endless recursion?)");
        if (frame + (u64)f->total > size) TRAP("the stack is full (endless recursion?)");
        tgl_cell_t *to = (tgl_cell_t *)(mem + frame);
        for (u32 i = 0; i < n; i++) to[i] = OPERAND(i);
        memset(to + n, 0, f->frame - n * 4u);
        vm->calls[depth].pc = (u32)(pc - code) + (n + 3u) / 4u;
        vm->calls[depth].fp = (u32)((u8 *)r - mem);
        vm->calls[depth].dst = A;
        vm->calls[++depth].func = B;
        r = to;
        frame += f->total;
        pc = code + f->entry;
        NEXT;
    }
    {
        tgl_cell_t v;
L_RET:      v = r[B];
            goto leave;
L_RETK:     v = k[B];
            goto leave;
L_RET0:     v.u = 0;
leave:
            if (!depth) return 0;
            f = &p->funcs[vm->calls[depth].func];
            frame -= f->total;
            depth--;
            r = (tgl_cell_t *)(mem + vm->calls[depth].fp);
            pc = code + vm->calls[depth].pc;
            if (f->value) r[vm->calls[depth].dst] = v;
            NEXT;
    }
    {
        u32 floats;
L_NATIVE:   floats = 0;
            HERE;
            goto native;
L_NATIVEF:  HERE;
            floats = (u32)*pc++;
native:;
            const u32 n = C;
            tgl_cell_t arg[32], v = { .u = 0 };
            for (u32 i = 0; i < n; i++) arg[i] = OPERAND(i);
            pc += (n + 3u) / 4u;
            const tgl_native_t *t = &tgl_natives[B];
            t->fn(vm, arg, &v, n, floats);
            if (__builtin_expect(vm->trapped, 0)) return -1;
            if (t->sig[0] != 'v') r[A] = v;
            NEXT;
    }
}
