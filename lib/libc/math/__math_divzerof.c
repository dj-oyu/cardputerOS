/* CardputerOS libm: from musl libc 1.2.5 src/math/__math_divzerof.c (MIT, see lib/libc/math/COPYRIGHT). */
#include "libm.h"

float __math_divzerof(uint32_t sign)
{
	return fp_barrierf(sign ? -1.0f : 1.0f) / 0.0f;
}
