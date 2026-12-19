/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_invalid.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

double __math_invalid(double x)
{
	return (x - x) / (x - x);
}
