/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/lround.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

long lround(double x)
{
	long n;
	__asm__ ("fcvtas %x0, %d1" : "=r"(n) : "w"(x));
	return n;
}
