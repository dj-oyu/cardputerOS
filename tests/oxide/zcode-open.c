/* Diagnostic adapter for bridge.c. Only load the editor's test artifact. */
#include <string.h>
extern void *czc_open(const char *, int);
int oxide_build_memory(const char *path, int mode, void **app)
{
    if (strcmp(path, "/sd/XHono.ts") || mode != 15) return -1;
    *app = czc_open(path, mode);
    return *app ? 0 : -1;
}
