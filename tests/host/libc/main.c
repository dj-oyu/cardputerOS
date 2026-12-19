/* Host test runner for lib/libc.  argv[1] = scratch directory for file tests. */
#include <stdio.h>
#include <string.h>
#include "czl.h"

int main(int argc, char **argv)
{
    const char *tmp = argc > 1 ? argv[1] : "/tmp";
    const char *only = argc > 2 ? argv[2] : NULL;
    int fails = 0;
#define RUN(name, call) do { if (!only || strcmp(only, name) == 0) { int f = (call); fails += f; } } while (0)
    RUN("string", test_string());
    RUN("printf", test_printf());
    RUN("scanf", test_scanf());
    RUN("time", test_time());
    RUN("stdio", test_stdio(tmp));
    RUN("misc", test_misc());
    RUN("math", test_math(argc, argv));
    printf("\nlibc host tests: %s (%d failures)\n", fails ? "FAILED" : "PASSED", fails);
    return fails ? 1 : 0;
}
