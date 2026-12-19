/* File manager tree operations (copy / delete / move / unique names). */
#include "fops.h"
#include "appkit.h"
#include <cz/vfs.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifndef AK_HOST_TEST
#include <cz/kernel.h>
#define fops_yield() cz_yield()
#else
#define fops_yield() do { } while (0)
#endif

#define COPY_CHUNK (32 * 1024)

bool fops_exists(const char *path)
{
    cz_stat_t st;
    return cz_stat(path, &st) >= 0;
}

static bool progress(fops_progress_t *pr, const char *path)
{
    if (!pr || !pr->cb)
        return true;
    return pr->cb(pr, path);
}

/* --------------------------------------------------------------- size --- */
static int tree_size(const char *path, u64 *bytes, int *files, int depth)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        return r;
    if (!st.is_dir) {
        *bytes += st.size;
        (*files)++;
        return 0;
    }
    if (depth >= FOPS_MAX_DEPTH)
        return -CZ_EINVAL;
    cz_dir_t *d;
    if ((r = cz_opendir(path, &d)) < 0)
        return r;
    cz_dirent_t *e = malloc(sizeof *e);
    char *sub = malloc(512);
    if (!e || !sub) {
        free(e);
        free(sub);
        cz_closedir(d);
        return -CZ_ENOMEM;
    }
    while ((r = cz_readdir(d, e)) > 0) {
        if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
            continue;
        if (ak_path_join(sub, 512, path, e->name) < 0)
            continue;
        if (e->is_dir) {
            if ((r = tree_size(sub, bytes, files, depth + 1)) < 0)
                break;
        } else {
            *bytes += e->size;
            (*files)++;
        }
    }
    cz_closedir(d);
    free(e);
    free(sub);
    return r < 0 ? r : 0;
}

int fops_tree_size(const char *path, u64 *bytes, int *files)
{
    *bytes = 0;
    *files = 0;
    return tree_size(path, bytes, files, 0);
}

/* --------------------------------------------------------------- copy --- */
static int copy_file(const char *src, const char *dst, fops_progress_t *pr)
{
    cz_file_t *in, *out;
    int r = cz_open(src, CZ_O_RDONLY, &in);
    if (r < 0)
        return r;
    r = cz_open(dst, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_EXCL, &out);
    if (r < 0) {
        cz_close(in);
        return r;
    }
    u8 *buf = malloc(COPY_CHUNK);
    if (!buf) {
        cz_close(in);
        cz_close(out);
        cz_unlink(dst);
        return -CZ_ENOMEM;
    }
    for (;;) {
        ssize_t n = cz_read(in, buf, COPY_CHUNK);
        if (n < 0) {
            r = (int)n;
            break;
        }
        if (n == 0) {
            r = 0;
            break;
        }
        ssize_t w = cz_write(out, buf, (size_t)n);
        if (w != n) {
            r = w < 0 ? (int)w : -CZ_ENOSPC;
            break;
        }
        if (pr)
            pr->bytes_done += (u64)n;
        if (!progress(pr, src)) {
            r = -CZ_EAGAIN;
            break;
        }
        fops_yield();
    }
    free(buf);
    cz_close(in);
    int rc = cz_close(out);
    if (r == 0 && rc < 0)
        r = rc;
    if (r < 0)
        cz_unlink(dst);       /* no half-copied files */
    else if (pr)
        pr->files_done++;
    return r;
}

static int copy_tree(const char *src, const char *dst, fops_progress_t *pr, int depth)
{
    cz_stat_t st;
    int r = cz_stat(src, &st);
    if (r < 0)
        return r;
    if (!st.is_dir)
        return copy_file(src, dst, pr);
    if (depth >= FOPS_MAX_DEPTH)
        return -CZ_EINVAL;
    if ((r = cz_mkdir(dst)) < 0)
        return r;
    cz_dir_t *d;
    if ((r = cz_opendir(src, &d)) < 0)
        return r;
    cz_dirent_t *e = malloc(sizeof *e);
    char *s = malloc(512), *t = malloc(512);
    if (!e || !s || !t) {
        r = -CZ_ENOMEM;
        goto out;
    }
    while ((r = cz_readdir(d, e)) > 0) {
        if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
            continue;
        if (ak_path_join(s, 512, src, e->name) < 0 || ak_path_join(t, 512, dst, e->name) < 0) {
            r = -CZ_EINVAL;
            break;
        }
        if ((r = copy_tree(s, t, pr, depth + 1)) < 0)
            break;
        if (!progress(pr, s)) {
            r = -CZ_EAGAIN;
            break;
        }
    }
out:
    cz_closedir(d);
    free(e);
    free(s);
    free(t);
    return r < 0 ? r : 0;
}

