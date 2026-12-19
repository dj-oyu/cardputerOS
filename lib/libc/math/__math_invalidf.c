/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_invalidf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

float __math_invalidf(float x)
{
	return (x - x) / (x - x);
}
