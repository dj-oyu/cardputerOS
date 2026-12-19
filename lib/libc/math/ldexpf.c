/* CardputerOS libm: from musl libc 1.2.5 src/math/ldexpf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float ldexpf(float x, int n)
{
	return scalbnf(x, n);
}
