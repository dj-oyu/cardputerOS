/* RAM filesystem ("/tmp"): a small in-memory tree for scratch files, tests
 * and use without an SD card.  Contents are lost at power off.  Size is
 * capped (CZ_RAMFS_DEFAULT_MAX).  Runs under the VFS mutex.  (owner: fs/) */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/vfs.h>
#include <cz/fs_backend.h>
#include <string.h>
#include "fs_priv.h"

typedef struct rnode {
    char *name;
    bool is_dir;
    bool unlinked;
    int opens;
    struct rnode *parent, *child, *next;
    u8 *data;
    size_t size, cap;
    i64 mtime;
    u32 change_tag;
} rnode_t;

typedef struct {
    rnode_t *root;
    size_t used, max;
} ramfs_t;

typedef struct {
    ramfs_t *fs;
    rnode_t *n;
    u64 pos;
} rfile_t;

typedef struct {
    ramfs_t *fs;
    rnode_t *dir;
    size_t idx;          /* entries may be unlinked while iterating */
} rdir_t;

static i64 now(void) { return cz_wallclock(); }

static void touch_file(rnode_t *n)
{
    /* The VFS lock serializes mutations. Wall time only resolves seconds. */
    static u32 revision;
    n->mtime = now();
    n->change_tag = ++revision;
}

static rnode_t *new_node(const char *name, size_t len, bool dir)
{
    rnode_t *n = cz_calloc(1, sizeof(*n));
    if (!n)
        return NULL;
    n->name = cz_malloc(len + 1);
    if (!n->name) {
        cz_free(n);
        return NULL;
    }
    memcpy(n->name, name, len);
    n->name[len] = 0;
    n->is_dir = dir;
    touch_file(n);
    return n;
}

static void free_node(ramfs_t *fs, rnode_t *n)
{
    fs->used -= n->cap;
    cz_free(n->data);
    cz_free(n->name);
    cz_free(n);
}

static void detach(rnode_t *n)
{
    rnode_t **pp = &n->parent->child;
    while (*pp && *pp != n)
        pp = &(*pp)->next;
    if (*pp)
        *pp = n->next;
    n->next = NULL;
    n->parent = NULL;
}

static void attach(rnode_t *dir, rnode_t *n)
{
    n->parent = dir;
    n->next = dir->child;
    dir->child = n;
    dir->mtime = now();
}

static rnode_t *child(rnode_t *dir, const char *name, size_t len)
{
    for (rnode_t *c = dir->child; c; c = c->next)
        if (strlen(c->name) == len && memcmp(c->name, name, len) == 0)
            return c;
    return NULL;
}

/* Walk a normalised relative path.  With parent_out the last component is
 * not looked up: *parent_out = its directory, *last + *lastlen = the name. */
static int walk(ramfs_t *fs, const char *path, rnode_t **out, rnode_t **parent_out,
                const char **last, size_t *lastlen)
{
    rnode_t *cur = fs->root;
    const char *s = path;
    while (*s == '/')
        s++;
    if (!*s) {
        if (parent_out)
            return -CZ_EINVAL;          /* the root has no parent */
        *out = cur;
        return 0;
    }
    for (;;) {
        const char *e = strchr(s, '/');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        if (!e && parent_out) {
            *parent_out = cur;
            *last = s;
            *lastlen = len;
            return 0;
        }
        if (!cur->is_dir)
            return -CZ_ENOTDIR;
        rnode_t *c = child(cur, s, len);
        if (!c)
            return -CZ_ENOENT;
        cur = c;
        if (!e)
            break;
        s = e + 1;
    }
    *out = cur;
    return 0;
}

static int lookup_parent(ramfs_t *fs, const char *path, rnode_t **dir, const char **name, size_t *len)
{
    int r = walk(fs, path, NULL, dir, name, len);
    if (r)
        return r;
    if (!(*dir)->is_dir)
        return -CZ_ENOTDIR;
    if (*len == 0 || *len > 255)
        return -CZ_EINVAL;
    return 0;
}

static int reserve(ramfs_t *fs, rnode_t *n, size_t need)
{
    if (need <= n->cap)
        return 0;
    size_t cap = n->cap ? n->cap : 256;
    while (cap < need)
        cap = cap < (1u << 20) ? cap * 2 : cap + (1u << 20);
    if (fs->used - n->cap + cap > fs->max) {
        cap = need;
        if (fs->used - n->cap + cap > fs->max)
            return -CZ_ENOSPC;
    }
    u8 *d = cz_realloc(n->data, cap);
    if (!d)
        return -CZ_ENOMEM;
    if (cap > n->cap)
        memset(d + n->cap, 0, cap - n->cap);
    fs->used = fs->used - n->cap + cap;
    n->data = d;
    n->cap = cap;
    return 0;
}

