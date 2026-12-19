/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fmin.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double fmin(double x, double y)
{
	__asm__ ("fminnm %d0, %d1, %d2" : "=w"(x) : "w"(x), "w"(y));
	return x;
}
