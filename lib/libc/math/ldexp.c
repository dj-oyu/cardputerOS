/* CardputerOS libm: from musl libc 1.2.5 src/math/ldexp.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>

double ldexp(double x, int n)
{
	return scalbn(x, n);
}
