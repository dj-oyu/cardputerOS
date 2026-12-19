/* CardputerOS libm: from musl libc 1.2.5 src/math/lgammaf.c (MIT, see lib/libc/math/COPYRIGHT). */
#include <math.h>
#include "libm.h"

float lgammaf(float x)
{
	return __lgammaf_r(x, &signgam);
}
