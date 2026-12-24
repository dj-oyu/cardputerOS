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

static const tgl_api_t *entry(int glsl, int i) { return glsl ? tgl_glsl_api(i) : tgl_api(i); }

/* A new sketch: 0 triangles, 1 a shader, -1 neither. */
int cz_zcode_sketch_kind(void)
{
    static const char *const kinds[] = { "Triangles (OpenGL)", "Shader (GLSL)" };
    return cz_ui_menu("New sketch", kinds, 2, 0);
}

/* glsl: the word is in the text of a shader. */
const char *cz_zcode_sketch_decl(const char *name, size_t n, int glsl)
{
    const tgl_api_t *a;
    for (int i = 0; (a = entry(glsl, i)); i++)
        if (strlen(a->name) == n && !memcmp(a->name, name, n)) return a->decl;
    return NULL;
}

/* Choose a function or constant that starts with (else contains) the word. */
const char *cz_zcode_sketch_complete(const char *word, size_t n, int glsl)
{
    const char **names = cz_malloc(MATCHES * sizeof(*names));
    if (!names) return NULL;
    const tgl_api_t *a;
    int count = 0;
    for (int pass = 0; pass < 2 && !count; pass++)
        for (int i = 0; count < MATCHES && (a = entry(glsl, i)); i++) {
            const size_t len = strlen(a->name);
            for (size_t k = 0; k + n <= len && (!k || pass); k++)
                if (!strncasecmp(a->name + k, word, n)) { names[count++] = a->name; break; }
        }
    const int at = count > 1 ? cz_ui_menu(glsl ? "GLSL" : "TinyGL", names, count, 0) : count - 1;
    const char *r = at < 0 ? NULL : names[at];
    cz_free(names);
    return r;
}
#endif
