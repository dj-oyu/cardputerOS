/* Host stand-ins for the CardputerOS kernel symbols that the Tailscale units
 * touch (tests/host/tailscale). Nothing here emulates hardware: the units
 * under test are pure logic and pure crypto, so the shim only supplies a log
 * sink, a clock, deterministic randomness and no-op critical sections. */
#include "cz/kernel.h"
#include "cz/crypto.h"
#include "cz/mem.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- logging --------------------------------------------------------------- */
static int g_quiet = 1;         /* suite output stays readable; -v to see logs */

void ml_log_level_set(int level);

void cz_log(int level, const char *tag, const char *fmt, ...)
{
    if (!g_quiet) {
        va_list ap;
        va_start(ap, fmt);
        printf("[%c/%s] ", "EWID"[level & 3], tag ? tag : "?");
        vprintf(fmt, ap);
        va_end(ap);
        putchar('\n');
    }
}

/* Set by the suite with argv "-v". */
void host_verbose(int on)
{
    g_quiet = !on;
}

/* ---- time ------------------------------------------------------------------ */
static u64 fake_ms = 0;

u64 cz_time_ms(void)
{
    return fake_ms += 1;        /* monotonic, advances one tick per call */
}

u64 cz_time_us(void)
{
    return cz_time_ms() * 1000ull;
}

/* ---- critical sections and mutexes (single-threaded tests) ---------------- */
cz_irqflags_t cz_irq_save(void) { return 0; }
void cz_irq_restore(cz_irqflags_t f) { (void)f; }

void cz_mutex_init(cz_mutex_t *m) { memset(m, 0, sizeof(*m)); m->depth = 0; }
bool cz_mutex_trylock(cz_mutex_t *m) { m->depth++; return true; }
void cz_mutex_lock(cz_mutex_t *m) { m->depth++; }
void cz_mutex_unlock(cz_mutex_t *m) { if (m->depth) m->depth--; }

/* ---- randomness ------------------------------------------------------------
 * Deterministic splitmix64 so a handshake fixture reproduces byte for byte;
 * host_random_reseed() lets a test vary the stream deliberately. */
static u64 rnd_state = 0x9E3779B97F4A7C15ULL;

void host_random_reseed(u64 seed)
{
    rnd_state = seed ? seed : 1;
}

void cz_random_bytes(void *buf, size_t len)
{
    u8 *p = buf;
    for (size_t i = 0; i < len; i++) {
        u64 x = rnd_state += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D042BB17352421ULL;
        p[i] = (u8)(x ^ (x >> 31));
    }
}

/* ---- heap (ts_map/ts_disco do not allocate, but link safety) -------------- */
void *cz_malloc(size_t n) { return malloc(n); }
void *cz_calloc(size_t n, size_t s) { return calloc(n, s); }
void cz_free(void *p) { free(p); }
int ml_log_level(void) { return 2; }
