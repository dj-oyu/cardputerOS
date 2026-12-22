#ifdef CZ_CZGIT
/* SQLite VFS for the CardputerOS VFS.
 *
 * Single-process, single-writer VFS: no shared memory, mmap, WAL, or OS locks.
 * Every sync is a full FatFs sync. syncDir uses cz_vfs_sync_all(), which also
 * syncs the underlying block device; SD-controller cache behaviour remains a
 * media property and is not claimed as an SQLite device characteristic.
 */
#include <cz/crypto.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <sqlite3.h>
#ifdef CZ_CZGITFS
#include "store.h"
extern int cz__sync_sd(void);
czgit_io_t czgit_io;
#define sync_storage cz__sync_sd
#else
#define sync_storage cz_vfs_sync_all
#endif
#include <stdio.h>
#include <string.h>

#define CZSQLITE_MAX_OPEN 16

typedef struct {
    sqlite3_file base;
    cz_file_t *file;
    char path[CZ_PATH_MAX];
    int slot;
    int lock_level;
    bool delete_on_close;
    /* Only the sequential rollback journal is buffered. Main database
     * pages are never delayed across a journal barrier. */
    unsigned char *journal;
#ifdef CZ_CZGITFS
    u64 *written;
#endif
    int pending;
    sqlite3_int64 start;
} czsqlite_file_t;

static czsqlite_file_t *czsqlite_open[CZSQLITE_MAX_OPEN];
static char czsqlite_last_error[192];
static u32 czsqlite_temp_counter;

static void czsqlite_error(const char *op, const char *path, int err)
{
    snprintf(czsqlite_last_error, sizeof(czsqlite_last_error),
             "%s %s: CardputerOS error %d", op, path ? path : "", err);
}

static int czsqlite_find_slot(void)
{
    for (int i = 0; i < CZSQLITE_MAX_OPEN; i++)
        if (!czsqlite_open[i])
            return i;
    return -1;
}

#define JOURNAL_BATCH 16384
static int czsqlite_flush(czsqlite_file_t *f);

static int czsqlite_close(sqlite3_file *base)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    int rc = czsqlite_flush(f);
    sqlite3_free(f->journal);
    f->journal = NULL;

    if (f->slot >= 0 && f->slot < CZSQLITE_MAX_OPEN)
        czsqlite_open[f->slot] = NULL;
    if (f->file) {
        int r = cz_close(f->file);
        f->file = NULL;
        if (r < 0) {
            czsqlite_error("close", f->path, r);
            rc = SQLITE_IOERR_CLOSE;
        }
    }
    if (f->delete_on_close) {
        int r = cz_unlink(f->path);
        if (r < 0 && r != -CZ_ENOENT && rc == SQLITE_OK) {
            czsqlite_error("delete-on-close", f->path, r);
            rc = SQLITE_IOERR_DELETE;
        }
        r = sync_storage();
        if (r < 0 && rc == SQLITE_OK) {
            czsqlite_error("sync directory", f->path, r);
            rc = SQLITE_IOERR_DIR_FSYNC;
        }
    }
    f->slot = -1;
    return rc;
}

static int czsqlite_read(sqlite3_file *base, void *buf, int amount,
                         sqlite3_int64 offset)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    if (amount < 0 || offset < 0)
        return SQLITE_IOERR_READ;
    int rc = czsqlite_flush(f);
    if (rc) return rc;
    i64 size = cz_fsize(f->file);
    if (size < 0) {
        czsqlite_error("file size for read", f->path, (int)size);
        return SQLITE_IOERR_READ;
    }
    /* FatFs f_lseek() extends a writable file when seeking past EOF. A read
     * must never grow the database, so clamp it to the current EOF first. */
    int request = amount;
    if (offset >= size) {
        memset(buf, 0, (size_t)amount);
        return amount ? SQLITE_IOERR_SHORT_READ : SQLITE_OK;
    }
    if (size - offset < amount)
        request = (int)(size - offset);
    i64 pos = cz_seek(f->file, offset, CZ_SEEK_SET);
    if (pos < 0) {
        czsqlite_error("seek for read", f->path, (int)pos);
        return SQLITE_IOERR_READ;
    }
    ssize_t got = cz_read(f->file, buf, (size_t)request);
    if (got < 0) {
        czsqlite_error("read", f->path, (int)got);
        return SQLITE_IOERR_READ;
    }
    if (got < amount) {
        /* SQLite requires this even when returning a short-read error. */
        memset((char *)buf + got, 0, (size_t)(amount - got));
        return SQLITE_IOERR_SHORT_READ;
    }
    return SQLITE_OK;
}

