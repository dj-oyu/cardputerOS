/* Virtual file system (owner: fs/). The SD card FAT32 partition is mounted
 * at "/sd".  Paths are absolute, '/' separated, UTF-8.                     */
#pragma once
#include <cz/types.h>

enum { CZ_O_RDONLY = 0, CZ_O_WRONLY = 1, CZ_O_RDWR = 2, CZ_O_CREAT = 0x40,
       CZ_O_TRUNC = 0x200, CZ_O_APPEND = 0x400, CZ_O_EXCL = 0x80 };
enum { CZ_SEEK_SET = 0, CZ_SEEK_CUR = 1, CZ_SEEK_END = 2 };

typedef struct cz_file cz_file_t;
typedef struct cz_dir  cz_dir_t;
typedef struct cz_stage cz_stage_t;
/* A private replacement, pinned to its mount until finish consumes it. */
int cz_stage_begin(const char *path, cz_stage_t **out);
/* CZ_O_RDWR without TRUNC snapshots the current file. APPEND stages
 * publish just the suffix via cz_stage_append. */
int cz_stage_open(const char *path, cz_stage_t **out, int flags, const volatile bool *cancel);
/* Snapshot an existing file into a private stage, with the cursor at zero. */
int cz_stage_update(const char *path, cz_stage_t **out, const volatile bool *cancel);
/* Borrowed for read, seek and sync only. Lifetime ends at stage finish. */
cz_file_t *cz_stage_view(cz_stage_t *s);
int cz_stage_write(cz_stage_t *s, const void *data, size_t size);
/* Resizing an append stage converts it to a complete replacement. */
int cz_stage_truncate(cz_stage_t **stage, u64 size, const volatile bool *cancel);
int cz_truncate_file(const char *path, u64 size, const volatile bool *cancel);
/* Copy through a hidden stage on the destination mount, then publish. */
int cz_copy_file(const char *src, const char *dest, bool exclusive, const volatile bool *cancel);
int cz_stage_write_at(cz_stage_t *s, const void *data, size_t size, i64 offset,
                      const volatile bool *cancel);
/* Consume a staged suffix, appending to the version current at commit. */
int cz_stage_append(cz_stage_t *s, const volatile bool *cancel);
int cz_stage_finish(cz_stage_t *s, bool publish, const volatile bool *cancel);

typedef struct {
    u64  size;
    bool is_dir;
    u32  change_tag;   /* fstat hint alongside size/mtime, may repeat or be zero */
    i64  mtime;        /* unix seconds, 0 unknown */
} cz_stat_t;

typedef struct {
    char name[256];
    bool is_dir;
    u64  size;
} cz_dirent_t;

int  cz_open(const char *path, int flags, cz_file_t **out);
ssize_t cz_read(cz_file_t *f, void *buf, size_t n);
ssize_t cz_write(cz_file_t *f, const void *buf, size_t n);
i64  cz_seek(cz_file_t *f, i64 off, int whence);   /* returns new position */
i64  cz_tell(cz_file_t *f);
i64  cz_fsize(cz_file_t *f);
int  cz_fstat(cz_file_t *f, cz_stat_t *st);
/* For suffix-only append, include the currently published prefix. */
int  cz_stage_stat(cz_stage_t *s, cz_stat_t *st);
int  cz_fsync(cz_file_t *f);
int  cz_close(cz_file_t *f);

int  cz_opendir(const char *path, cz_dir_t **out);
int  cz_readdir(cz_dir_t *d, cz_dirent_t *ent);   /* 1 = got entry, 0 = end, <0 error */
int  cz_closedir(cz_dir_t *d);

int  cz_stat(const char *path, cz_stat_t *st);
int  cz_mkdir(const char *path);
int  cz_unlink(const char *path);                 /* file or empty dir */
int  cz_rename(const char *from, const char *to);
int  cz_statfs(const char *path, u64 *total_bytes, u64 *free_bytes);
typedef struct {
    u64 total_bytes, free_bytes;
    u32 block_size, type; /* accounting unit in bytes, Linux filesystem magic */
} cz_fsinfo_t;
/* Like cz_statfs, but require an existing entry on a real mount. */
int  cz_fsinfo(const char *path, cz_fsinfo_t *info);

/* Helpers: read a whole (small) file into a malloc'd buffer (NUL terminated). */
int  cz_read_file(const char *path, char **data, size_t *len);
int  cz_write_file(const char *path, const void *data, size_t len);
/* Publish a complete replacement under the VFS lock. No power-loss guarantee. */
int cz_publish_file(const char *path, const void *data, size_t len, bool append,
                    const volatile bool *cancel);
/* Compare and replace under one VFS lock. -CZ_EAGAIN if contents differ. */
int cz_replace_unchanged(const char *path, const void *expected, size_t size,
                         const void *data, size_t len);

/* Path utilities (cwd is per-thread-less: the shell keeps its own cwd). */
int  cz_path_join(char *out, size_t outlen, const char *cwd, const char *path);  /* normalises . and .. */

/* Mount table (FatFs volumes or other backends) */
typedef struct cz_fs_ops cz_fs_ops_t;
int  cz_mount(const char *mountpoint, const char *blockdev);
bool cz_is_mounted(const char *mountpoint);

/* ---- additions (owner: fs/) ------------------------------------------------
 * Mount table: "/sd" = FAT/exFAT partition of the SD card (sd0p1, or sd0 for
 * an unpartitioned card), "/tmp" = RAM filesystem (lost at power off).
 * "/" is a virtual directory listing the mount points.                     */
#define CZ_PATH_MAX 512          /* max normalised path length incl. NUL */

int  cz_umount(const char *mountpoint);           /* -CZ_EBUSY if files are open */
typedef struct {
    char mountpoint[32];
    char source[16];        /* block device ("sd0p1") or "ram"                 */
    char fstype[8];         /* "fat12" "fat16" "fat32" "exfat" "ramfs"         */
    char label[24];         /* volume label (UTF-8), may be empty              */
    int  open_files;
} cz_mount_info_t;
/* Enumerate mounts: idx 0.. ; returns 0, or -CZ_ENOENT past the last one. */
int  cz_mount_get(int idx, cz_mount_info_t *out);
/* Truncate / extend an open (writable) file to size bytes. */
int  cz_ftruncate(cz_file_t *f, u64 size);
/* mkdir -p: create every missing component (ok if it already exists). */
int  cz_mkdir_p(const char *path);
/* Format a block device (whole device, no partition table) with FAT
 * (FAT12/16/32 picked by size, exFAT for > 32 GiB).  Must not be mounted. */
int  cz_format(const char *blockdev, const char *label);
/* Flush every open file that is writable (data, FAT, directory entry) and
 * sync the mounted block devices, without closing or unmounting anything
 * (shutdown, low battery, before a risky operation).  0 or first error. */
int  cz_vfs_sync_all(void);
