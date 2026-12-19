/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fmaxf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float fmaxf(float x, float y)
{
	__asm__ ("fmaxnm %s0, %s1, %s2" : "=w"(x) : "w"(x), "w"(y));
	return x;
}
