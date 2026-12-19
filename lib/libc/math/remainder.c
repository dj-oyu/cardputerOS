/* CardputerOS libm: from musl libc 1.2.5 src/math/remainder.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double remainder(double x, double y)
{
	int q;
	return remquo(x, y, &q);
}

