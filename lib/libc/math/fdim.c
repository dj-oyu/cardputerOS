/* CardputerOS libm: from musl libc 1.2.5 src/math/fdim.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double fdim(double x, double y)
{
	if (isnan(x))
		return x;
	if (isnan(y))
		return y;
	return x > y ? x - y : 0;
}