static int czsqlite_write_direct(sqlite3_file *base, const void *buf, int amount,
                          sqlite3_int64 offset)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    if (amount < 0 || offset < 0)
        return SQLITE_IOERR_WRITE;
    i64 pos = cz_seek(f->file, offset, CZ_SEEK_SET);
    if (pos < 0) {
        czsqlite_error("seek for write", f->path, (int)pos);
        return SQLITE_IOERR_WRITE;
    }
    int done = 0;
    while (done < amount) {
        ssize_t put = cz_write(f->file, (const char *)buf + done,
                               (size_t)(amount - done));
        if (put <= 0) {
            int err = put < 0 ? (int)put : -CZ_EIO;
            czsqlite_error("write", f->path, err);
            return err == -CZ_ENOSPC ? SQLITE_FULL : SQLITE_IOERR_WRITE;
        }
#ifdef CZ_CZGITFS
        if (f->written) *f->written += put;
#endif
        done += (int)put;
    }
    return SQLITE_OK;
}

static int czsqlite_flush(czsqlite_file_t *f)
{
    if (!f->pending) return SQLITE_OK;
    int amount = f->pending;
    f->pending = 0;
    return czsqlite_write_direct(&f->base, f->journal, amount, f->start);
}

static int czsqlite_write(sqlite3_file *base, const void *buf, int amount,
                          sqlite3_int64 offset)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    if (!f->journal) return czsqlite_write_direct(base, buf, amount, offset);
    if (amount < 0 || offset < 0) return SQLITE_IOERR_WRITE;
    if (f->pending && (offset != f->start + f->pending || amount > JOURNAL_BATCH - f->pending)) {
        int rc = czsqlite_flush(f);
        if (rc) return rc;
    }
    if (amount >= JOURNAL_BATCH) return czsqlite_write_direct(base, buf, amount, offset);
    if (!f->pending) f->start = offset;
    memcpy(f->journal + f->pending, buf, amount);
    f->pending += amount;
    return SQLITE_OK;
}

static int czsqlite_truncate(sqlite3_file *base, sqlite3_int64 size)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    if (size < 0)
        return SQLITE_IOERR_TRUNCATE;
    int rc = czsqlite_flush(f);
    if (rc) return rc;
    int r = cz_ftruncate(f->file, (u64)size);
#ifdef CZ_CZGITFS
    if (!r && f->written == &czgit_io.journal) czgit_io.truncates++;
#endif
    if (r < 0) {
        czsqlite_error("truncate", f->path, r);
        return r == -CZ_ENOSPC ? SQLITE_FULL : SQLITE_IOERR_TRUNCATE;
    }
    return SQLITE_OK;
}

static int czsqlite_sync(sqlite3_file *base, int flags)
{
    (void)flags;                 /* NORMAL and FULL both mean a full sync. */
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    int rc = czsqlite_flush(f);
    if (rc) return rc;
    int r = cz_fsync(f->file);
#ifdef CZ_CZGITFS
    if (!r && f->written) czgit_io.syncs++;
#endif
    if (r < 0) {
        czsqlite_error("sync", f->path, r);
        return SQLITE_IOERR_FSYNC;
    }
    return SQLITE_OK;
}

static int czsqlite_file_size(sqlite3_file *base, sqlite3_int64 *size)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    int rc = czsqlite_flush(f);
    if (rc) return rc;
    i64 r = cz_fsize(f->file);
    if (r < 0) {
        czsqlite_error("file size", f->path, (int)r);
        return SQLITE_IOERR_FSTAT;
    }
    *size = r;
    return SQLITE_OK;
}

static int czsqlite_lock(sqlite3_file *base, int level)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    if (level > f->lock_level)
        f->lock_level = level;
    return SQLITE_OK;
}

static int czsqlite_unlock(sqlite3_file *base, int level)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    f->lock_level = level;
    return SQLITE_OK;
}

static int czsqlite_reserved_lock(sqlite3_file *base, int *reserved)
{
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    *reserved = f->lock_level >= SQLITE_LOCK_RESERVED;
    return SQLITE_OK;
}

static int czsqlite_file_control(sqlite3_file *base, int op, void *arg)
{
    (void)base;
    (void)op;
    (void)arg;
    return SQLITE_NOTFOUND;
}

