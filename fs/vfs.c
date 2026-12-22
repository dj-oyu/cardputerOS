/* Virtual file system: path normalisation, mount table and dispatch to the
 * filesystem backends (FatFs, RAM fs).  One recursive mutex serialises all
 * filesystem work: FatFs is built non-reentrant and its disk I/O blocks
 * (the cooperative scheduler would otherwise interleave two operations).
 * (owner: fs/)                                                              */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/fs_backend.h>
#include <string.h>
#include "fs_priv.h"

#define MAX_MOUNTS 8
#define FILE_MAGIC 0x465a4c45u
#define DIR_MAGIC  0x445a4952u

/* On the heap: a mount whose medium went away leaves the table at once, but
 * lives (dead) until the last file or directory open on it is closed. */
typedef struct mount {
    bool dead;
    char path[32];
    size_t plen;
    const cz_fs_ops_t *ops;
    void *fs;
    char source[16];
    int open_files;
} mount_t;

struct cz_file {
    u32 magic;
    mount_t *m;
    void *fh;
    int flags;
    struct cz_file *next;    /* list of open files (cz_vfs_sync_all) */
};

struct cz_dir {
    u32 magic;
    mount_t *m;          /* NULL: virtual directory listing mount points */
    void *dh;
    int idx;
    char vpath[32];
};

static mount_t *mounts[MAX_MOUNTS];
static cz_file_t *open_list;
static cz_mutex_t vfs_lock = CZ_MUTEX_INIT(vfs_lock);

void cz__vfs_lock(void) { cz_mutex_lock(&vfs_lock); }
void cz__vfs_unlock(void) { cz_mutex_unlock(&vfs_lock); }

/* ---------------------------------------------------------------- paths */
static int push_path(char *out, size_t outlen, size_t *len, const char *s)
{
    while (*s) {
        while (*s == '/')
            s++;
        if (!*s)
            break;
        const char *e = s;
        while (*e && *e != '/')
            e++;
        size_t n = (size_t)(e - s);
        if (n == 1 && s[0] == '.') {
            /* stay */
        } else if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (*len > 0 && out[*len - 1] != '/')
                (*len)--;
            if (*len > 0)
                (*len)--;
        } else {
            if (*len + 1 + n + 1 > outlen)
                return -CZ_EINVAL;
            out[(*len)++] = '/';
            memcpy(out + *len, s, n);
            *len += n;
        }
        s = e;
    }
    return 0;
}

int cz_path_join(char *out, size_t outlen, const char *cwd, const char *path)
{
    char tmp[CZ_PATH_MAX];
    size_t len = 0;
    if (!out || outlen < 2)
        return -CZ_EINVAL;
    if (!path)
        path = "";
    if (path[0] != '/' && cwd) {
        int r = push_path(tmp, sizeof(tmp), &len, cwd);
        if (r)
            return r;
    }
    int r = push_path(tmp, sizeof(tmp), &len, path);
    if (r)
        return r;
    if (len == 0)
        tmp[len++] = '/';
    if (len + 1 > outlen)
        return -CZ_EINVAL;
    memcpy(out, tmp, len);
    out[len] = 0;
    return 0;
}

/* ---------------------------------------------------------------- mounts */
static void mount_free(mount_t *m)
{
    if (m->ops->unmount)
        m->ops->unmount(m->fs);
    cz_free(m);
}

/* Take m out of the table without touching its medium (lock held). */
static void mount_detach(mount_t *m)
{
    for (int i = 0; i < MAX_MOUNTS; i++)
        if (mounts[i] == m)
            mounts[i] = NULL;
    m->dead = true;
    m->ops->detach(m->fs);
    CZ_LOGW("vfs", "%s (%s) is gone, %d open", m->path, m->source, m->open_files);
    if (!m->open_files)
        mount_free(m);
}

static bool mount_gone(mount_t *m) { return m->ops->gone && m->ops->detach && m->ops->gone(m->fs); }

/* An open handle was closed (lock held). */
static void mount_unref(mount_t *m)
{
    if (--m->open_files == 0 && m->dead)
        mount_free(m);
}

