/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/rintf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float rintf(float x)
{
	__asm__ ("frintx %s0, %s1" : "=w"(x) : "w"(x));
	return x;
}
