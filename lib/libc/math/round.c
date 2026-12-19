/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/round.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double round(double x)
{
	__asm__ ("frinta %d0, %d1" : "=w"(x) : "w"(x));
	return x;
}
