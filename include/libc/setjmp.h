/* setjmp/longjmp (lib/libc/arch/aarch64/setjmp.S).
 * Saves x19-x30, sp and d8-d15 (AAPCS64 callee-saved state).  There are no
 * signals, so sigsetjmp/siglongjmp are plain aliases. */
#ifndef _CZ_LIBC_SETJMP_H
#define _CZ_LIBC_SETJMP_H
#ifdef __cplusplus
extern "C" {
#endif
/* x19-x28 (10), x29 fp, x30 lr, sp, d8-d15 (8) = 21 slots, rounded to 22 for 16-byte size */
typedef unsigned long jmp_buf[22] __attribute__((aligned(16)));
typedef jmp_buf sigjmp_buf;
int  setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int val) __attribute__((noreturn));
int  _setjmp(jmp_buf env) __attribute__((returns_twice));
void _longjmp(jmp_buf env, int val) __attribute__((noreturn));
#define sigsetjmp(env, savesigs) setjmp(env)
#define siglongjmp(env, val)     longjmp(env, val)
#ifdef __cplusplus
}
#endif
#endif
