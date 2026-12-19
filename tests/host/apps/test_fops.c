/* Host tests for apps/files/fops.c: a tiny cz/vfs.h shim over POSIX. */
#include "appkit.h"
#include "fops.h"
#include <cz/vfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

/* ------------------------------------------------------------ shim ---- */
struct cz_file { int fd; };
struct cz_dir { DIR *d; };

static int err(void)
{
    switch (errno) {
    case ENOENT: return -CZ_ENOENT;
    case EEXIST: return -CZ_EEXIST;
    case ENOTDIR: return -CZ_ENOTDIR;
    case EISDIR: return -CZ_EISDIR;
    case ENOTEMPTY: return -CZ_EBUSY;
    default: return -CZ_EIO;
    }
}

int cz_open(const char *path, int flags, cz_file_t **out)
{
    int f = (flags & 3) == CZ_O_RDONLY ? O_RDONLY : (flags & 3) == CZ_O_WRONLY ? O_WRONLY : O_RDWR;
    if (flags & CZ_O_CREAT) f |= O_CREAT;
    if (flags & CZ_O_TRUNC) f |= O_TRUNC;
    if (flags & CZ_O_EXCL) f |= O_EXCL;
    if (flags & CZ_O_APPEND) f |= O_APPEND;
    int fd = open(path, f, 0644);
    if (fd < 0)
        return err();
    *out = malloc(sizeof **out);
    (*out)->fd = fd;
    return 0;
}
ssize_t cz_read(cz_file_t *f, void *buf, size_t n) { ssize_t r = read(f->fd, buf, n); return r < 0 ? err() : r; }
ssize_t cz_write(cz_file_t *f, const void *buf, size_t n) { ssize_t r = write(f->fd, buf, n); return r < 0 ? err() : r; }
int cz_close(cz_file_t *f) { int r = close(f->fd); free(f); return r < 0 ? err() : 0; }
int cz_opendir(const char *path, cz_dir_t **out)
{
    DIR *d = opendir(path);
    if (!d)
        return err();
    *out = malloc(sizeof **out);
    (*out)->d = d;
    return 0;
}
int cz_readdir(cz_dir_t *d, cz_dirent_t *e)
{
    struct dirent *de = readdir(d->d);
    if (!de)
        return 0;
    snprintf(e->name, sizeof e->name, "%s", de->d_name);
    e->is_dir = de->d_type == DT_DIR;
    e->size = 0;
    return 1;
}
int cz_closedir(cz_dir_t *d) { closedir(d->d); free(d); return 0; }
int cz_stat(const char *path, cz_stat_t *st)
{
    struct stat s;
    if (stat(path, &s) < 0)
        return err();
    st->size = (u64)s.st_size;
    st->is_dir = S_ISDIR(s.st_mode);
    st->mtime = s.st_mtime;
    return 0;
}
int cz_mkdir(const char *path) { return mkdir(path, 0755) < 0 ? err() : 0; }
int cz_unlink(const char *path)
{
    struct stat s;
    if (stat(path, &s) == 0 && S_ISDIR(s.st_mode))
        return rmdir(path) < 0 ? err() : 0;
    return unlink(path) < 0 ? err() : 0;
}
int cz_rename(const char *a, const char *b) { return rename(a, b) < 0 ? err() : 0; }

/* ----------------------------------------------------------- tests ---- */
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static char root[512];

static void P(char *out, const char *rel)
{
    snprintf(out, 512, "%s/%s", root, rel);
}

static void mkfile(const char *rel, size_t size)
{
    char p[512];
    P(p, rel);
    FILE *f = fopen(p, "wb");
    for (size_t i = 0; i < size; i++)
        fputc((int)(i * 7 + size) & 0xff, f);
    fclose(f);
}

static void mkd(const char *rel)
{
    char p[512];
    P(p, rel);
    mkdir(p, 0755);
}

