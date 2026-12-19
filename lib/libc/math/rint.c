/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/rint.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double rint(double x)
{
	__asm__ ("frintx %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
