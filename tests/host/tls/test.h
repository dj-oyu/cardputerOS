#pragma once
#include <stdio.h>
static int t_checks, t_fails;
#define CHECK(c) do { t_checks++; if (!(c)) { t_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static inline int test_done(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, t_checks, t_fails);
    return t_fails != 0;
}
