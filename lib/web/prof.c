/* Where the time of a page's scripts goes, for tests and for whoever makes them faster: with the setting web.profile=1
 * the log has "speed" lines when a page calls console.timeStamp(NAME), when it has been loaded and when it goes.
 * They count from the line before.  Off, each hook is one look at a pointer. */
#ifdef CZ_WEB
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/services.h>
#include <stdio.h>
#include <string.h>
#include "web.h"

#define OPS 256
static const char *const names[] = {
    "INFO", "NEAR", "GET", "SET", "UNSET", "NAMES", "TEXT", "PUT_TEXT", "NEW", "INSERT", "REMOVE", "QUERY", "MATCHES", "CLOSEST", "HTML", "PARSE",
    "CLONE", "BY_ID", "RECT", "STYLE", "MARK", "AT", "INSIDE", "RESOLVE",
};
static const char *const phases[WEB_PROF_END - WEB_PROF_FIRST] = {
    "engine", "built-ins", "page.js", "compile", "run", "module compile", "module run", "jobs", "turns",
};
typedef struct { u32 n; u64 us; } sum_t;
static struct prof {
    sum_t op[OPS], phase[WEB_PROF_END - WEB_PROF_FIRST];
    u32 switches, gc_n, gc_last_n;
    u64 since, away, gc_us, gc_last_us;     /* away: what others had of it */
} *P;

/* A clock that stands while other threads have the CPU. */
static u64 now(void) { return cz_time_us() - P->away; }

void web_prof_start(void)
{
    web_prof_stop();
    if (cz_setting_get_int("web.profile", 0) && (P = cz_calloc(1, sizeof *P)))
        P->since = now();
}

void web_prof_stop(void)
{
    cz_free(P);
    P = NULL;
}

u64 web_prof_begin(void) { return P ? now() : 0; }

void web_prof_pause(u64 us)
{
    if (P)
        P->away += us;
}

void web_prof_end(int what, u64 t0)
{
    if (!P || !t0)
        return;
    sum_t *s = what >= WEB_PROF_FIRST && what < WEB_PROF_END ? &P->phase[what - WEB_PROF_FIRST] : what >= 0 && what < OPS ? &P->op[what] : NULL;
    if (s) {
        s->n++;
        s->us += now() - t0;
    }
}

void web_prof_switch(void)
{
    if (P)
        P->switches++;
}

/* What the engine has counted since the page began. */
void web_prof_gc(u32 n, u64 us)
{
    if (P) {
        P->gc_n = n;
        P->gc_us = us;
    }
}

void web_prof_say(const char *name, size_t n)
{
    if (!P)
        return;
    char line[300];
    int at = 0, l = (int)CZ_MIN(n, 40);
    u32 calls = 0;
    u64 us = 0;
    for (int i = 0; i < OPS; i++)
        calls += P->op[i].n, us += P->op[i].us;
    for (int i = 0; i < WEB_PROF_END - WEB_PROF_FIRST; i++)
        if (P->phase[i].n && at < (int)sizeof line - 60)
            at += snprintf(line + at, sizeof line - at, ", %s %u in %u us", phases[i], (unsigned)P->phase[i].n, (unsigned)P->phase[i].us);
    line[at] = 0;
    CZ_LOGI("web", "speed %.*s: %u ms, %u calls in %u us, %u switches, gc %u in %u us%s", l, name, (unsigned)((now() - P->since) / 1000), (unsigned)calls,
            (unsigned)us, (unsigned)P->switches, (unsigned)(P->gc_n - P->gc_last_n), (unsigned)(P->gc_us - P->gc_last_us), line);
    /* The largest, by time */
    for (at = 0; at < (int)sizeof line - 40;) {
        int top = 0;
        for (int i = 1; i < OPS; i++)
            if (P->op[i].us > P->op[top].us || (P->op[i].us == P->op[top].us && P->op[i].n > P->op[top].n))
                top = i;
        if (!P->op[top].n)
            break;
        char number[8];
        snprintf(number, sizeof number, "%d", top);
        at += snprintf(line + at, sizeof line - at, " %s %u/%u", top < (int)CZ_ARRAY_SIZE(names) ? names[top] : number, (unsigned)P->op[top].n,
                       (unsigned)P->op[top].us);
        P->op[top] = (sum_t){ 0, 0 };
    }
    if (at)
        CZ_LOGI("web", "speed %.*s, calls/us:%s", l, name, line);
    struct prof next = { .away = P->away, .gc_n = P->gc_n, .gc_last_n = P->gc_n, .gc_us = P->gc_us, .gc_last_us = P->gc_us };
    *P = next;
    P->since = now();
}
#endif
