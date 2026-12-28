/* The one thing of a Content-Security-Policy that the Web app obeys: no code from text without 'unsafe-eval'.  docs/modules/web.md. */
#ifdef CZ_WEB
#include <string.h>
#include <strings.h>
#include "csp.h"

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

/* The next word of a directive; its length, 0 at the end. */
static size_t word(const char **p, const char *end)
{
    while (*p < end && space(**p))
        ++*p;
    size_t n = 0;
    while (*p + n < end && !space((*p)[n]))
        n++;
    return n;
}

static bool same(const char *p, size_t n, const char *name) { return n == strlen(name) && !strncasecmp(p, name, n); }

/* One policy: its first script-src decides, else its first default-src. */
static bool allows(const char *p, const char *end)
{
    bool script = false, other = false, may = true;
    while (p < end) {
        const char *stop = memchr(p, ';', (size_t)(end - p));
        if (!stop)
            stop = end;
        size_t n = word(&p, stop);
        bool mine = same(p, n, "script-src"), rest = same(p, n, "default-src");
        if ((mine && !script) || (rest && !script && !other)) {
            script |= mine;
            other |= rest;
            may = false;
            for (p += n; (n = word(&p, stop)) != 0; p += n)
                may |= same(p, n, "'unsafe-eval'");
        }
        p = stop + 1;
    }
    return may;
}

bool web_csp_eval(const char *value, size_t n)
{
    const char *p = value, *end = value + n;
    while (p < end) {                    /* several policies: each has to allow it */
        const char *stop = memchr(p, ',', (size_t)(end - p));
        if (!stop)
            stop = end;
        if (!allows(p, stop))
            return false;
        p = stop + 1;
    }
    return true;
}
#endif
