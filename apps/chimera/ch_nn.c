/* apps/chimera/ch_nn.c: the reading model (chibi-yomi), compiled into the app from the kernel's source in lib/nn.
 *
 * An app runs on one core and cannot lend the others, and it has to work with kernels that have no such engine: so the
 * app carries the code (40 KB) instead of calling the kernel for it. */
#include "../../lib/nn/nn.c"
#undef INLINE
#undef HASH
#include "../../lib/nn/yomi.c"
