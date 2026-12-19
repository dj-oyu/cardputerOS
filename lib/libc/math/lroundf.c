/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/lroundf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

long lroundf(float x)
{
	long n;
	__asm__ ("fcvtas %x0, %s1" : "=r"(n) : "w"(x));
	return n;
}
