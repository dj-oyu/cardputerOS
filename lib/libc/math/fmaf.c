/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fmaf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

float fmaf(float x, float y, float z)
{
	__asm__ ("fmadd %s0, %s1, %s2, %s3" : "=w"(x) : "w"(x), "w"(y), "w"(z));
	return x;
}
