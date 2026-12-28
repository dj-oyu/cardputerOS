/* imports.c: portable.  Tests: tests/host/web/imports_test.c. */
#pragma once
#include <cz/types.h>
/* The static imports of a module as lines, "0" or "1" (JSON) and the specifier.  How many bytes; good enough to load
 * files early, not to run anything. */
size_t web_imports(const char *src, size_t n, char *out, size_t cap);
