/* <inttypes.h> for AArch64 LP64 (GCC aarch64-elf):
 *   int8 = signed char, int16 = short, int32 = int, int64 = long,
 *   int_fastN (N<=32) = int, int_fast64 = long, intmax/intptr = long. */
#ifndef _CZ_LIBC_INTTYPES_H
#define _CZ_LIBC_INTTYPES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#if __SIZEOF_LONG__ == 8
#define __CZ_PRI64 "l"
#else
#define __CZ_PRI64 "ll"
#endif
#define __CZ_PRIPTR "l"
#define __CZ_PRIMAX "l"
/* int_fast8/16 are int on aarch64-elf (newlib ABI) but signed char/short elsewhere */
#if defined(__INT_FAST8_WIDTH__) && __INT_FAST8_WIDTH__ == 8
#define __CZ_SCNF8 "hh"
#else
#define __CZ_SCNF8 ""
#endif
#if defined(__INT_FAST16_WIDTH__) && __INT_FAST16_WIDTH__ == 16
#define __CZ_SCNF16 "h"
#elif defined(__INT_FAST16_WIDTH__) && __INT_FAST16_WIDTH__ == 64
#define __CZ_SCNF16 "l"
#else
#define __CZ_SCNF16 ""
#endif
#if defined(__INT_FAST32_WIDTH__) && __INT_FAST32_WIDTH__ == 64
#define __CZ_SCNF32 "l"
#else
#define __CZ_SCNF32 ""
#endif

#define PRId8  "d"
#define PRId16 "d"
#define PRId32 "d"
#define PRId64 __CZ_PRI64 "d"
#define PRIdLEAST8  "d"
#define PRIdLEAST16 "d"
#define PRIdLEAST32 "d"
#define PRIdLEAST64 __CZ_PRI64 "d"
#define PRIdFAST8  "d"
#define PRIdFAST16 __CZ_SCNF16 "d"
#define PRIdFAST32 __CZ_SCNF32 "d"
#define PRIdFAST64 __CZ_PRI64 "d"
#define PRIdMAX __CZ_PRIMAX "d"
#define PRIdPTR __CZ_PRIPTR "d"

#define PRIi8  "i"
#define PRIi16 "i"
#define PRIi32 "i"
#define PRIi64 __CZ_PRI64 "i"
#define PRIiLEAST8  "i"
#define PRIiLEAST16 "i"
#define PRIiLEAST32 "i"
#define PRIiLEAST64 __CZ_PRI64 "i"
#define PRIiFAST8  "i"
#define PRIiFAST16 __CZ_SCNF16 "i"
#define PRIiFAST32 __CZ_SCNF32 "i"
#define PRIiFAST64 __CZ_PRI64 "i"
#define PRIiMAX __CZ_PRIMAX "i"
#define PRIiPTR __CZ_PRIPTR "i"

#define PRIo8  "o"
#define PRIo16 "o"
#define PRIo32 "o"
#define PRIo64 __CZ_PRI64 "o"
#define PRIoLEAST8  "o"
#define PRIoLEAST16 "o"
#define PRIoLEAST32 "o"
#define PRIoLEAST64 __CZ_PRI64 "o"
#define PRIoFAST8  "o"
#define PRIoFAST16 __CZ_SCNF16 "o"
#define PRIoFAST32 __CZ_SCNF32 "o"
#define PRIoFAST64 __CZ_PRI64 "o"
#define PRIoMAX __CZ_PRIMAX "o"
#define PRIoPTR __CZ_PRIPTR "o"

#define PRIu8  "u"
#define PRIu16 "u"
#define PRIu32 "u"
#define PRIu64 __CZ_PRI64 "u"
#define PRIuLEAST8  "u"
#define PRIuLEAST16 "u"
#define PRIuLEAST32 "u"
#define PRIuLEAST64 __CZ_PRI64 "u"
#define PRIuFAST8  "u"
#define PRIuFAST16 __CZ_SCNF16 "u"
#define PRIuFAST32 __CZ_SCNF32 "u"
#define PRIuFAST64 __CZ_PRI64 "u"
#define PRIuMAX __CZ_PRIMAX "u"
#define PRIuPTR __CZ_PRIPTR "u"

#define PRIx8  "x"
#define PRIx16 "x"
#define PRIx32 "x"
#define PRIx64 __CZ_PRI64 "x"
#define PRIxLEAST8  "x"
#define PRIxLEAST16 "x"
#define PRIxLEAST32 "x"
#define PRIxLEAST64 __CZ_PRI64 "x"
#define PRIxFAST8  "x"
#define PRIxFAST16 __CZ_SCNF16 "x"
#define PRIxFAST32 __CZ_SCNF32 "x"
#define PRIxFAST64 __CZ_PRI64 "x"
#define PRIxMAX __CZ_PRIMAX "x"
#define PRIxPTR __CZ_PRIPTR "x"

