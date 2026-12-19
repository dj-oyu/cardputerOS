/* Assembler helpers for the AArch64 string routines (ELF for the target,
 * Mach-O for the arm64 host unit tests).
 * Based on string/aarch64/asmdefs.h of Arm optimized-routines v24.01
 * (Copyright (c) 2019-2023, Arm Limited; MIT, see LICENSE in this directory). */
#ifndef CZ_ASMDEFS_H
#define CZ_ASMDEFS_H

#define BTI_C   hint 34

#define CZ_CAT2(a, b) a##b
#define CZ_CAT(a, b)  CZ_CAT2(a, b)

#ifdef __APPLE__
/* Mach-O: C symbols get a leading underscore, local labels start with 'L',
 * ';' starts a comment (the statement separator is "%%"), and an alias label
 * may not sit inside a .cfi_startproc region: no CFI for the host build. */
#define SYM(x) CZ_CAT(_, x)
#define L(l) L ## l
#define ENTRY_ALIGN(name, alignment) \
  .text %%                           \
  .globl SYM(name) %%                \
  .p2align alignment %%              \
  SYM(name): %%                      \
  BTI_C %%
#define ENTRY_ALIAS(name) \
  .globl SYM(name) %%     \
  SYM(name):
#define END(name)
#else
#define SYM(x) x
#define L(l) .L ## l
#define ENTRY_ALIGN(name, alignment) \
  .text;                             \
  .global name;                      \
  .type name,%function;              \
  .p2align alignment;                \
  name:                              \
  .cfi_startproc;                    \
  BTI_C;
#define ENTRY_ALIAS(name)  \
  .global name;            \
  .type name,%function;    \
  name:
#define END(name)        \
  .cfi_endproc;          \
  .size name, .-name;
#endif

#define ENTRY(name) ENTRY_ALIGN(name, 6)

#define PTR_ARG(n)
#define SIZE_ARG(n)

#endif
