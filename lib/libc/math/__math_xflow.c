/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_xflow.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

double __math_xflow(uint32_t sign, double y)
{
	return eval_as_double(fp_barrier(sign ? -y : y) * y);
}
