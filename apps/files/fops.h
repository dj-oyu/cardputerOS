/* File manager tree operations on top of cz/vfs.h (portable: the host tests
 * run them against a POSIX shim, tests/host/apps/test_fops.c). */
#pragma once
#include <cz/types.h>

typedef struct fops_progress {
    u64  bytes_total, bytes_done;
    int  files_total, files_done;
    /* Called regularly (every file and every ~64 KB); return false to cancel. */
    bool (*cb)(struct fops_progress *p, const char *path);
    void *ctx;
} fops_progress_t;

#define FOPS_MAX_DEPTH 24

/* Recursive size / file count of a file or directory. */
int  fops_tree_size(const char *path, u64 *bytes, int *files);
/* Copy a file or a whole directory tree to dst (dst must not exist).
 * Returns 0, -CZ_EEXIST, -CZ_EINVAL (dst inside src), -CZ_EAGAIN (cancelled) or an I/O error. */
int  fops_copy(const char *src, const char *dst, fops_progress_t *pr);
/* Delete a file or a directory tree. */
int  fops_delete(const char *path, fops_progress_t *pr);
/* Move (rename on the same volume). Refuses to move a folder into itself. */
int  fops_move(const char *src, const char *dst);
/* Name for a copy of `name` in dir that does not exist yet:
 * "a.txt" -> "a copy.txt" -> "a copy 2.txt"... Returns 0 or -CZ_EEXIST. */
int  fops_unique_name(char *out, size_t n, const char *dir, const char *name);
bool fops_exists(const char *path);
