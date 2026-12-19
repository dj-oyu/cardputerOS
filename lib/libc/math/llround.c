/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/llround.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

long long llround(double x)
{
	long long n;
	__asm__ ("fcvtas %x0, %d1" : "=r"(n) : "w"(x));
	return n;
}
