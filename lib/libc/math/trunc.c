/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/trunc.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double trunc(double x)
{
	__asm__ ("frintz %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
