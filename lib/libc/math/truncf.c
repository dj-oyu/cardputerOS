/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/truncf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float truncf(float x)
{
	__asm__ ("frintz %s0, %s1" : "=w"(x) : "w"(x));
	return x;
}
