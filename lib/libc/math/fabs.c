/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fabs.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double fabs(double x)
{
	__asm__ ("fabs %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