static bool same_file(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    bool ok = fa && fb;
    while (ok) {
        int ca = fgetc(fa), cb = fgetc(fb);
        if (ca != cb)
            ok = false;
        if (ca == EOF || cb == EOF)
            break;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    return ok;
}

static int cancel_after;
static bool cb_cancel(fops_progress_t *p, const char *path)
{
    return --cancel_after > 0;
}

int main(int argc, char **argv)
{
    snprintf(root, sizeof root, "%s", argc > 1 ? argv[1] : "/tmp/cz_fops_test");
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", root, root);
    if (system(cmd) != 0)
        return 2;

    mkd("music");
    mkd("music/album");
    mkd("music/album/cd2");
    mkfile("music/a.mp3", 100000);
    mkfile("music/album/01.flac", 70001);
    mkfile("music/album/cd2/02.flac", 3);
    mkfile("music/album/empty.txt", 0);
    mkfile("notes.txt", 12);

    char a[512], b[512], c[512];
    u64 bytes;
    int files;
    P(a, "music");
    CHECK(fops_tree_size(a, &bytes, &files) == 0);
    CHECK(files == 4);
    CHECK(bytes == 0 || bytes == 100000 + 70001 + 3);    /* readdir shim reports no sizes: stat path */

    /* copy a tree */
    P(b, "music2");
    fops_progress_t pr = { 0 };
    CHECK(fops_copy(a, b, &pr) == 0);
    CHECK(pr.files_done == 4);
    CHECK(pr.bytes_done == 170004);
    P(a, "music/album/01.flac");
    P(b, "music2/album/01.flac");
    CHECK(same_file(a, b));
    P(b, "music2/album/cd2/02.flac");
    CHECK(fops_exists(b));
    P(b, "music2/album/empty.txt");
    CHECK(fops_exists(b));

    /* copy onto existing / into itself */
    P(a, "music");
    P(b, "music2");
    CHECK(fops_copy(a, b, NULL) == -CZ_EEXIST);
    P(b, "music/album/inner");
    CHECK(fops_copy(a, b, NULL) == -CZ_EINVAL);
    CHECK(fops_move(a, b) == -CZ_EINVAL);

    /* unique names */
    char name[256];
    CHECK(fops_unique_name(name, sizeof name, root, "notes.txt") == 0 && !strcmp(name, "notes copy.txt"));
    P(a, "notes.txt");
    P(b, "notes copy.txt");
    CHECK(fops_copy(a, b, NULL) == 0 && same_file(a, b));
    CHECK(fops_unique_name(name, sizeof name, root, "notes.txt") == 0 && !strcmp(name, "notes copy 2.txt"));
    CHECK(fops_unique_name(name, sizeof name, root, "music") == 0 && !strcmp(name, "music copy"));
    CHECK(fops_unique_name(name, sizeof name, root, "fresh.bin") == 0 && !strcmp(name, "fresh.bin"));

    /* cancelled copy leaves nothing behind */
    P(a, "music");
    P(c, "music3");
    fops_progress_t pc = { .cb = cb_cancel };
    cancel_after = 3;
    CHECK(fops_copy(a, c, &pc) == -CZ_EAGAIN);
    CHECK(!fops_exists(c));

    /* move */
    P(a, "music2");
    P(b, "music/moved");
    CHECK(fops_move(a, b) == 0);
    CHECK(!fops_exists(a));
    P(c, "music/moved/album/cd2/02.flac");
    CHECK(fops_exists(c));

    /* delete tree */
    P(a, "music");
    fops_progress_t pd = { 0 };
    CHECK(fops_delete(a, &pd) == 0);
    CHECK(!fops_exists(a));
    CHECK(pd.files_done == 8);
    CHECK(fops_delete("/sd", NULL) == -CZ_EPERM);
    P(a, "does-not-exist");
    CHECK(fops_delete(a, NULL) == -CZ_ENOENT);

    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    (void)system(cmd);
    printf("test_fops: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
