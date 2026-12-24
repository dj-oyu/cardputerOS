/* lib/tgl internals: stack code, register code, program image, VM.
 *
 * compile.c writes stack code in one pass; lower.c turns each function into
 * register code.  jit.c makes machine code of it; vm.c interprets it where
 * that is not possible. */
#pragma once
#include <cz/tgl.h>

/* Stack code.  Instructions are one word: opcode in bits 0-7, signed operand a in 8-31.
 * CONST32 and NATIVE take a second word.  Memory addresses are offsets into
 * the VM's arena; 0..TGL_NULL-1 is never valid. */
#define TGL_OPS(X) \
    X(CONST) X(CONST32) X(LEA) X(LDL) X(STL) X(STLK) X(DUP) X(POP) X(SWAP) \
    X(LD32) X(LDU8) X(LDI8) X(LDU16) X(LDI16) \
    X(ST32) X(ST32K) X(ST16) X(ST16K) X(ST8) X(ST8K) X(COPY) X(ZERO) \
    X(ADD) X(SUB) X(MUL) X(DIVI) X(DIVU) X(MODI) X(MODU) X(AND) X(OR) X(XOR) \
    X(SHL) X(SHR) X(SAR) X(NEG) X(NOT) X(LNOT) \
    X(EQ) X(NE) X(LT) X(LE) X(GT) X(GE) X(LTU) X(LEU) X(GTU) X(GEU) \
    X(ADDF) X(SUBF) X(MULF) X(DIVF) X(NEGF) \
    X(EQF) X(NEF) X(LTF) X(LEF) X(GTF) X(GEF) \
    X(I2F) X(U2F) X(I2F1) X(U2F1) X(F2I) X(F2U) X(BOOL) X(BOOLF) \
    X(SX8) X(ZX8) X(SX16) X(ZX16) \
    X(ADDI) X(CHK) X(IDX) X(INCL) X(INC) X(INCF) \
    X(JMP) X(JZ) X(JNZ) X(LOOP) X(CALL) X(RET) X(RETV) X(NATIVE)
enum {
#define X(n) OP_##n,
    TGL_OPS(X)
#undef X
    OP_COUNT
};

/* Register code.  A register is a 32-bit word of the function's frame: local
 * variables first, temporaries after them.  One instruction is a u64:
 *   op 0-7 | x 8-15 | a 16-31 | b 32-47 | c 48-63      (imm32 = b and c)
 * and some take further words.  a is the destination, K a constant index. */
#define TGL_BIN(X) \
    X(ADD, u, a + b) X(SUB, u, a - b) X(MUL, u, a * b) X(AND, u, a & b) X(OR, u, a | b) X(XOR, u, a ^ b) \
    X(SHL, u, a << (b & 31)) X(SHR, u, a >> (b & 31)) X(SAR, i, a >> (b & 31)) \
    X(ADDF, f, a + b) X(SUBF, f, a - b) X(MULF, f, a * b) X(DIVF, f, tgl_divf(a, b))
#define TGL_DIV(X) \
    X(DIVI, i, b == -1 ? (i32)(0u - (u32)a) : a / b) X(MODI, i, b == -1 ? 0 : a % b) \
    X(DIVU, u, a / b) X(MODU, u, a % b)
/* An even entry and the next one are opposites. */
#define TGL_CMP(X) \
    X(EQ, u, a == b) X(NE, u, a != b) X(LT, i, a < b) X(GE, i, a >= b) X(LE, i, a <= b) X(GT, i, a > b) \
    X(LTU, u, a < b) X(GEU, u, a >= b) X(LEU, u, a <= b) X(GTU, u, a > b) \
    X(EQF, f, a == b) X(NEF, f, a != b) X(LTF, f, a < b) X(NLTF, f, !(a < b)) X(LEF, f, a <= b) X(NLEF, f, !(a <= b)) \
    X(GTF, f, a > b) X(NGTF, f, !(a > b)) X(GEF, f, a >= b) X(NGEF, f, !(a >= b))
#define TGL_UNARY(X) \
    X(NEG) X(NOT) X(LNOT) X(NEGF) X(I2F) X(U2F) X(F2I) X(F2U) X(BOOL) X(BOOLF) X(SX8) X(ZX8) X(SX16) X(ZX16)
#define TGL_REST(X) \
    X(MOV) X(MOVI) X(LEA) X(ADDI) X(RSUBFK) X(RDIVFK) \
    X(LD32) X(LDU8) X(LDI8) X(LDU16) X(LDI16)       /* a = [b + (i16)c], checked  */ \
    X(LN32) X(LNU8) X(LNI8) X(LNU16) X(LNI16)       /* the same, known to be valid */ \
    X(LG32) X(LGU8) X(LGI8) X(LGU16) X(LGI16)       /* a = [imm32], valid          */ \
    X(ST32) X(ST16) X(ST8) X(SN32) X(SN16) X(SN8) X(SG32) X(SG16) X(SG8) \
    X(CHK) X(IDX) X(ELEM) X(ELEMK) X(ELEMF) X(LDEK) X(LDEF) \
    X(COPY) X(ZERO) X(INC) X(INCF) X(JMP) X(LOOP) X(CALL) X(RET) X(RETK) X(RET0) X(NATIVE) X(NATIVEF)
