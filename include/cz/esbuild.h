#pragma once
#include <cz/tty.h>

/* Borrow a zcode snapshot until return. On success the caller owns the
 * NUL-terminated bundle and releases it with cz_free after preview/install. */
int cz_esbuild_preview(cz_tty_t *tty, const char *path, const char *draft,
                       size_t length, char *error, size_t capacity, char **result);

#ifdef CZ_OXIDE_SHELL
int cz_oxide_query(cz_tty_t *tty, const char *src, size_t len, char *msg, size_t cap,
                   const char *kind, u32 pos, const char *filter, const char *path);
#endif
