/* Streaming decompression for HTTP content codings (RFC 1950/1951/1952).
 * Portable.  Pulls compressed bytes from rd, pushes the output to wr in pieces
 * of at most 32 KiB; memory is fixed (~42 KiB, one allocation) whatever the
 * data says.  The size of the output is the receiver's business: wr stops the
 * decompression by returning < 0. */
#pragma once
#include <cz/types.h>

enum { INFLATE_GZIP, INFLATE_DEFLATE /* zlib; raw deflate, which some servers send, is detected */ };

typedef struct {
    ssize_t (*rd)(void *arg, u8 *buf, size_t n);     /* > 0, 0 = end, < 0 error */
    int     (*wr)(void *arg, const u8 *p, size_t n);
    void *arg;
} inflate_io_t;

/* 0; -CZ_EPROTO: damaged, truncated or followed by garbage (*why says which);
 * -CZ_ENOMEM; or the error of rd / wr. */
int inflate_run(int format, const inflate_io_t *io, const char **why);

/* One zlib stream followed by other data, as in a Git pack.  *unused is the number of bytes
 * handed out by rd that lie behind the stream; rd is never asked for more than 1 KiB. */
int inflate_zlib_prefix(const inflate_io_t *io, size_t *unused, const char **why);
