/* CardputerOS libm: from musl libc 1.2.5 src/math/scalbln.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <limits.h>
#include <math.h>

double scalbln(double x, long n)
{
	if (n > INT_MAX)
		n = INT_MAX;
	else if (n < INT_MIN)
		n = INT_MIN;
	return scalbn(x, n);
}
