/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fminf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float fminf(float x, float y)
{
	__asm__ ("fminnm %s0, %s1, %s2" : "=w"(x) : "w"(x), "w"(y));
	return x;
}
