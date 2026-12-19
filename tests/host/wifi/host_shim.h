/* Force-included (-include) into every wifi source compiled for the host
 * unit tests: pulls in the kernel headers, then neutralises the linker
 * section registration macros and the ARM barriers. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <cz/types.h>
#include <cz/kernel.h>
#include <cz/mmio.h>
#include <cz/tty.h>

#undef CZ_INIT
#define CZ_INIT(fn, level) \
    __attribute__((unused)) static int (*const __host_init_##fn)(void) = fn
#undef CZ_SHELL_CMD
#define CZ_SHELL_CMD(cmdname, helptext, func) \
    __attribute__((unused)) static const cz_shell_cmd_t __host_cmd_##func = { #cmdname, helptext, func }

#undef CZ_DMB
#undef CZ_DSB
#define CZ_DMB() __sync_synchronize()
#define CZ_DSB() __sync_synchronize()

/* test helpers (test_util.c) */
extern int t_failures, t_checks;
#define CHECK(cond) do { t_checks++; if (!(cond)) { t_failures++; \
    fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); t_checks++; \
    if (_a != _b) { t_failures++; fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld != %lld)\n", \
    __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)
#define CHECK_STR(a, b) do { const char *_a = (a), *_b = (b); t_checks++; \
    if (strcmp(_a, _b)) { t_failures++; fprintf(stderr, "  FAIL %s:%d: %s == \"%s\" (got \"%s\")\n", \
    __FILE__, __LINE__, #a, _b, _a); } } while (0)
