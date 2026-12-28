#pragma once
#include <cz/tty.h>

typedef struct {
    u32 bytes, js, hints, index;
    bool cached;
} cz_czc_info_t;

/* Lookup borrows the editor snapshot. A miss must use the normal TS service. */
bool cz_czc_query(const char *src, size_t len, char *msg, size_t cap,
                  const char *kind, u32 pos, const char *path);
/* Enumerate declaration types from one validated snapshot. Strings are borrowed. */
typedef void (*cz_czc_decl_fn)(void *, u32, u32, const u8 *, size_t);
bool cz_czc_declarations(const char *path, const char *src, size_t len,
                         cz_czc_decl_fn visit, void *arg);
/* Caller frees the validated image with cz_free. */
#ifdef CZ_OXIDE_SHELL
u8 *cz_czc_read(const char *path, size_t *size);
#ifdef CZ_OXIDE_WORKERS
/* Only for an immutable live snapshot returned by cz_czc_read. */
bool cz_czc_sources_match(const u8 *snapshot, size_t size, const char *path);
#endif
#endif
bool cz_czc_cached(const char *path, const char *draft, size_t len, cz_czc_info_t *info);
bool cz_czc_publish(const char *path, const char *draft, size_t len,
                    const void *data, size_t size, cz_czc_info_t *info);
int cz_czc_build(cz_tty_t *tty, const char *path, const char *draft, size_t length,
                 char *error, size_t capacity, cz_czc_info_t *info);
