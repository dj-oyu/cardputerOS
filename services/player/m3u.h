/* .m3u / .m3u8 playlist parsing (portable; see m3u.c). */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define CZP_M3U_PATH  256
#define CZP_M3U_TITLE 96

typedef struct {
    void *ctx;
    /* true if path is a file that can be played (NULL: accept every path) */
    bool (*exists)(void *ctx, const char *path);
    /* one resolved entry (title from #EXTINF, may be ""); return <0 to abort
     * with that error, >0 to stop, 0 to go on */
    int (*entry)(void *ctx, const char *path, const char *title);
    /* an entry that resolved to nothing (may be NULL) */
    void (*skipped)(void *ctx, const char *line);
} m3u_cb_t;

/* Parse a playlist held in memory; base_dir = the playlist's folder
 * (absolute).  Returns the number of entries handed to cb->entry. */
int czp_m3u_parse(const char *text, size_t len, const char *base_dir, const m3u_cb_t *cb);
/* Resolve one entry to an absolute, normalised path in out. 0 or -1. */
int czp_m3u_resolve(const char *entry, const char *base_dir, char *out, size_t n, const m3u_cb_t *cb);