/* ---------------------------------------------------------------- files */
static int r_open(void *vfs, const char *path, int flags, void **fh)
{
    ramfs_t *fs = vfs;
    rnode_t *dir, *n;
    const char *name;
    size_t len;
    int r = lookup_parent(fs, path, &dir, &name, &len);
    if (r)
        return r;
    n = child(dir, name, len);
    if (n && (flags & CZ_O_CREAT) && (flags & CZ_O_EXCL))
        return -CZ_EEXIST;
    if (n && n->is_dir)
        return -CZ_EISDIR;
    if (!n) {
        if (!(flags & CZ_O_CREAT))
            return -CZ_ENOENT;
        n = new_node(name, len, false);
        if (!n)
            return -CZ_ENOMEM;
        attach(dir, n);
    }
    rfile_t *f = cz_calloc(1, sizeof(*f));
    if (!f)
        return -CZ_ENOMEM;
    if ((flags & CZ_O_TRUNC) && (flags & 3) != CZ_O_RDONLY) {
        n->size = 0;
        touch_file(n);
    }
    f->fs = fs;
    f->n = n;
    n->opens++;
    *fh = f;
    return 0;
}

static ssize_t r_read(void *fh, void *buf, size_t len)
{
    rfile_t *f = fh;
    if (f->pos >= f->n->size)
        return 0;
    size_t n = CZ_MIN(len, f->n->size - (size_t)f->pos);
    memcpy(buf, f->n->data + f->pos, n);
    f->pos += n;
    return (ssize_t)n;
}

static ssize_t r_write(void *fh, const void *buf, size_t len)
{
    rfile_t *f = fh;
    size_t end = (size_t)f->pos + len;
    int r = reserve(f->fs, f->n, end);
    if (r)
        return r;
    if (f->pos > f->n->size)           /* hole after a seek past the end */
        memset(f->n->data + f->n->size, 0, (size_t)f->pos - f->n->size);
    memcpy(f->n->data + f->pos, buf, len);
    f->pos = end;
    if (end > f->n->size)
        f->n->size = end;
    touch_file(f->n);
    return (ssize_t)len;
}

static i64 r_seek(void *fh, u64 pos)
{
    rfile_t *f = fh;
    if (pos > f->fs->max)
        return -CZ_EINVAL;
    f->pos = pos;
    return (i64)pos;
}

static i64 r_tell(void *fh) { return (i64)((rfile_t *)fh)->pos; }
static i64 r_size(void *fh) { return (i64)((rfile_t *)fh)->n->size; }

static int r_truncate(void *fh)
{
    rfile_t *f = fh;
    size_t sz = (size_t)f->pos;
    if (sz > f->n->size) {
        int r = reserve(f->fs, f->n, sz);
        if (r)
            return r;
        memset(f->n->data + f->n->size, 0, sz - f->n->size);
    }
    f->n->size = sz;
    touch_file(f->n);
    return 0;
}

static int r_sync(void *fh) { (void)fh; return 0; }

static int r_close(void *fh)
{
    rfile_t *f = fh;
    rnode_t *n = f->n;
    if (--n->opens == 0 && n->unlinked)
        free_node(f->fs, n);
    cz_free(f);
    return 0;
}

/* ---------------------------------------------------------------- dirs */
static int r_opendir(void *vfs, const char *path, void **dh)
{
    rnode_t *n;
    int r = walk(vfs, path, &n, NULL, NULL, NULL);
    if (r)
        return r;
    if (!n->is_dir)
        return -CZ_ENOTDIR;
    rdir_t *d = cz_calloc(1, sizeof(*d));
    if (!d)
        return -CZ_ENOMEM;
    d->fs = vfs;
    d->dir = n;
    n->opens++;
    *dh = d;
    return 0;
}

static int r_readdir(void *dh, cz_dirent_t *ent)
{
    rdir_t *d = dh;
    if (d->dir->unlinked)
        return 0;
    rnode_t *c = d->dir->child;
    for (size_t i = 0; c && i < d->idx; i++)
        c = c->next;
    if (!c)
        return 0;
    d->idx++;
    memset(ent, 0, sizeof(*ent));
    strlcpy(ent->name, c->name, sizeof(ent->name));
    ent->is_dir = c->is_dir;
    ent->size = c->size;
    return 1;
}

static int r_closedir(void *dh)
{
    rdir_t *d = dh;
    if (--d->dir->opens == 0 && d->dir->unlinked)
        free_node(d->fs, d->dir);
    cz_free(d);
    return 0;
}

/* ---------------------------------------------------------------- namespace */
static int r_fstat(void *fh, cz_stat_t *st)
{
    rnode_t *n = ((rfile_t *)fh)->n;
    *st = (cz_stat_t){.size = n->size, .mtime = n->mtime, .change_tag = n->change_tag};
    return 0;
}

