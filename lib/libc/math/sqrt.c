/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/sqrt.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double sqrt(double x)
{
	__asm__ ("fsqrt %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
