/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/nearbyintf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float nearbyintf(float x)
{
	__asm__ ("frinti %s0, %s1" : "=w"(x) : "w"(x));
	return x;
}