static int r_stat(void *vfs, const char *path, cz_stat_t *st)
{
    rnode_t *n;
    int r = walk(vfs, path, &n, NULL, NULL, NULL);
    if (r)
        return r;
    st->is_dir = n->is_dir;
    st->size = n->is_dir ? 0 : n->size;
    st->mtime = n->mtime;
    return 0;
}

static int r_mkdir(void *vfs, const char *path)
{
    rnode_t *dir;
    const char *name;
    size_t len;
    int r = lookup_parent(vfs, path, &dir, &name, &len);
    if (r)
        return r;
    if (child(dir, name, len))
        return -CZ_EEXIST;
    rnode_t *n = new_node(name, len, true);
    if (!n)
        return -CZ_ENOMEM;
    attach(dir, n);
    return 0;
}

static int r_unlink(void *vfs, const char *path)
{
    ramfs_t *fs = vfs;
    rnode_t *n;
    int r = walk(fs, path, &n, NULL, NULL, NULL);
    if (r)
        return r;
    if (n == fs->root)
        return -CZ_EBUSY;
    if (n->is_dir && n->child)
        return -CZ_EBUSY;                 /* not empty */
    rnode_t *p = n->parent;
    detach(n);
    p->mtime = now();
    if (n->opens)
        n->unlinked = true;               /* freed on last close */
    else
        free_node(fs, n);
    return 0;
}

static int r_rename(void *vfs, const char *from, const char *to)
{
    ramfs_t *fs = vfs;
    rnode_t *n, *dir;
    const char *name;
    size_t len;
    int r = walk(fs, from, &n, NULL, NULL, NULL);
    if (r)
        return r;
    if (n == fs->root)
        return -CZ_EBUSY;
    r = lookup_parent(fs, to, &dir, &name, &len);
    if (r)
        return r;
    for (rnode_t *a = dir; a; a = a->parent)
        if (a == n)
            return -CZ_EINVAL;            /* into itself */
    rnode_t *old = child(dir, name, len);
    if (old == n)
        return 0;
    if (old) {
        if (old->is_dir != n->is_dir)
            return old->is_dir ? -CZ_EISDIR : -CZ_ENOTDIR;
        if (old->is_dir && old->child)
            return -CZ_EBUSY;
    }
    char *nm = cz_malloc(len + 1);
    if (!nm)
        return -CZ_ENOMEM;
    if (old) {
        detach(old);
        if (old->opens)
            old->unlinked = true;
        else
            free_node(fs, old);
    }
    memcpy(nm, name, len);
    nm[len] = 0;
    rnode_t *p = n->parent;
    detach(n);
    p->mtime = now();
    cz_free(n->name);
    n->name = nm;
    attach(dir, n);
    return 0;
}

static int r_statfs(void *vfs, cz_fsinfo_t *info)
{
    ramfs_t *fs = vfs;
    info->type = 0x858458f6u; /* RAMFS_MAGIC */
    info->block_size = 1;
    info->total_bytes = fs->max;
    info->free_bytes = fs->max > fs->used ? fs->max - fs->used : 0;
    return 0;
}

static void free_tree(ramfs_t *fs, rnode_t *n)
{
    rnode_t *c = n->child;
    while (c) {
        rnode_t *next = c->next;
        free_tree(fs, c);
        c = next;
    }
    free_node(fs, n);
}

static int r_unmount(void *vfs)
{
    ramfs_t *fs = vfs;
    free_tree(fs, fs->root);
    cz_free(fs);
    return 0;
}

static const cz_fs_ops_t ramfs_ops = {
    .name = "ramfs",
    .open = r_open,
    .read = r_read,
    .write = r_write,
    .seek = r_seek,
    .tell = r_tell,
    .size = r_size,
    .fstat = r_fstat,
    .truncate = r_truncate,
    .sync = r_sync,
    .close = r_close,
    .opendir = r_opendir,
    .readdir = r_readdir,
    .closedir = r_closedir,
    .stat = r_stat,
    .mkdir = r_mkdir,
    .unlink = r_unlink,
    .rename = r_rename,
    .publish = r_rename,
    .statfs = r_statfs,
    .unmount = r_unmount,
};

int cz__ramfs_mount(const char *mountpoint, size_t max_bytes)
{
    ramfs_t *fs = cz_calloc(1, sizeof(*fs));
    if (!fs)
        return -CZ_ENOMEM;
    fs->max = max_bytes ? max_bytes : CZ_RAMFS_DEFAULT_MAX;
    fs->root = new_node("", 0, true);
    if (!fs->root) {
        cz_free(fs);
        return -CZ_ENOMEM;
    }
    int r = cz_mount_fs(mountpoint, &ramfs_ops, fs, "ram");
    if (r)
        r_unmount(fs);
    return r;
}
