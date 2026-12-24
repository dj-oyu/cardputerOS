/* TinyGL sketches in the editor: the calls of sketch.rs into cz/tgl.h. */
#ifdef CZ_ZCODE
#include <cz/mem.h>
#include <cz/tgl.h>
#include <cz/ui.h>
#include <stdio.h>
#include <string.h>

#define MATCHES 200

/* 0 = fine (or back from the preview), 1 = error, -1 = HOME.  size: code. */
int cz_zcode_sketch(const char *path, const char *src, size_t len, int run, tgl_error_t *err)
{
    if (run) return tgl_preview(path, src, len, err);
    tgl_prog_t *p = tgl_compile(src, len, err);
    if (!p) return 1;
    tgl_prog_free(p);
    return 0;
}

const char *cz_zcode_sketch_decl(const char *name, size_t n)
{
    const tgl_api_t *a;
    for (int i = 0; (a = tgl_api(i)); i++)
        if (strlen(a->name) == n && !memcmp(a->name, name, n)) return a->decl;
    return NULL;
}

/* Choose a function or constant that starts with (else contains) the word. */
const char *cz_zcode_sketch_complete(const char *word, size_t n)
{
    const char **names = cz_malloc(MATCHES * sizeof(*names));
    if (!names) return NULL;
    const tgl_api_t *a;
    int count = 0;
    for (int pass = 0; pass < 2 && !count; pass++)
        for (int i = 0; count < MATCHES && (a = tgl_api(i)); i++) {
            const size_t len = strlen(a->name);
            for (size_t k = 0; k + n <= len && (!k || pass); k++)
                if (!strncasecmp(a->name + k, word, n)) { names[count++] = a->name; break; }
        }
    const int at = count > 1 ? cz_ui_menu("TinyGL", names, count, 0) : count - 1;
    const char *r = at < 0 ? NULL : names[at];
    cz_free(names);
    return r;
}
#endif
