/* CardputerOS libm: from musl libc 1.2.5 src/math/logbf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float logbf(float x)
{
	if (!isfinite(x))
		return x * x;
	if (x == 0)
		return -1/(x*x);
	return ilogbf(x);
}
