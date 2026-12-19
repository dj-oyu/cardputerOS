/* alloca(): stack allocation (thread stacks are 32 KiB by default — keep it small). */
#ifndef _CZ_LIBC_ALLOCA_H
#define _CZ_LIBC_ALLOCA_H
#include <stddef.h>
#ifndef alloca
#define alloca(size) __builtin_alloca(size)
#endif
#endif
