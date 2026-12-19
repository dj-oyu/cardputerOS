/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_divzero.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

double __math_divzero(uint32_t sign)
{
	return fp_barrier(sign ? -1.0 : 1.0) / 0.0;
}
