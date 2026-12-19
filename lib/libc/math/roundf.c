/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/roundf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float roundf(float x)
{
	__asm__ ("frinta %s0, %s1" : "=w"(x) : "w"(x));
	return x;
}
