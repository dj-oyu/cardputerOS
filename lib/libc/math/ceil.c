/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/ceil.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double ceil(double x)
{
	__asm__ ("frintp %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