int fops_copy(const char *src, const char *dst, fops_progress_t *pr)
{
    if (ak_path_inside(dst, src))
        return -CZ_EINVAL;
    if (fops_exists(dst))
        return -CZ_EEXIST;
    int r = copy_tree(src, dst, pr, 0);
    if (r < 0 && fops_exists(dst)) {
        /* roll back a partial tree copy (best effort) */
        fops_delete(dst, NULL);
    }
    return r;
}

/* ------------------------------------------------------------- delete --- */
static int delete_tree(const char *path, fops_progress_t *pr, int depth)
{
    cz_stat_t st;
    int r = cz_stat(path, &st);
    if (r < 0)
        return r;
    if (!st.is_dir) {
        r = cz_unlink(path);
        if (r >= 0 && pr) {
            pr->files_done++;
            pr->bytes_done += st.size;
        }
        if (r >= 0 && !progress(pr, path))
            return -CZ_EAGAIN;
        return r;
    }
    if (depth >= FOPS_MAX_DEPTH)
        return -CZ_EINVAL;
    cz_dirent_t *e = malloc(sizeof *e);
    char *sub = malloc(512);
    if (!e || !sub) {
        free(e);
        free(sub);
        return -CZ_ENOMEM;
    }
    /* Re-open after every removal: deleting while iterating is not
     * guaranteed to be safe on every file system. */
    for (;;) {
        cz_dir_t *d;
        if ((r = cz_opendir(path, &d)) < 0)
            break;
        bool found = false;
        while ((r = cz_readdir(d, e)) > 0) {
            if (strcmp(e->name, ".") && strcmp(e->name, "..")) {
                found = true;
                break;
            }
        }
        cz_closedir(d);
        if (r < 0 || !found)
            break;
        if (ak_path_join(sub, 512, path, e->name) < 0) {
            r = -CZ_EINVAL;
            break;
        }
        if ((r = delete_tree(sub, pr, depth + 1)) < 0)
            break;
        fops_yield();
    }
    free(e);
    free(sub);
    if (r < 0)
        return r;
    return cz_unlink(path);
}

int fops_delete(const char *path, fops_progress_t *pr)
{
    if (!strcmp(path, "/") || !strcmp(path, "/sd"))
        return -CZ_EPERM;
    return delete_tree(path, pr, 0);
}

int fops_move(const char *src, const char *dst)
{
    if (ak_path_inside(dst, src))
        return -CZ_EINVAL;
    if (fops_exists(dst))
        return -CZ_EEXIST;
    return cz_rename(src, dst);
}

/* --------------------------------------------------------------- names --- */
int fops_unique_name(char *out, size_t n, const char *dir, const char *name)
{
    char path[512];
    if (ak_path_join(path, sizeof path, dir, name) < 0)
        return -CZ_EINVAL;
    if (!fops_exists(path)) {
        snprintf(out, n, "%s", name);
        return 0;
    }
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name)
        dot = name + strlen(name);
    int stem = (int)(dot - name);
    for (int i = 1; i < 100; i++) {
        char cand[256];
        if (i == 1)
            snprintf(cand, sizeof cand, "%.*s copy%s", stem, name, dot);
        else
            snprintf(cand, sizeof cand, "%.*s copy %d%s", stem, name, i, dot);
        if (ak_path_join(path, sizeof path, dir, cand) < 0)
            return -CZ_EINVAL;
        if (!fops_exists(path)) {
            snprintf(out, n, "%s", cand);
            return 0;
        }
    }
    return -CZ_EEXIST;
}
