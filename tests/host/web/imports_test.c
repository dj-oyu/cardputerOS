/* lib/web/imports.c: what is found of a module's imports, and that no text of a page makes it read elsewhere. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "imports.h"

void cz_breathe(void) { }
static int good, bad;
static void is(const char *src, const char *want)
{
    size_t n = strlen(src), cap = 4096;
    char *s = malloc(n + !n), *out = malloc(cap + 1);        /* exactly as long: ASan sees a step too far */
    memcpy(s, src, n);
    size_t l = web_imports(s, n, out, cap);
    out[l] = 0;
    if (strcmp(out, want)) {
        printf("BAD %.70s: \"%s\", not \"%s\"\n", src, out, want);
        bad++;
    } else {
        good++;
    }
    free(s);
    free(out);
}

int main(void)
{
    is("", "");
    is("import 'a'", "0a\n");
    is("import a from \"./a.js\"; import {b as c, d,} from './b.js'\nimport * as e from\n'/c.js'; import f, {g} from 'h'", "0./a.js\n0./b.js\n0/c.js\n0h\n");
    is("import{a}from'a';import*as b from'b';import c,*as d from'c'", "0a\n0b\n0c\n");
    is("import from from 'a'; import {from} from 'b'; import {default as x} from 'c'; import {'a b' as y} from 'd'", "0a\n0b\n0c\n0d\n");
    is("export * from 'a'; export * as b from 'b'; export {c} from 'c'; export {d as default}; import 'e'", "0a\n0b\n0c\n0e\n");
    is("export {a}\n'x'; import 'b'", "0b\n");
    is("export default 'a'; export const b = 'b'; export let c = {from: 'c'}; export function f() { return 'from' } import 'd'", "0d\n");
    is("import a from 'a.json' with {type: 'json'}; import b from 'b' with { 'type' : \"json\" }; import 'c'", "1a.json\n1b\n0c\n");
    is("import('a'); import('b').then(c => 'd'); import.meta.url; x.import; ({import: 'e'}); import 'f'", "0f\n");
    is("// import 'a'\n/* import 'b' */ import /* x */ 'c' // import 'd'", "0c\n");
    is("'import \"a\"'; \"import 'b'\"; `import 'c' ${ `import 'd'` + {a: \"import 'e'\"} } import 'f'`; import 'g'", "0g\n");
    is("function f() { import 'a'; } { import 'b' } import 'c'", "0c\n");
    is("const r = /import 'a'/; x = a / b; y = /[/'\"]/g; import 'c'", "0c\n");
    is("return /'/ ; import 'a'; (a) / 2 / '3'; import 'b'", "0a\n0b\n");
    is("import a from './\\u0061.js'; import 'b'", "0b\n");              /* the engine will find that one */
    is("import a from", "");
    is("import {a", "");
    is("import 'a", "0a\n");
    is("import ''; import 'b'", "0b\n");
    is("import importx from 'a'; exporting; importing 'b'; $import 'c'", "0a\n");
    is("}}}} import 'a'", "0a\n");
    is("'\\", "");
    is("`${`${`${", "");
    is("/[", "");
    is("/*", "");
    is("import\\", "");
    /* no more than there is room for */
    char out[8];
    good += web_imports("import 'abc'; import 'de'; import 'f'", 37, out, 7) == 7 && !memcmp(out, "0abc\n", 5) ? 0 : 1;
    size_t n = web_imports("import 'abc'; import 'def'", 26, out, 7);
    if (n != 5 || memcmp(out, "0abc\n", 5)) bad++, puts("BAD room"); else good++;
    /* anything */
    static const char *const parts[] = { "import", "export", "from", "'", "\"", "`", "${", "{", "}", "/", "*", "\\", "\n", " ", "a", ",", "(", ")", "with", "json", "[", "]", ":", "\xe3", "/*", "*/", "//", "." };
    unsigned x = 1;
    for (int i = 0; i < 200000; i++) {
        char text[200];
        size_t l = 0;
        for (int k = 0; k < 20; k++) {
            x = x * 1103515245u + 12345u;
            const char *p = parts[(x >> 16) % (sizeof parts / sizeof *parts)];
            memcpy(text + l, p, strlen(p));
            l += strlen(p);
        }
        char *s = malloc(l), *o = malloc(40);
        memcpy(s, text, l);
        if (web_imports(s, l, o, 40) > 40)
            bad++;
        free(s);
        free(o);
    }
    printf("imports_test: %d good, %d bad\n", good, bad);
    return bad != 0;
}