#define PRIX8  "X"
#define PRIX16 "X"
#define PRIX32 "X"
#define PRIX64 __CZ_PRI64 "X"
#define PRIXLEAST8  "X"
#define PRIXLEAST16 "X"
#define PRIXLEAST32 "X"
#define PRIXLEAST64 __CZ_PRI64 "X"
#define PRIXFAST8  "X"
#define PRIXFAST16 __CZ_SCNF16 "X"
#define PRIXFAST32 __CZ_SCNF32 "X"
#define PRIXFAST64 __CZ_PRI64 "X"
#define PRIXMAX __CZ_PRIMAX "X"
#define PRIXPTR __CZ_PRIPTR "X"

/* scanf: the length modifier must match the exact type */
#define SCNd8  "hhd"
#define SCNd16 "hd"
#define SCNd32 "d"
#define SCNd64 __CZ_PRI64 "d"
#define SCNdLEAST8  "hhd"
#define SCNdLEAST16 "hd"
#define SCNdLEAST32 "d"
#define SCNdLEAST64 __CZ_PRI64 "d"
#define SCNdFAST8  __CZ_SCNF8 "d"
#define SCNdFAST16 __CZ_SCNF16 "d"
#define SCNdFAST32 __CZ_SCNF32 "d"
#define SCNdFAST64 __CZ_PRI64 "d"
#define SCNdMAX __CZ_PRIMAX "d"
#define SCNdPTR __CZ_PRIPTR "d"

#define SCNi8  "hhi"
#define SCNi16 "hi"
#define SCNi32 "i"
#define SCNi64 __CZ_PRI64 "i"
#define SCNiLEAST8  "hhi"
#define SCNiLEAST16 "hi"
#define SCNiLEAST32 "i"
#define SCNiLEAST64 __CZ_PRI64 "i"
#define SCNiFAST8  __CZ_SCNF8 "i"
#define SCNiFAST16 __CZ_SCNF16 "i"
#define SCNiFAST32 __CZ_SCNF32 "i"
#define SCNiFAST64 __CZ_PRI64 "i"
#define SCNiMAX __CZ_PRIMAX "i"
#define SCNiPTR __CZ_PRIPTR "i"

#define SCNo8  "hho"
#define SCNo16 "ho"
#define SCNo32 "o"
#define SCNo64 __CZ_PRI64 "o"
#define SCNoLEAST8  "hho"
#define SCNoLEAST16 "ho"
#define SCNoLEAST32 "o"
#define SCNoLEAST64 __CZ_PRI64 "o"
#define SCNoFAST8  __CZ_SCNF8 "o"
#define SCNoFAST16 __CZ_SCNF16 "o"
#define SCNoFAST32 __CZ_SCNF32 "o"
#define SCNoFAST64 __CZ_PRI64 "o"
#define SCNoMAX __CZ_PRIMAX "o"
#define SCNoPTR __CZ_PRIPTR "o"

#define SCNu8  "hhu"
#define SCNu16 "hu"
#define SCNu32 "u"
#define SCNu64 __CZ_PRI64 "u"
#define SCNuLEAST8  "hhu"
#define SCNuLEAST16 "hu"
#define SCNuLEAST32 "u"
#define SCNuLEAST64 __CZ_PRI64 "u"
#define SCNuFAST8  __CZ_SCNF8 "u"
#define SCNuFAST16 __CZ_SCNF16 "u"
#define SCNuFAST32 __CZ_SCNF32 "u"
#define SCNuFAST64 __CZ_PRI64 "u"
#define SCNuMAX __CZ_PRIMAX "u"
#define SCNuPTR __CZ_PRIPTR "u"

#define SCNx8  "hhx"
#define SCNx16 "hx"
#define SCNx32 "x"
#define SCNx64 __CZ_PRI64 "x"
#define SCNxLEAST8  "hhx"
#define SCNxLEAST16 "hx"
#define SCNxLEAST32 "x"
#define SCNxLEAST64 __CZ_PRI64 "x"
#define SCNxFAST8  __CZ_SCNF8 "x"
#define SCNxFAST16 __CZ_SCNF16 "x"
#define SCNxFAST32 __CZ_SCNF32 "x"
#define SCNxFAST64 __CZ_PRI64 "x"
#define SCNxMAX __CZ_PRIMAX "x"
#define SCNxPTR __CZ_PRIPTR "x"

typedef struct { intmax_t quot, rem; } imaxdiv_t;
intmax_t  imaxabs(intmax_t x);
imaxdiv_t imaxdiv(intmax_t a, intmax_t b);
intmax_t  strtoimax(const char *s, char **end, int base);
uintmax_t strtoumax(const char *s, char **end, int base);
#ifdef __cplusplus
}
#endif
#endif
