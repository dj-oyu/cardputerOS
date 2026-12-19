/* CardputerOS libm: from musl libc 1.2.5 src/math/remainderf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float remainderf(float x, float y)
{
	int q;
	return remquof(x, y, &q);
}

