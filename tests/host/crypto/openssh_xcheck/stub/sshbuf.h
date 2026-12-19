#include <stdint.h>
#define POKE_U64(p, v) do { const uint64_t __v = (v); unsigned char *__p = (unsigned char *)(p); \
  for (int __i = 0; __i < 8; __i++) __p[__i] = (unsigned char)(__v >> (56 - 8 * __i)); } while (0)
#define PEEK_U32(p) (((uint32_t)((const unsigned char *)(p))[0] << 24) | ((uint32_t)((const unsigned char *)(p))[1] << 16) | \
  ((uint32_t)((const unsigned char *)(p))[2] << 8) | (uint32_t)((const unsigned char *)(p))[3])
static inline void explicit_bzero(void *p, size_t n) { memset(p, 0, n); }
static inline void freezero(void *p, size_t n) { if (p) { memset(p, 0, n); free(p); } }
#ifndef __APPLE__   /* macOS libc already declares timingsafe_bcmp() in <string.h> */
static inline int timingsafe_bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n) != 0; }
#endif
