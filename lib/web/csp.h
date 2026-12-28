/* What a Content-Security-Policy says about code made from text.  Portable (tests/host/web/csp_test.c). */
#pragma once
#include <cz/types.h>

/* The value of the header, or the content of the <meta>: may a page run eval(), new Function() and the like under it? */
bool web_csp_eval(const char *value, size_t n);
