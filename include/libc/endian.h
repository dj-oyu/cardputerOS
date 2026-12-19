/* Byte order helpers (glibc/BSD compatible names).  AArch64 is little endian. */
#ifndef _CZ_LIBC_ENDIAN_H
#define _CZ_LIBC_ENDIAN_H
#include <stdint.h>

#define __LITTLE_ENDIAN 1234
#define __BIG_ENDIAN    4321
#define __PDP_ENDIAN    3412
#define __BYTE_ORDER    __LITTLE_ENDIAN
#define __FLOAT_WORD_ORDER __BYTE_ORDER
/* lwIP's arch.h defines these too (same values): only define if missing */
#ifndef LITTLE_ENDIAN
#define LITTLE_ENDIAN   1234
#endif
#ifndef BIG_ENDIAN
#define BIG_ENDIAN      4321
#endif
#ifndef PDP_ENDIAN
#define PDP_ENDIAN      3412
#endif
#ifndef BYTE_ORDER
#define BYTE_ORDER      LITTLE_ENDIAN
#endif

static inline uint16_t __cz_bswap16(uint16_t x) { return __builtin_bswap16(x); }
static inline uint32_t __cz_bswap32(uint32_t x) { return __builtin_bswap32(x); }
static inline uint64_t __cz_bswap64(uint64_t x) { return __builtin_bswap64(x); }

#define htobe16(x) __cz_bswap16(x)
#define be16toh(x) __cz_bswap16(x)
#define htole16(x) (uint16_t)(x)
#define le16toh(x) (uint16_t)(x)
#define htobe32(x) __cz_bswap32(x)
#define be32toh(x) __cz_bswap32(x)
#define htole32(x) (uint32_t)(x)
#define le32toh(x) (uint32_t)(x)
#define htobe64(x) __cz_bswap64(x)
#define be64toh(x) __cz_bswap64(x)
#define htole64(x) (uint64_t)(x)
#define le64toh(x) (uint64_t)(x)
/* BSD spellings */
#define betoh16(x) be16toh(x)
#define letoh16(x) le16toh(x)
#define betoh32(x) be32toh(x)
#define letoh32(x) le32toh(x)
#define betoh64(x) be64toh(x)
#define letoh64(x) le64toh(x)

/* Network byte order.  lwIP may provide its own htons()/htonl() macros
 * (lwip/def.h); only define ours when nobody else did. */
#ifndef htons
static inline uint16_t htons(uint16_t x) { return __builtin_bswap16(x); }
#endif
#ifndef ntohs
static inline uint16_t ntohs(uint16_t x) { return __builtin_bswap16(x); }
#endif
#ifndef htonl
static inline uint32_t htonl(uint32_t x) { return __builtin_bswap32(x); }
#endif
#ifndef ntohl
static inline uint32_t ntohl(uint32_t x) { return __builtin_bswap32(x); }
#endif

#endif
