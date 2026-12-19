#pragma once
#ifdef NDEBUG
#define assert(x) ((void)0)
#else
void cz_panic(const char *fmt, ...) __attribute__((noreturn));
#define assert(x) ((x) ? (void)0 : cz_panic("assert(%s) failed at %s:%d", #x, __FILE__, __LINE__))
#endif
#ifndef static_assert
#define static_assert _Static_assert
#endif
