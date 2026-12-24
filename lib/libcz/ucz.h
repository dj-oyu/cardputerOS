/* libcz internals: system calls (services/elf/usys.h) and threads of an ELF
 * app.  Everything here runs at EL0, in the app's address space. */
#pragma once
#include <cz/types.h>
#include <cz/gfx.h>

struct cz_thread {
    int         tid;
    int         magic;
    bool        done;
    cz_waitq_t  joiners;
    void      (*fn)(void *arg);
    void       *arg;
    void       *local[2];
    int         snd;                   /* cz_audio_open()'s stream */
    int         snd_ch;
    char        name[24];
};

static inline i64 cz__svc(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5)
{
    register u64 x0 __asm__("x0") = a0;
    register u64 x1 __asm__("x1") = a1;
    register u64 x2 __asm__("x2") = a2;
    register u64 x3 __asm__("x3") = a3;
    register u64 x4 __asm__("x4") = a4;
    register u64 x5 __asm__("x5") = a5;
    register u64 x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory", "cc");
    return (i64)x0;
}
#define US_(n, a, b, c, d, e, f, ...) \
    cz__svc(USYS_##n, (u64)(a), (u64)(b), (u64)(c), (u64)(d), (u64)(e), (u64)(f))
/* US(name, arguments...) */
#define US(...) US_(__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0)

void *cz__u_grow(size_t n);            /* n more bytes of heap after the last ones, or NULL */
void  cz__u_present(cz_gfx_ctx_t *c);
void  cz__u_gfx_init(void);
void  cz__u_window_changed(void);      /* theme, scale, area */