static int czsqlite_sector_size(sqlite3_file *base)
{
    (void)base;
    return 512;
}

static int czsqlite_device_characteristics(sqlite3_file *base)
{
    (void)base;
    return 0;       /* No atomic-write, safe-append, or ordering guarantees. */
}

static const sqlite3_io_methods czsqlite_io = {
    .iVersion = 1,
    .xClose = czsqlite_close,
    .xRead = czsqlite_read,
    .xWrite = czsqlite_write,
    .xTruncate = czsqlite_truncate,
    .xSync = czsqlite_sync,
    .xFileSize = czsqlite_file_size,
    .xLock = czsqlite_lock,
    .xUnlock = czsqlite_unlock,
    .xCheckReservedLock = czsqlite_reserved_lock,
    .xFileControl = czsqlite_file_control,
    .xSectorSize = czsqlite_sector_size,
    .xDeviceCharacteristics = czsqlite_device_characteristics,
};

static int czsqlite_open_file(sqlite3_vfs *vfs, sqlite3_filename name,
                              sqlite3_file *base, int flags, int *out_flags)
{
    (void)vfs;
    czsqlite_file_t *f = (czsqlite_file_t *)base;
    memset(f, 0, sizeof(*f));
    f->slot = -1;

    if (name) {
        if (cz_path_join(f->path, sizeof(f->path), "/", name) < 0) {
            czsqlite_error("normalise path", name, -CZ_EINVAL);
            return SQLITE_CANTOPEN;
        }
    } else {
        u32 id = ++czsqlite_temp_counter;
        /* VACUUM uses a file-backed temporary database. Do not allocate a
         * second repository on the RAM disk or reuse a stale temp file. */
        bool sd=(flags & SQLITE_OPEN_TEMP_DB)!=0;
        snprintf(f->path,sizeof f->path,"%s/czsqlite-%llu-%lu.tmp",sd?"/sd":"/tmp",
                 (unsigned long long)cz_time_us(),(unsigned long)id);
        flags |= SQLITE_OPEN_EXCLUSIVE;
        flags |= SQLITE_OPEN_DELETEONCLOSE | SQLITE_OPEN_CREATE |
                 SQLITE_OPEN_READWRITE;
        flags &= ~SQLITE_OPEN_READONLY;
    }

    for (int i = 0; i < CZSQLITE_MAX_OPEN; i++) {
        if (czsqlite_open[i] && strcmp(czsqlite_open[i]->path, f->path) == 0) {
            czsqlite_error("duplicate open", f->path, -CZ_EBUSY);
            return SQLITE_CANTOPEN;
        }
    }
    int slot = czsqlite_find_slot();
    if (slot < 0) {
        czsqlite_error("open slot", f->path, -CZ_EBUSY);
        return SQLITE_CANTOPEN;
    }

    int czflags = (flags & SQLITE_OPEN_READWRITE) ? CZ_O_RDWR : CZ_O_RDONLY;
    if (flags & SQLITE_OPEN_CREATE)
        czflags |= CZ_O_CREAT;
    if (flags & SQLITE_OPEN_EXCLUSIVE)
        czflags |= CZ_O_EXCL;
    int r = cz_open(f->path, czflags, &f->file);
    if (r < 0) {
        czsqlite_error("open", f->path, r);
        return r == -CZ_ENOMEM ? SQLITE_NOMEM : SQLITE_CANTOPEN;
    }
#ifdef CZ_CZGITFS
    if (flags & SQLITE_OPEN_MAIN_DB) f->written = &czgit_io.db;
    if (flags & SQLITE_OPEN_MAIN_JOURNAL) f->written = &czgit_io.journal;
    if ((flags & SQLITE_OPEN_MAIN_JOURNAL) && (flags & SQLITE_OPEN_READWRITE))
        f->journal = sqlite3_malloc(JOURNAL_BATCH); /* allocation failure uses direct writes */
#endif
    f->slot = slot;
    f->delete_on_close = (flags & SQLITE_OPEN_DELETEONCLOSE) != 0;
    f->base.pMethods = &czsqlite_io;
    czsqlite_open[slot] = f;
    if (out_flags)
        *out_flags = flags;
    return SQLITE_OK;
}

