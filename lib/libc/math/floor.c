/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/floor.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double floor(double x)
{
	__asm__ ("frintm %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
