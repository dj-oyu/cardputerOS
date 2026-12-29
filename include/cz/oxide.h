/* Optional libcz JavaScript evaluator for ELF apps (--oxide-el0). */
#pragma once
#include <cz/types.h>

/* Call on the app's main thread (256 KiB stack). The source may contain up
 * to 64 KiB. On success returns 0 and writes an int32 result. The process
 * keeps globals until reset or a compile, runtime, result type or timeout
 * failure. The 500 ms execution budget excludes parsing. Errors include
 * -CZ_EINVAL for exceptions or a non-int32 result, -CZ_ENOMEM, -CZ_EBUSY for
 * reentry in one process, and -CZ_ETIMEDOUT for an execution timeout. */
int cz_oxide_eval(const char *src, size_t length, int *out);

/* Release this app's interpreter and globals. Returns 0 or -CZ_EBUSY. */
int cz_oxide_eval_reset(void);
