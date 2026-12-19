/* Some vendored code includes <malloc.h>; everything lives in <stdlib.h>. */
#ifndef _CZ_LIBC_MALLOC_H
#define _CZ_LIBC_MALLOC_H
#include <stdlib.h>
#include <alloca.h>
void *memalign(size_t align, size_t n);
#endif
