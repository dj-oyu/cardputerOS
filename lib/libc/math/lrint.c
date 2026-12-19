/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/lrint.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

long lrint(double x)
{
	long n;
	__asm__ (
		"frintx %d1, %d1\n"
		"fcvtzs %x0, %d1\n" : "=r"(n), "+w"(x));
	return n;
}
