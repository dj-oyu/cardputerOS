/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/llroundf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

long long llroundf(float x)
{
	long long n;
	__asm__ ("fcvtas %x0, %s1" : "=r"(n) : "w"(x));
	return n;
}