/* May the backend be called for a handle of m?  0 or -CZ_ENODEV (lock held). */
static int mount_live(mount_t *m)
{
    if (!m->dead && mount_gone(m))
        mount_detach(m);             /* m stays: the caller has a handle on it */
    return m->dead ? -CZ_ENODEV : 0;
}

/* The result of a backend call: an error because the medium went away during
 * it is -CZ_ENODEV, whatever the backend made of it. */
static i64 mount_result(mount_t *m, i64 r)
{
    return r < 0 && mount_live(m) ? -CZ_ENODEV : r;
}

static mount_t *find_mount(const char *norm, const char **rel)
{
    mount_t *best = NULL;
    for (int i = 0; i < MAX_MOUNTS; i++) {
        mount_t *m = mounts[i];
        if (!m)
            continue;
        bool match;
        if (m->plen == 1)
            match = true;                          /* mounted at "/" */
        else
            match = strncmp(norm, m->path, m->plen) == 0 &&
                    (norm[m->plen] == 0 || norm[m->plen] == '/');
        if (match && (!best || m->plen > best->plen))
            best = m;
    }
    if (best && rel) {
        const char *r = best->plen == 1 ? norm : norm + best->plen;
        *rel = *r ? r : "/";
    }
    return best;
}

/* "/" and any strict prefix of a mount point act as (virtual) directories. */
static bool is_virtual_dir(const char *norm)
{
    if (strcmp(norm, "/") == 0)
        return true;
    size_t n = strlen(norm);
    for (int i = 0; i < MAX_MOUNTS; i++)
        if (mounts[i] && mounts[i]->plen > n && strncmp(mounts[i]->path, norm, n) == 0 &&
            mounts[i]->path[n] == '/')
            return true;
    return false;
}

static int resolve(const char *path, char *norm, mount_t **mp, const char **rel)
{
    if (!path)
        return -CZ_EINVAL;
    int r = cz_path_join(norm, CZ_PATH_MAX, "/", path);
    if (r)
        return r;
    *mp = find_mount(norm, rel);
    if (*mp && mount_gone(*mp)) {
        mount_detach(*mp);
        *mp = find_mount(norm, rel);
    }
    /* A path below /sd without a card there: maybe one was put in. */
    if (cz__is_sd_path(norm) && (!*mp || strcmp((*mp)->path, "/sd")) && cz__media_access() == 0)
        *mp = find_mount(norm, rel);
    return *mp ? 0 : -CZ_ENOENT;
}

static mount_t *find_exact(const char *norm)
{
    for (int i = 0; i < MAX_MOUNTS; i++)
        if (mounts[i] && strcmp(mounts[i]->path, norm) == 0)
            return mounts[i];
    return NULL;
}

int cz_mount_fs(const char *mountpoint, const cz_fs_ops_t *ops, void *fs, const char *source)
{
    char norm[CZ_PATH_MAX];
    int r = cz_path_join(norm, sizeof(norm), "/", mountpoint);
    if (r)
        return r;
    if (strlen(norm) >= sizeof(mounts[0]->path))
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    int slot = -1;
    mount_t *old = find_exact(norm);
    if (old && mount_gone(old)) {
        mount_detach(old);
        old = NULL;
    }
    if (old) {
        r = -CZ_EBUSY;
    } else {
        for (int i = 0; i < MAX_MOUNTS && slot < 0; i++)
            if (!mounts[i])
                slot = i;
        mount_t *m = slot < 0 ? NULL : cz_calloc(1, sizeof(*m));
        if (!m) {
            r = slot < 0 ? -CZ_ENOSPC : -CZ_ENOMEM;
        } else {
            strlcpy(m->path, norm, sizeof(m->path));
            m->plen = strlen(m->path);
            m->ops = ops;
            m->fs = fs;
            strlcpy(m->source, source ? source : "", sizeof(m->source));
            mounts[slot] = m;
        }
    }
    cz_mutex_unlock(&vfs_lock);
    if (r == 0)
        CZ_LOGI("vfs", "mounted %s (%s) at %s", source ? source : "-",
                ops->type ? ops->type(fs) : ops->name, norm);
    return r;
}

