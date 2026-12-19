/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_uflow.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

double __math_uflow(uint32_t sign)
{
	return __math_xflow(sign, 0x1p-767);
}
