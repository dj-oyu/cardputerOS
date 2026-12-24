/* Stacks of the worker cores 1-3 in the first 128 KiB of the boot stacks
 * (assembler and C).  Core n has [(n - 1), n) * SMP_STACK_STRIDE from
 * __stack_bottom: the thread stack, then SMP_EXC_STACK bytes for exceptions. */
#pragma once
#define SMP_STACK_STRIDE 0xA000     /* 3 x 40 KiB <= CZ_BOOT_STACK_OFF */
#define SMP_EXC_STACK    0x2000
