/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_xflowf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

float __math_xflowf(uint32_t sign, float y)
{
	return eval_as_float(fp_barrierf(sign ? -y : y) * y);
}
