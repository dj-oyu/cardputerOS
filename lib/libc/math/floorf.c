/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/floorf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float floorf(float x)
{
	__asm__ ("frintm %s0, %s1" : "=w"(x) : "w"(x));
	return x;
}
