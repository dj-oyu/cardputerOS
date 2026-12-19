/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fabsf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float fabsf(float x)
{
	__asm__ ("fabs %s0, %s1" : "=w"(x) : "w"(x));
	return x;
}