static int czsqlite_delete(sqlite3_vfs *vfs, const char *name, int sync_dir)
{
    (void)vfs;
    int r = cz_unlink(name);
    if (r < 0) {
        czsqlite_error("delete", name, r);
        return r == -CZ_ENOENT ? SQLITE_IOERR_DELETE_NOENT : SQLITE_IOERR_DELETE;
    }
    if (sync_dir) {
        r = sync_storage();
        if (r < 0) {
            czsqlite_error("sync directory", name, r);
            return SQLITE_IOERR_DIR_FSYNC;
        }
    }
    return SQLITE_OK;
}

static int czsqlite_access(sqlite3_vfs *vfs, const char *name, int flags,
                           int *result)
{
    (void)vfs;
    (void)flags;       /* FAT has no separate read/write permission bits. */
    cz_stat_t st;
    *result = cz_stat(name, &st) == 0;
    return SQLITE_OK;
}

static int czsqlite_full_pathname(sqlite3_vfs *vfs, const char *name,
                                  int out_size, char *out)
{
    (void)vfs;
    if (!name || !out || out_size <= 0)
        return SQLITE_CANTOPEN;
    int r = cz_path_join(out, (size_t)out_size, "/", name);
    if (r < 0) {
        czsqlite_error("full pathname", name, r);
        return SQLITE_CANTOPEN;
    }
    return SQLITE_OK;
}

static void *czsqlite_dl_open(sqlite3_vfs *vfs, const char *name)
{
    (void)vfs;
    (void)name;
    return NULL;
}

static void czsqlite_dl_error(sqlite3_vfs *vfs, int size, char *message)
{
    (void)vfs;
    if (size > 0)
        strlcpy(message, "loadable extensions are disabled", (size_t)size);
}

static void (*czsqlite_dl_sym(sqlite3_vfs *vfs, void *handle,
                              const char *symbol))(void)
{
    (void)vfs;
    (void)handle;
    (void)symbol;
    return NULL;
}

static void czsqlite_dl_close(sqlite3_vfs *vfs, void *handle)
{
    (void)vfs;
    (void)handle;
}

static int czsqlite_randomness(sqlite3_vfs *vfs, int size, char *out)
{
    (void)vfs;
    if (size > 0)
        cz_random_bytes(out, (size_t)size);
    return size;
}

static int czsqlite_sleep(sqlite3_vfs *vfs, int microseconds)
{
    (void)vfs;
    if (microseconds > 0)
        cz_sleep_ms(((u32)microseconds + 999u) / 1000u);
    return microseconds;
}

static int czsqlite_current_time_i64(sqlite3_vfs *vfs, sqlite3_int64 *out)
{
    (void)vfs;
    i64 unix_seconds = 0;       /* Valid fixed fallback when RTC is unset. */
    (void)cz_rtc_get(&unix_seconds);
    *out = 24405875LL * 8640000LL + unix_seconds * 1000LL;
    return SQLITE_OK;
}

static int czsqlite_current_time(sqlite3_vfs *vfs, double *out)
{
    sqlite3_int64 milliseconds;
    int rc = czsqlite_current_time_i64(vfs, &milliseconds);
    *out = (double)milliseconds / 86400000.0;
    return rc;
}

static int czsqlite_get_last_error(sqlite3_vfs *vfs, int size, char *out)
{
    (void)vfs;
    if (size > 0)
        strlcpy(out, czsqlite_last_error, (size_t)size);
    return (int)strlen(czsqlite_last_error);
}

static sqlite3_vfs czsqlite_vfs = {
    .iVersion = 1,
    .szOsFile = sizeof(czsqlite_file_t),
    .mxPathname = CZ_PATH_MAX,
    .zName = "cardputer",
    .xOpen = czsqlite_open_file,
    .xDelete = czsqlite_delete,
    .xAccess = czsqlite_access,
    .xFullPathname = czsqlite_full_pathname,
    .xDlOpen = czsqlite_dl_open,
    .xDlError = czsqlite_dl_error,
    .xDlSym = czsqlite_dl_sym,
    .xDlClose = czsqlite_dl_close,
    .xRandomness = czsqlite_randomness,
    .xSleep = czsqlite_sleep,
    .xCurrentTime = czsqlite_current_time,
    .xGetLastError = czsqlite_get_last_error,
    .xCurrentTimeInt64 = czsqlite_current_time_i64,
};

int sqlite3_os_init(void)
{
    return sqlite3_vfs_register(&czsqlite_vfs, 1);
}

int sqlite3_os_end(void)
{
    return SQLITE_OK;
}

#endif