int cz_mount(const char *mountpoint, const char *blockdev)
{
    cz_blockdev_t *d = blockdev ? cz_blockdev_find(blockdev) : NULL;
    if (!d || !d->num_blocks)
        return -CZ_ENODEV;
    /* the SD card at /sd: which of its partitions is for fs/media.c to say */
    if (!strcmp(mountpoint, "/sd") && !strncmp(blockdev, "sd0", 3))
        return cz__media_mount(d);
    return cz__fat_mount(mountpoint, d);
}

bool cz_is_mounted(const char *mountpoint)
{
    char norm[CZ_PATH_MAX];
    if (!mountpoint || cz_path_join(norm, sizeof(norm), "/", mountpoint))
        return false;
    cz_mutex_lock(&vfs_lock);
    mount_t *m = find_exact(norm);
    bool r = m && !mount_gone(m);
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_umount(const char *mountpoint)
{
    char norm[CZ_PATH_MAX];
    int r = mountpoint ? cz_path_join(norm, sizeof(norm), "/", mountpoint) : -CZ_EINVAL;
    if (r)
        return r;
    cz_mutex_lock(&vfs_lock);
    mount_t *m = find_exact(norm);
    if (!m) {
        r = -CZ_ENOENT;
    } else if (mount_gone(m)) {
        mount_detach(m);
    } else if (m->open_files) {
        r = -CZ_EBUSY;
    } else {
        r = m->ops->unmount ? m->ops->unmount(m->fs) : 0;
        if (r == 0) {
            for (int i = 0; i < MAX_MOUNTS; i++)
                if (mounts[i] == m)
                    mounts[i] = NULL;
            cz_free(m);
        }
    }
    cz_mutex_unlock(&vfs_lock);
    if (r == 0)
        CZ_LOGI("vfs", "unmounted %s", norm);
    return r;
}

int cz_umount_detach(const char *mountpoint)
{
    cz_mutex_lock(&vfs_lock);
    mount_t *m = find_exact(mountpoint);
    int r = !m ? -CZ_ENOENT : m->ops->detach ? 0 : -CZ_ENOSYS;
    if (r == 0)
        mount_detach(m);
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_mount_get(int idx, cz_mount_info_t *out)
{
    int r = -CZ_ENOENT;
    cz_mutex_lock(&vfs_lock);
    for (int i = 0, n = 0; i < MAX_MOUNTS; i++) {
        mount_t *m = mounts[i];
        if (!m || mount_gone(m) || n++ != idx)
            continue;
        memset(out, 0, sizeof(*out));
        strlcpy(out->mountpoint, m->path, sizeof(out->mountpoint));
        strlcpy(out->source, m->source, sizeof(out->source));
        strlcpy(out->fstype, m->ops->type ? m->ops->type(m->fs) : m->ops->name, sizeof(out->fstype));
        if (m->ops->label)
            m->ops->label(m->fs, out->label, sizeof(out->label));
        out->open_files = m->open_files;
        r = 0;
        break;
    }
    cz_mutex_unlock(&vfs_lock);
    return r;
}

/* Backend calls.  HOP: for an open handle, which keeps m alive.  OP: for a path
 * just resolved; m itself may be freed by the check when nothing is open. */
#define HOP(m, call) (mount_live(m) ? -CZ_ENODEV : mount_result(m, (m)->ops->call))
#define OP(m, call)  (int)path_result(m, (m)->ops->call)

static i64 path_result(mount_t *m, i64 r)
{
    if (r < 0 && mount_gone(m)) {
        mount_detach(m);
        return -CZ_ENODEV;
    }
    return r;
}

/* ---------------------------------------------------------------- files */
static bool file_ok(cz_file_t *f) { return f && f->magic == FILE_MAGIC; }

int cz_open(const char *path, int flags, cz_file_t **out)
{
    char norm[CZ_PATH_MAX];
    mount_t *m;
    const char *rel;
    if (!out)
        return -CZ_EINVAL;
    *out = NULL;
    cz_mutex_lock(&vfs_lock);
    int r = resolve(path, norm, &m, &rel);
    if (r == 0 && strcmp(rel, "/") == 0)
        r = -CZ_EISDIR;
    if (r == -CZ_ENOENT && is_virtual_dir(norm))
        r = -CZ_EISDIR;
    if (r == 0 && (flags & CZ_O_CREAT) && (flags & 3) == CZ_O_RDONLY)
        flags = (flags & ~3) | CZ_O_RDWR;     /* creating needs write access */
    void *fh = NULL;
    if (r == 0)
        r = m->ops->open ? OP(m, open(m->fs, rel, flags, &fh)) : -CZ_ENOSYS;
    if (r == 0) {
        cz_file_t *f = cz_malloc(sizeof(*f));
        if (!f) {
            m->ops->close(fh);
            r = -CZ_ENOMEM;
        } else {
            f->magic = FILE_MAGIC;
            f->m = m;
            f->fh = fh;
            f->flags = flags;
            f->next = open_list;
            open_list = f;
            m->open_files++;
            *out = f;
        }
    }
    cz_mutex_unlock(&vfs_lock);
    return r;
}

ssize_t cz_read(cz_file_t *f, void *buf, size_t n)
{
    if (!file_ok(f) || (!buf && n))
        return -CZ_EINVAL;
    if ((f->flags & 3) == CZ_O_WRONLY)
        return -CZ_EPERM;
    if (!n)
        return 0;
    cz_mutex_lock(&vfs_lock);
    ssize_t r = HOP(f->m, read(f->fh, buf, n));
    cz_mutex_unlock(&vfs_lock);
    return r;
}

ssize_t cz_write(cz_file_t *f, const void *buf, size_t n)
{
    if (!file_ok(f) || (!buf && n))
        return -CZ_EINVAL;
    if ((f->flags & 3) == CZ_O_RDONLY)
        return -CZ_EPERM;
    if (!n)
        return 0;
    cz_mutex_lock(&vfs_lock);
    ssize_t r = 0;
    if (f->flags & CZ_O_APPEND) {
        i64 sz = HOP(f->m, size(f->fh));
        i64 p = sz >= 0 ? HOP(f->m, seek(f->fh, (u64)sz)) : sz;
        if (p < 0)
            r = p;
    }
    if (r == 0)
        r = HOP(f->m, write(f->fh, buf, n));
    cz_mutex_unlock(&vfs_lock);
    return r;
}

i64 cz_seek(cz_file_t *f, i64 off, int whence)
{
    if (!file_ok(f))
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    i64 base = 0, r;
    if (whence == CZ_SEEK_CUR)
        base = HOP(f->m, tell(f->fh));
    else if (whence == CZ_SEEK_END)
        base = HOP(f->m, size(f->fh));
    else if (whence != CZ_SEEK_SET)
        base = -CZ_EINVAL;
    if (base < 0)
        r = base;
    else if (base + off < 0)
        r = -CZ_EINVAL;
    else
        r = HOP(f->m, seek(f->fh, (u64)(base + off)));
    cz_mutex_unlock(&vfs_lock);
    return r;
}

i64 cz_tell(cz_file_t *f)
{
    if (!file_ok(f))
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    i64 r = HOP(f->m, tell(f->fh));
    cz_mutex_unlock(&vfs_lock);
    return r;
}

i64 cz_fsize(cz_file_t *f)
{
    if (!file_ok(f))
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    i64 r = HOP(f->m, size(f->fh));
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_fsync(cz_file_t *f)
{
    if (!file_ok(f))
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    int r = f->m->ops->sync ? (int)HOP(f->m, sync(f->fh)) : 0;
    cz_mutex_unlock(&vfs_lock);
    return r;
}

/* Note: the file position is kept, but clamped to the new size (seeking past
 * the end of a FAT file would extend it again). */
int cz_ftruncate(cz_file_t *f, u64 size)
{
    if (!file_ok(f))
        return -CZ_EINVAL;
    if ((f->flags & 3) == CZ_O_RDONLY)
        return -CZ_EPERM;
    cz_mutex_lock(&vfs_lock);
    if (mount_live(f->m)) {
        cz_mutex_unlock(&vfs_lock);
        return -CZ_ENODEV;
    }
    const cz_fs_ops_t *o = f->m->ops;
    i64 cur = o->tell(f->fh);
    i64 r = o->truncate ? o->seek(f->fh, size) : -CZ_ENOSYS;
    if (r >= 0 && (u64)r != size)
        r = -CZ_ENOSPC;                       /* could not extend */
    if (r >= 0)
        r = o->truncate(f->fh);
    if (cur >= 0)
        o->seek(f->fh, (u64)cur < size ? (u64)cur : size);
    r = mount_result(f->m, r);
    cz_mutex_unlock(&vfs_lock);
    return r < 0 ? (int)r : 0;
}

int cz_close(cz_file_t *f)
{
    if (!file_ok(f))
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    bool dead = mount_live(f->m) != 0;
    int r = (int)mount_result(f->m, f->m->ops->close(f->fh));
    if (dead)                        /* what was not written yet is lost */
        r = (f->flags & 3) == CZ_O_RDONLY ? 0 : -CZ_ENODEV;
    mount_unref(f->m);
    for (cz_file_t **pp = &open_list; *pp; pp = &(*pp)->next)
        if (*pp == f) {
            *pp = f->next;
            break;
        }
    f->magic = 0;
    cz_free(f);
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_vfs_sync_all(void)
{
    int err = 0;
    cz_mutex_lock(&vfs_lock);
    for (cz_file_t *f = open_list; f; f = f->next)
        if ((f->flags & 3) != CZ_O_RDONLY && f->m->ops->sync && !mount_live(f->m)) {
            int r = (int)HOP(f->m, sync(f->fh));
            if (r < 0 && !err)
                err = r;
        }
    for (int i = 0; i < MAX_MOUNTS; i++) {
        cz_blockdev_t *d = mounts[i] ? cz_blockdev_find(mounts[i]->source) : NULL;
        if (d && d->sync) {
            int r = d->sync(d);
            if (r < 0 && !err)
                err = r;
        }
    }
    cz_mutex_unlock(&vfs_lock);
    return err;
}

/* ---------------------------------------------------------------- directories */
int cz_opendir(const char *path, cz_dir_t **out)
{
    char norm[CZ_PATH_MAX];
    mount_t *m;
    const char *rel;
    if (!out)
        return -CZ_EINVAL;
    *out = NULL;
    cz_mutex_lock(&vfs_lock);
    int r = resolve(path, norm, &m, &rel);
    cz_dir_t *d = NULL;
    if (r == -CZ_ENOENT && is_virtual_dir(norm)) {
        if (strlen(norm) < sizeof(d->vpath)) {
            d = cz_calloc(1, sizeof(*d));
            r = d ? 0 : -CZ_ENOMEM;
            if (d) {
                d->magic = DIR_MAGIC;
                strlcpy(d->vpath, norm, sizeof(d->vpath));
            }
        }
    } else if (r == 0) {
        void *dh = NULL;
        r = m->ops->opendir ? OP(m, opendir(m->fs, rel, &dh)) : -CZ_ENOSYS;
        if (r == 0) {
            d = cz_calloc(1, sizeof(*d));
            if (!d) {
                m->ops->closedir(dh);
                r = -CZ_ENOMEM;
            } else {
                d->magic = DIR_MAGIC;
                d->m = m;
                d->dh = dh;
                m->open_files++;
            }
        }
    }
    *out = d;
    cz_mutex_unlock(&vfs_lock);
    return r;
}

/* Next path component of a mount point below the virtual directory vpath. */
static const char *virt_child(const char *vpath, const mount_t *m, size_t *len)
{
    size_t n = strcmp(vpath, "/") == 0 ? 0 : strlen(vpath);
    if (!m || m->plen <= n + 1 || strncmp(m->path, vpath, n) != 0 || m->path[n] != '/')
        return NULL;
    const char *s = m->path + n + 1;
    const char *e = strchr(s, '/');
    *len = e ? (size_t)(e - s) : strlen(s);
    return s;
}

int cz_readdir(cz_dir_t *d, cz_dirent_t *ent)
{
    if (!d || d->magic != DIR_MAGIC || !ent)
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    int r = 0;
    if (d->m) {
        r = HOP(d->m, readdir(d->dh, ent));
    } else {
        while (d->idx < MAX_MOUNTS) {
            size_t len;
            const char *s = virt_child(d->vpath, mounts[d->idx], &len);
            int me = d->idx++;
            if (!s || len >= sizeof(ent->name))
                continue;
            bool dup = false;
            for (int j = 0; j < me && !dup; j++) {
                size_t l2;
                const char *s2 = virt_child(d->vpath, mounts[j], &l2);
                dup = s2 && l2 == len && memcmp(s, s2, len) == 0;
            }
            if (dup)
                continue;
            memset(ent, 0, sizeof(*ent));
            memcpy(ent->name, s, len);
            ent->is_dir = true;
            r = 1;
            break;
        }
    }
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_closedir(cz_dir_t *d)
{
    if (!d || d->magic != DIR_MAGIC)
        return -CZ_EINVAL;
    cz_mutex_lock(&vfs_lock);
    int r = 0;
    if (d->m) {
        bool dead = mount_live(d->m) != 0;
        r = d->m->ops->closedir(d->dh);
        if (dead)
            r = 0;
        mount_unref(d->m);
    }
    d->magic = 0;
    cz_free(d);
    cz_mutex_unlock(&vfs_lock);
    return r;
}

/* ---------------------------------------------------------------- namespace ops */
int cz_stat(const char *path, cz_stat_t *st)
{
    char norm[CZ_PATH_MAX];
    mount_t *m;
    const char *rel;
    if (!st)
        return -CZ_EINVAL;
    memset(st, 0, sizeof(*st));
    cz_mutex_lock(&vfs_lock);
    int r = resolve(path, norm, &m, &rel);
    if (r == 0)
        r = OP(m, stat(m->fs, rel, st));
    if (r == -CZ_ENOENT && is_virtual_dir(norm)) {
        st->is_dir = true;
        r = 0;
    }
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_mkdir(const char *path)
{
    char norm[CZ_PATH_MAX];
    mount_t *m;
    const char *rel;
    cz_mutex_lock(&vfs_lock);
    int r = resolve(path, norm, &m, &rel);
    if (r == 0 && strcmp(rel, "/") == 0)
        r = -CZ_EEXIST;
    else if (r == 0)
        r = m->ops->mkdir ? OP(m, mkdir(m->fs, rel)) : -CZ_ENOSYS;
    else if (is_virtual_dir(norm))
        r = -CZ_EEXIST;
    else
        r = -CZ_EPERM;                 /* outside every mount */
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_mkdir_p(const char *path)
{
    char norm[CZ_PATH_MAX];
    int r = path ? cz_path_join(norm, sizeof(norm), "/", path) : -CZ_EINVAL;
    if (r)
        return r;
    for (char *p = norm + 1;; p++) {
        if (*p == '/' || *p == 0) {
            char c = *p;
            *p = 0;
            cz_stat_t st;
            r = cz_stat(norm, &st);
            if (r == 0 && !st.is_dir)
                return -CZ_ENOTDIR;
            if (r == -CZ_ENOENT)
                r = cz_mkdir(norm);
            if (r == -CZ_EEXIST)
                r = 0;
            *p = c;
            if (r)
                return r;
            if (!c)
                break;
        }
    }
    return 0;
}

int cz_unlink(const char *path)
{
    char norm[CZ_PATH_MAX];
    mount_t *m;
    const char *rel;
    cz_mutex_lock(&vfs_lock);
    int r = resolve(path, norm, &m, &rel);
    if (r == 0 && strcmp(rel, "/") == 0)
        r = -CZ_EBUSY;                 /* a mount point */
    else if (r == 0)
        r = m->ops->unlink ? OP(m, unlink(m->fs, rel)) : -CZ_ENOSYS;
    else if (is_virtual_dir(norm))
        r = -CZ_EBUSY;
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_rename(const char *from, const char *to)
{
    char n1[CZ_PATH_MAX], n2[CZ_PATH_MAX];
    mount_t *m1, *m2;
    const char *r1, *r2;
    cz_mutex_lock(&vfs_lock);
    int r = resolve(from, n1, &m1, &r1);
    if (r == 0)
        r = resolve(to, n2, &m2, &r2);
    if (r == 0 && m1 != m2)
        r = -CZ_EINVAL;                /* cross-device: copy + delete instead */
    else if (r == 0 && (strcmp(r1, "/") == 0 || strcmp(r2, "/") == 0))
        r = -CZ_EBUSY;
    else if (r == 0 && strcmp(n1, n2) == 0)
        r = 0;
    else if (r == 0) {
        size_t l1 = strlen(n1);
        if (strncmp(n2, n1, l1) == 0 && n2[l1] == '/')
            r = -CZ_EINVAL;            /* directory into itself */
        else
            r = m1->ops->rename ? OP(m1, rename(m1->fs, r1, r2)) : -CZ_ENOSYS;
    }
    cz_mutex_unlock(&vfs_lock);
    return r;
}

int cz_statfs(const char *path, u64 *total_bytes, u64 *free_bytes)
{
    char norm[CZ_PATH_MAX];
    mount_t *m;
    const char *rel;
    u64 t = 0, f = 0;
    cz_mutex_lock(&vfs_lock);
    int r = resolve(path, norm, &m, &rel);
    if (r == 0)
        r = m->ops->statfs ? OP(m, statfs(m->fs, &t, &f)) : -CZ_ENOSYS;
    cz_mutex_unlock(&vfs_lock);
    if (total_bytes)
        *total_bytes = t;
    if (free_bytes)
        *free_bytes = f;
    return r;
}

int cz_format(const char *blockdev, const char *label)
{
    cz_blockdev_t *d = blockdev ? cz_blockdev_find(blockdev) : NULL;
    if (!d || !d->num_blocks)
        return -CZ_ENODEV;
    cz_mutex_lock(&vfs_lock);
    int r = 0;
    for (int i = 0; i < MAX_MOUNTS; i++)
        if (mounts[i] && strcmp(mounts[i]->source, d->name) == 0)
            r = -CZ_EBUSY;
    if (r == 0)
        r = cz__fat_format(d, label);
    cz_mutex_unlock(&vfs_lock);
    return r;
}

/* ---------------------------------------------------------------- helpers */
#define READ_FILE_MAX (64u * 1024 * 1024)

int cz_read_file(const char *path, char **data, size_t *len)
{
    cz_file_t *f;
    if (!data)
        return -CZ_EINVAL;
    *data = NULL;
    if (len)
        *len = 0;
    int r = cz_open(path, CZ_O_RDONLY, &f);
    if (r)
        return r;
    i64 sz = cz_fsize(f);
    if (sz < 0 || (u64)sz > READ_FILE_MAX) {
        cz_close(f);
        return sz < 0 ? (int)sz : -CZ_ENOMEM;
    }
    char *buf = cz_malloc((size_t)sz + 1);
    if (!buf) {
        cz_close(f);
        return -CZ_ENOMEM;
    }
    size_t got = 0;
    while (got < (size_t)sz) {
        ssize_t n = cz_read(f, buf + got, (size_t)sz - got);
        if (n < 0) {
            cz_free(buf);
            cz_close(f);
            return (int)n;
        }
        if (n == 0)
            break;
        got += (size_t)n;
    }
    cz_close(f);
    buf[got] = 0;
    *data = buf;
    if (len)
        *len = got;
    return 0;
}

int cz_write_file(const char *path, const void *data, size_t len)
{
    cz_file_t *f;
    int r = cz_open(path, CZ_O_WRONLY | CZ_O_CREAT | CZ_O_TRUNC, &f);
    if (r)
        return r;
    ssize_t n = len ? cz_write(f, data, len) : 0;
    if (n >= 0 && (size_t)n != len)
        n = -CZ_ENOSPC;
    int rc = cz_close(f);
    if (n < 0)
        return (int)n;
    return rc;
}
