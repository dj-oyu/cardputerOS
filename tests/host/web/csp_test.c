/* lib/web/csp.c: which policies allow eval(). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csp.h"

int main(void)
{
    static const struct { const char *policy; bool may; } all[] = {
        { "", true }, { " ; ,, ;", true }, { "img-src 'self'", true }, { "script-src-elem 'self'; script-src-attr 'none'", true },
        { "script-src 'self'", false }, { "script-src", false }, { "default-src 'self'", false }, { "default-src 'none'", false },
        { "script-src 'self' 'unsafe-eval'", true }, { "SCRIPT-SRC 'Unsafe-Eval'", true }, { "\tscript-src\t*\t'unsafe-eval'\t", true },
        { "script-src * 'unsafe-inline'", false }, { "script-src 'wasm-unsafe-eval'", false }, { "script-src unsafe-eval", false },
        { "default-src 'none'; script-src 'unsafe-eval'", true }, { "script-src 'unsafe-eval'; default-src 'none'", true },
        { "default-src 'unsafe-eval'; script-src 'self'", false }, { "script-src 'self'; default-src 'unsafe-eval'", false },
        { "script-src 'unsafe-eval'; script-src 'self'", true }, { "script-src 'self'; script-src 'unsafe-eval'", false },
        { "default-src 'self'; default-src 'unsafe-eval'", false }, { "script-src 'unsafe-eval', default-src 'self'", false },
        { "img-src *, script-src 'unsafe-eval'", true }, { "report-uri /x;script-src 'nonce-abc'", false }, { "xscript-src 'self'", true },
    };
    int bad = 0, n = (int)(sizeof all / sizeof *all);
    for (int i = 0; i < n; i++) {
        size_t l = strlen(all[i].policy);
        char *exact = malloc(l + !l);        /* ASan sees a step too far */
        memcpy(exact, all[i].policy, l);
        if (web_csp_eval(exact, l) != all[i].may)
            bad++, printf("BAD %s\n", all[i].policy);
        free(exact);
    }
    printf("csp: %d ok, %d bad\n", n - bad, bad);
    return bad != 0;
}
