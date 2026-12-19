/* CardputerOS libm: from musl libc 1.2.5 src/math/lgamma.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>
#include "libm.h"

double lgamma(double x)
{
	return __lgamma_r(x, &signgam);
}
