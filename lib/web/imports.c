/* What a module imports, found without compiling it: strings, comments, templates and (nearly always) regular
 * expressions are stepped over.  A mistake costs a request or saves none; the engine asks for what it needs itself. */
#ifdef CZ_WEB
#include <cz/away.h>
#include <string.h>
#include "imports.h"

#define SPEC_MAX 1024
#define DEEP     64                      /* templates in templates */

static bool letter(int c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_' || c == '$' || c == '\\' || c >= 0x80; }

typedef struct { const u8 *s; size_t n, i; int depth, open[DEEP], templates; bool value; } scan_t;
typedef struct { size_t at, n; int kind; } token_t;       /* kind: 0 the end, 'a' a word, '"' a string (without the quotes), else the character */

static void template_text(scan_t *z)
{
    while (z->i < z->n) {
        u8 c = z->s[z->i++];
        if (c == '\\')
            z->i++;
        else if (c == '`') {
            z->value = true;
            return;
        } else if (c == '$' && z->i < z->n && z->s[z->i] == '{' && z->templates < DEEP) {
            z->i++;
            z->open[z->templates++] = z->depth++;
            z->value = false;
            return;
        }
    }
}

/* After these words comes a value, so a "/" begins a regular expression. */
static bool before_value(const u8 *w, size_t n)
{
    static const char *const words[] = { "return", "typeof", "case", "in", "of", "delete", "void", "throw", "new", "else", "do", "await", "yield", "instanceof", NULL };
    if (n < 2 || n > 10)                 /* nearly every word of a script that was made small */
        return false;
    for (int i = 0; words[i]; i++)
        if (strlen(words[i]) == n && !memcmp(words[i], w, n))
            return true;
    return false;
}

static token_t next(scan_t *z)
{
    const u8 *s = z->s;
    while (z->i < z->n) {
        size_t at = z->i;
        u8 c = s[z->i++], d = z->i < z->n ? s[z->i] : 0;
        if (c <= ' ')
            continue;
        if (c == '/' && d == '/') {
            while (z->i < z->n && s[z->i] != '\n')
                z->i++;
        } else if (c == '/' && d == '*') {
            const u8 *e = z->i + 1 < z->n ? memmem(s + z->i + 1, z->n - z->i - 1, "*/", 2) : NULL;
            z->i = e ? (size_t)(e - s) + 2 : z->n;
        } else if (c == '/' && !z->value) {
            bool set = false;
            for (; z->i < z->n && s[z->i] != '\n' && (set || s[z->i] != '/'); z->i++) {
                if (s[z->i] == '\\')
                    z->i++;
                else if (s[z->i] == '[')
                    set = true;
                else if (s[z->i] == ']')
                    set = false;
            }
            z->i++;
            z->value = true;
        } else if (c == '"' || c == '\'') {
            while (z->i < z->n && s[z->i] != c && s[z->i] != '\n')
                z->i += s[z->i] == '\\' ? 2 : 1;
            z->i = CZ_MIN(z->i, z->n);
            token_t t = { at + 1, z->i - at - 1, '"' };
            z->i++;
            z->value = true;
            return t;
        } else if (c == '`') {
            template_text(z);
        } else if (letter(c)) {
            while (z->i < z->n && letter(s[z->i]))
                z->i++;
            bool part = at && s[at - 1] == '.';
            z->value = part || !before_value(s + at, z->i - at);
            return (token_t){ at, z->i - at, part ? '.' : 'a' };
        } else {
            if (c == '{') {
                z->depth++;
            } else if (c == '}') {
                z->depth -= z->depth > 0;
                if (z->templates && z->open[z->templates - 1] == z->depth) {
                    z->templates--;
                    template_text(z);
                    continue;
                }
            }
            z->value = c == ')' || c == ']';
            return (token_t){ at, 1, c };
        }
    }
    return (token_t){ z->n, 0, 0 };
}

static bool is(const scan_t *z, token_t t, const char *w) { return t.kind == 'a' && t.n == strlen(w) && !memcmp(z->s + t.at, w, t.n); }

size_t web_imports(const char *src, size_t n, char *out, size_t cap)
{
    scan_t z = { .s = (const u8 *)src, .n = n };
    size_t o = 0;
    token_t t = next(&z);
    for (u32 turns = 1; t.kind; turns++) {
        if (turns % 1024 == 0)
            cz_breathe();
        bool import = is(&z, t, "import"), export = is(&z, t, "export");
        if (z.depth || (!import && !export)) {
            t = next(&z);
            continue;
        }
        /* import "x" | import a, {b as c}, * as d from "x" | export * as a from "x" | export {a} from "x" */
        bool names = false;
        int left = 4000;                 /* more names than anybody writes */
        t = next(&z);
        if (export && t.kind != '*' && t.kind != '{')
            continue;
        while (t.kind && left-- && !(t.kind == '"' && !z.depth)) {
            if (z.depth ? t.kind != '{' && t.kind != ',' && t.kind != 'a' && t.kind != '"'
                        : t.kind != ',' && t.kind != '*' && t.kind != '}' && (t.kind != 'a' || is(&z, t, "import") || is(&z, t, "export")))
                break;
            names = is(&z, t, "from");
            t = next(&z);
            if (export && !z.depth && !names && t.kind != 'a' && t.kind != '}' && t.kind != ',')
                break;
        }
        if (t.kind != '"' || z.depth || (export && !names))
            continue;
        token_t spec = t;
        t = next(&z);
        bool json = false;
        if (is(&z, t, "with")) {
            for (int i = 0; i < 6 && t.kind && t.kind != '}'; i++, t = next(&z))
                json |= t.kind == '"' && t.n == 4 && !memcmp(z.s + t.at, "json", 4);
        }
        if (!spec.n || spec.n > SPEC_MAX || memchr(src + spec.at, '\\', spec.n) || o + spec.n + 2 > cap)
            continue;
        out[o++] = json ? '1' : '0';
        memcpy(out + o, src + spec.at, spec.n);
        o += spec.n;
        out[o++] = '\n';
    }
    return o;
}
#endif