enum {
#define X(n, t, e) R_##n, R_##n##K,
    TGL_BIN(X) TGL_DIV(X)
#undef X
#define X(n, t, e) R_C##n, R_C##n##K,
    TGL_CMP(X)
#undef X
#define X(n, t, e) R_J##n, R_J##n##K, R_J##n##P, R_J##n##KP,    /* P: counts as a loop */
    TGL_CMP(X)
#undef X
    R_JZ, R_JZ_, R_JZP, R_JZP_, R_JNZ, R_JNZ_, R_JNZP, R_JNZP_,
#define X(n) R_##n,
    TGL_UNARY(X) TGL_REST(X)
#undef X
    R_COUNT
};
_Static_assert(R_COUNT <= 256, "register opcodes");

static inline float tgl_divf(float a, float b)
{
    return b != 0 ? a / b : a == 0 || a != a ? __builtin_nanf("") :
           !__builtin_signbit(a) == !__builtin_signbit(b) ? __builtin_inff() : -__builtin_inff();
}

#define TGL_NULL       16u              /* invalid low addresses             */
#define TGL_STACK      (64u << 10)      /* bytes for local variables         */
#define TGL_DEPTH      256u             /* nested calls                      */
#define TGL_DATA_MAX   (4u << 20)
#define TGL_HEAP       (1u << 20)       /* bytes for malloc()                */

typedef union { i32 i; u32 u; float f; } __attribute__((may_alias)) tgl_cell_t;

typedef struct {
    u32 entry, end;                     /* code index                        */
    u32 frame, total;                   /* bytes: locals, with temporaries   */
    u16 params, cells;                  /* deepest operand stack             */
    u32 span, span_end;                 /* its objects in tgl_prog.spans     */
    bool value;                         /* returns one                       */
    int line;
} tgl_func_t;

typedef struct { u32 off, size; } tgl_span_t;   /* one local variable        */

struct tgl_prog {
    u32 *code;  u32 ncode;              /* stack code, gone after lowering   */
    u64 *ins;   u32 nins;
    tgl_cell_t *k; u32 nk;              /* constants                         */
    u16 *lines;
    u8  *data;  u32 ndata, ninit;       /* starts at address TGL_NULL; ninit bytes are in data */
    u32  heap, nheap;                   /* malloc()'s part of it, or 0       */
    tgl_func_t *funcs; u32 nfuncs;
    tgl_span_t *spans; u32 nspans;
    int  setup, draw;                   /* function index or -1              */
    bool draw_t;                        /* draw takes the time               */
    bool glut;                          /* main() and GLUT's callbacks       */
    struct { u32 at; u16 line, col; } raw[8]; u32 nraw;     /* R"()" literals: address, where the text begins */
};

#define TGL_CODE_BYTES(p) ((p)->nins * 8u + (p)->nk * 4u)

/* The two halves of tgl_compile(). */
tgl_prog_t *tgl_compile_stack(const char *src, size_t len, tgl_error_t *err);
bool tgl_lower(tgl_prog_t *p, tgl_error_t *err);

typedef struct tgl_vm tgl_vm_t;
struct tgl_vm {
    const tgl_prog_t *p;
    u8  *mem; u32 size;
    struct { u32 pc, fp, func, dst; } *calls;
    int  (*poll)(tgl_vm_t *vm);         /* non-zero: stop                    */
    void *user;
    u32  pc;
    bool trapped, placed;               /* placed: err.line is not that of the call */
    bool native;                        /* runs vm->jit                      */
    bool interpret;                     /* set before tgl_vm_init(): no machine code */
    tgl_error_t err;
    u32  *jit, *jit_at;                 /* machine code or NULL; word of each function */
    u32  jit_bytes;
    u8   *save, *save_end;              /* its return addresses              */
};

/* Machine code for vm->p; vm->jit stays NULL when there is no memory for it. */
void tgl_jit(tgl_vm_t *vm);
int  tgl_jit_call(tgl_vm_t *vm, int func, const tgl_cell_t *args, u32 nargs);

/* 0, or -CZ_ENOMEM.  Global variables start with their initial values. */
int  tgl_vm_init(tgl_vm_t *vm, const tgl_prog_t *p);
void tgl_vm_free(tgl_vm_t *vm);
/* Run one function to its end. 0, or -1 with vm->err. */
int  tgl_vm_call(tgl_vm_t *vm, int func, const tgl_cell_t *args, u32 nargs);
void tgl_trap(tgl_vm_t *vm, const char *fmt, ...) CZ_PRINTF(2, 3);
/* Checked access for native functions; NULL after a trap. */
void *tgl_mem(tgl_vm_t *vm, u32 addr, u32 bytes);

/* Native functions.  sig: return type, then parameters: v void, i int,
 * u unsigned, f float, p const float *, s string, w any pointer (written),
 * '.' printf arguments. */
typedef void (*tgl_native_fn)(tgl_vm_t *vm, const tgl_cell_t *a, tgl_cell_t *ret,
                              u32 nargs, u32 floats);
typedef struct {
    const char *name, *sig, *decl;
    tgl_native_fn fn;
    void *direct;                       /* the same as fn(vm, float...) or float fn(float...), at most 8 */
    u8   inlined;                       /* one instruction: TGL_I_*          */
} tgl_native_t;
enum { TGL_I_SQRT = 1, TGL_I_ABS, TGL_I_FLOOR, TGL_I_CEIL };
typedef struct { const char *name; i32 value; } tgl_const_t;
extern const tgl_native_t tgl_natives[];
extern const u32 tgl_native_count;
extern const tgl_const_t tgl_consts[];
extern const u32 tgl_const_count;
/* What to use instead of a well-known name that is missing here, or NULL. */
const char *tgl_hint(const char *name);
