/* lwIP architecture glue for CardputerOS (AArch64, little endian, gcc,
 * freestanding with our own minimal libc).                                */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>   /* ssize_t (long, same as cz/types.h) */

#define BYTE_ORDER LITTLE_ENDIAN

/* we have <inttypes.h>, <limits.h>, <ctype.h> in include/libc */
#define LWIP_NO_UNISTD_H 1

#define PACK_STRUCT_BEGIN
#define PACK_STRUCT_END
#define PACK_STRUCT_STRUCT __attribute__((packed))
#define PACK_STRUCT_FIELD(x) x

/* fast byte swapping */
#define lwip_htons(x) ((u16_t)__builtin_bswap16((u16_t)(x)))
#define lwip_htonl(x) ((u32_t)__builtin_bswap32((u32_t)(x)))

/* implemented in net/core/net_core.c */
void cz_net_diag(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void cz_net_assert(const char *msg, const char *file, int line) __attribute__((noreturn));
uint32_t cz_net_rand(void);

#define LWIP_PLATFORM_DIAG(x)   do { cz_net_diag x; } while (0)
#define LWIP_PLATFORM_ASSERT(x) cz_net_assert((x), __FILE__, __LINE__)
#define LWIP_RAND()             cz_net_rand()
