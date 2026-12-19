/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fmax.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double fmax(double x, double y)
{
	__asm__ ("fmaxnm %d0, %d1, %d2" : "=w"(x) : "w"(x), "w"(y));
	return x;
}
