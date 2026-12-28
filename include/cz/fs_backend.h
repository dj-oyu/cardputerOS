/* Filesystem backend interface of the VFS (owner: fs/).
 * Built-in backends: FatFs (fs/fs_fat.c, via cz_mount) and the RAM
 * filesystem (fs/ramfs.c, "/tmp").  A backend instance is attached to the
 * mount table with cz_mount_fs().  All callbacks run with the global VFS
 * mutex held, get paths relative to the mount root (always starting with
 * '/', already normalised, UTF-8) and return 0 / counts or -CZ_E*.        */
#pragma once
#include <cz/vfs.h>

struct cz_fs_ops {
    const char *name;                                   /* "fat32", "ramfs"... */
    int     (*open)(void *fs, const char *path, int flags, void **fh);
    ssize_t (*read)(void *fh, void *buf, size_t n);
    ssize_t (*write)(void *fh, const void *buf, size_t n);
    i64     (*seek)(void *fh, u64 pos);                 /* absolute, returns pos */
    i64     (*tell)(void *fh);
    i64     (*size)(void *fh);
    int     (*truncate)(void *fh);                      /* at the current position */
    int     (*sync)(void *fh);
    int     (*close)(void *fh);
    int     (*opendir)(void *fs, const char *path, void **dh);
    int     (*readdir)(void *dh, cz_dirent_t *ent);     /* 1 entry, 0 end */
    int     (*closedir)(void *dh);
    int     (*stat)(void *fs, const char *path, cz_stat_t *st);
    int     (*mkdir)(void *fs, const char *path);
    int     (*unlink)(void *fs, const char *path);
    int     (*rename)(void *fs, const char *from, const char *to);   /* same fs */
    int     (*statfs)(void *fs, cz_fsinfo_t *info);
    int     (*unmount)(void *fs);
    int     (*label)(void *fs, char *buf, size_t len);  /* optional */
    const char *(*type)(void *fs);                      /* optional, default name */
    int (*publish)(void *fs, const char *stage, const char *dest);
    int (*fstat)(void *fh, cz_stat_t *st);
    /* Optional whole-file snapshot into an empty stage. Advance dst on
     * success. Return -CZ_ENOSYS without changing either handle to copy. */
    int (*clone_stage)(void *dst,void *src);
    /* Removable media (optional, both or none).  gone: the medium under fs was
     * pulled out or exchanged.  detach: forget the medium without touching it;
     * the open handles stay allocated until their close(), and unmount() runs
     * after the last one. */
    bool    (*gone)(void *fs);
    void    (*detach)(void *fs);
};

/* Unmount although files are open: from now on they return -CZ_ENODEV, and
 * nothing of them reaches the medium any more (-CZ_ENOSYS without detach). */
int cz_umount_detach(const char *mountpoint);

/* Attach a mounted backend instance at mountpoint ("/x" or "/x/y"). */
int cz_mount_fs(const char *mountpoint, const cz_fs_ops_t *ops, void *fs, const char *source);
