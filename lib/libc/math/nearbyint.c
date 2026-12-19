/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/nearbyint.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double nearbyint(double x)
{
	__asm__ ("frinti %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
