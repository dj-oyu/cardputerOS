/* Markdown of a page, shortened for somebody who only reads it.  Portable (tests/host/web/plain_test.c). */
#pragma once
#include <cz/net.h>
#include <cz/types.h>

/* In place, returns the new length: no pictures, no empty lines in a row, and unless `links` no addresses of links. */
size_t web_plain(char *s, size_t n, bool links);
/* n, or less if that is more than max: at the end of a line if one is near, never inside a character. */
size_t web_plain_cut(const char *s, size_t n, size_t max);
/* An address of this device, of a local network, or of nobody. */
bool web_is_private(const cz_ipaddr_t *ip);
