/* Settings > About: shared rows from appkit (apps/about/ak_about.c). */
#include "settings.h"
#include <string.h>
#include <stdio.h>

static ak_page_t page = {
    .title = "About",
    .hint = "Esc: back",
    .tick_ms = 1000,
    .build = ak_about_build,
};

int st_about_run(void)
{
    return ak_page_run(&page);
}

void st_about_summary(char *out, size_t n)
{
    const char *v = cz_version_string;
    const char *sp = strchr(v, ' ');
    const char *start = sp ? sp + 1 : v;
    const char *e = strchr(start, ' ');
    snprintf(out, n, "v%.*s", e ? (int)(e - start) : (int)strlen(start), start);
}
