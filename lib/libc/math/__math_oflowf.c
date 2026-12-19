/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_oflowf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

float __math_oflowf(uint32_t sign)
{
	return __math_xflowf(sign, 0x1p97f);
}
