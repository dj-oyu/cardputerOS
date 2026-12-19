/* CardputerOS libm: from musl libc 1.2.5 src/math/aarch64/fma.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double fma(double x, double y, double z)
{
	__asm__ ("fmadd %d0, %d1, %d2, %d3" : "=w"(x) : "w"(x), "w"(y), "w"(z));
	return x;
}
