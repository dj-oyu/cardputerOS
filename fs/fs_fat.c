/* FatFs backend of the VFS + FatFs disk I/O glue to cz_blockdev.
 * Volumes "0:".."3:" map 1:1 to block devices (partitions are separate
 * block devices, FF_MULTI_PARTITION = 0).  Every call happens with the VFS
 * mutex held (FatFs is configured non-reentrant).  (owner: fs/)            */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/fs_backend.h>
#include <cz/fs_sd.h>
#include <cz/services.h>
#include <string.h>
#include <stdio.h>
#include "ff.h"
#include "diskio.h"
#include "fs_priv.h"

typedef struct {
    FATFS fs;                       /* first: FatFs keeps a pointer to it */
    cz_blockdev_t *dev;
    int vol;
    char drv[4];                    /* "0:" */
    char mp[32];
    bool removable;                 /* on the SD card */
    u32 gen;                        /* cz_sd_media_gen() when it was mounted */
    u32 serial;
} fat_vol_t;

typedef struct {
    FIL fil;
    fat_vol_t *v;
    char path[];
} fat_file_t;

typedef struct {
    DIR dir;
    FILINFO fno;
} fat_dir_t;

static cz_blockdev_t *vol_dev[FF_VOLUMES];
#ifdef CZ_CZGITFS
/* With FF_FS_TINY=0 FatFs writes directory, FAT and FSInfo updates from
 * its volume window. File payloads use separate buffers. VFS lock held. */
static const BYTE *sd_window;
static u64 metadata_sectors;
u64 cz__fat_metadata_sectors(void) { return metadata_sectors; }
#endif
static fat_vol_t *vol_of[FF_VOLUMES];

/* The device of a volume, unless its card was exchanged: nothing FatFs still
 * has in mind for the old card may be written to the new one. */
static cz_blockdev_t *dev_of(BYTE pdrv)
{
    if (pdrv >= FF_VOLUMES || !vol_dev[pdrv])
        return NULL;
    const fat_vol_t *v = vol_of[pdrv];
    return v && v->removable && v->gen != cz_sd_media_gen() ? NULL : vol_dev[pdrv];
}

/* ---------------------------------------------------------------- disk I/O */
DSTATUS disk_status(BYTE pdrv)
{
    return dev_of(pdrv) ? 0 : STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    return disk_status(pdrv);
}

static DRESULT to_dres(int r)
{
    if (r == 0)
        return RES_OK;
    if (r == -CZ_ENODEV)
        return RES_NOTRDY;
    if (r == -CZ_EINVAL)
        return RES_PARERR;
    return RES_ERROR;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    cz_blockdev_t *d = dev_of(pdrv);
    if (!d)
        return RES_NOTRDY;
    return to_dres(d->read(d, sector, count, buff));
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    cz_blockdev_t *d = dev_of(pdrv);
    if (!d)
        return RES_NOTRDY;
    if (!d->write)
        return RES_WRPRT;
    int rc = d->write(d, sector, count, buff);
#ifdef CZ_CZGITFS
    if (!rc && buff == sd_window)
        metadata_sectors += count;
#endif
    return to_dres(rc);
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    cz_blockdev_t *d = dev_of(pdrv);
    if (!d)
        return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:
        return to_dres(d->sync ? d->sync(d) : 0);
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = (LBA_t)d->num_blocks;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = 512;
        return RES_OK;
    case GET_BLOCK_SIZE:
        /* erase block in sectors: used by f_mkfs to align the data area */
        *(DWORD *)buff = d->num_blocks >= (1u << 17) ? 128 : 1;
        return RES_OK;
    case CTRL_TRIM:
        return RES_OK;
    default:
        return RES_PARERR;
    }
}

/* FAT timestamps are local time (what a PC shows); CardputerOS keeps UTC,
 * so convert with the configured offset (Settings > Date & time).
 * cz_setting_get is a lock-free table lookup: safe under the FatFs lock. */
static i64 fat_tz_seconds(void)
{
    int m = cz_setting_get_int("time.tz_offset_min", cz_setting_get_int("time.tz_min", 0));
    return (m >= -14 * 60 && m <= 14 * 60) ? (i64)m * 60 : 0;
}

static void civil_from_days(i64 z, int *y, int *m, int *d)
{
    z += 719468;
    i64 era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 yy = (i64)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*m <= 2));
}

static i64 days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (i64)doe - 719468;
}

DWORD get_fattime(void)
{
    i64 t = cz_wallclock();
    if (t < 946684800)                 /* clock not set: 2025-01-01 00:00 */
        t = 1735689600;
    else
        t += fat_tz_seconds();
    int y, mo, d;
    civil_from_days(t / 86400, &y, &mo, &d);
    int s = (int)(t % 86400);
    if (y > 2107)
        y = 2107;
    return ((DWORD)(y - 1980) << 25) | ((DWORD)mo << 21) | ((DWORD)d << 16) |
           ((DWORD)(s / 3600) << 11) | ((DWORD)((s / 60) % 60) << 5) | (DWORD)((s % 60) / 2);
}

static i64 fat_to_unix(WORD fdate, WORD ftime)
{
    if (!fdate)
        return 0;
    int y = 1980 + (fdate >> 9), m = (fdate >> 5) & 15, d = fdate & 31;
    if (m < 1 || m > 12 || d < 1)
        return 0;
    return days_from_civil(y, m, d) * 86400 + (ftime >> 11) * 3600 + ((ftime >> 5) & 63) * 60 +
           (ftime & 31) * 2 - fat_tz_seconds();
}

/* ---------------------------------------------------------------- helpers */
static int fr_err(FRESULT fr)
{
    switch (fr) {
    case FR_OK: return 0;
    case FR_NO_FILE:
    case FR_NO_PATH: return -CZ_ENOENT;
    case FR_INVALID_NAME:
    case FR_INVALID_OBJECT:
    case FR_INVALID_PARAMETER: return -CZ_EINVAL;
    case FR_DENIED:
    case FR_WRITE_PROTECTED: return -CZ_EPERM;
    case FR_EXIST: return -CZ_EEXIST;
    case FR_NOT_READY:
    case FR_INVALID_DRIVE:
    case FR_NOT_ENABLED:
    case FR_NO_FILESYSTEM: return -CZ_ENODEV;
    case FR_TIMEOUT: return -CZ_ETIMEDOUT;
    case FR_LOCKED:
    case FR_TOO_MANY_OPEN_FILES: return -CZ_EBUSY;
    case FR_NOT_ENOUGH_CORE: return -CZ_ENOMEM;
    default: return -CZ_EIO;
    }
}

/* "0:" + rel ("/a/b") */
static int fpath(const fat_vol_t *v, const char *rel, char *out, size_t outlen)
{
    int n = snprintf(out, outlen, "%s%s", v->drv, rel);
    return (n < 0 || (size_t)n >= outlen) ? -CZ_EINVAL : 0;
}
#define FPATH_MAX (CZ_PATH_MAX + 4)

/* ---------------------------------------------------------------- file ops */
static int fat_open(void *fs, const char *rel, int flags, void **fh)
{
    fat_vol_t *v = fs;
    char p[FPATH_MAX];
    int r = fpath(v, rel, p, sizeof(p));
    if (r)
        return r;
    BYTE mode;
    switch (flags & 3) {
    case CZ_O_RDONLY: mode = FA_READ; break;
    case CZ_O_WRONLY: mode = FA_WRITE; break;
    default: mode = FA_READ | FA_WRITE; break;
    }
    if (flags & CZ_O_CREAT) {
        if (flags & CZ_O_EXCL)
            mode |= FA_CREATE_NEW;
        else if (flags & CZ_O_TRUNC)
            mode |= FA_CREATE_ALWAYS;
        else
            mode |= FA_OPEN_ALWAYS;
    } else {
        mode |= FA_OPEN_EXISTING;
    }
    size_t len = strlen(p) + 1;
    fat_file_t *f = cz_calloc(1, sizeof(*f) + len);
    if (!f)
        return -CZ_ENOMEM;
    f->v = v;
    memcpy(f->path, p, len);
    FRESULT fr = f_open(&f->fil, p, mode);
    if (fr == FR_OK && (flags & CZ_O_TRUNC) && !(flags & CZ_O_CREAT) && (mode & FA_WRITE))
        fr = f_truncate(&f->fil);
    if (fr != FR_OK) {
        r = fr_err(fr);
        if (fr == FR_NO_FILE || fr == FR_DENIED) {
            FILINFO fno;
            if (f_stat(p, &fno) == FR_OK && (fno.fattrib & AM_DIR))
                r = -CZ_EISDIR;
        }
        f_close(&f->fil);
        cz_free(f);
        return r;
    }
    *fh = f;
    return 0;
}

static ssize_t fat_read(void *fh, void *buf, size_t n)
{
    fat_file_t *f = fh;
    UINT got = 0;
    if (n > 0x7FFFFFFFu)
        n = 0x7FFFFFFFu;
    FRESULT fr = f_read(&f->fil, buf, (UINT)n, &got);
    return fr == FR_OK ? (ssize_t)got : fr_err(fr);
}

static ssize_t fat_write(void *fh, const void *buf, size_t n)
{
    fat_file_t *f = fh;
    UINT put = 0;
    if (n > 0x7FFFFFFFu)
        n = 0x7FFFFFFFu;
    FRESULT fr = f_write(&f->fil, buf, (UINT)n, &put);
    if (fr != FR_OK)
        return fr_err(fr);
    if (put == 0 && n)
        return -CZ_ENOSPC;            /* volume full */
    return (ssize_t)put;
}

static i64 fat_seek(void *fh, u64 pos)
{
    fat_file_t *f = fh;
    if (pos > 0xFFFFFFFFull && f->v->fs.fs_type != FS_EXFAT)
        return -CZ_EINVAL;
    FRESULT fr = f_lseek(&f->fil, (FSIZE_t)pos);
    return fr == FR_OK ? (i64)f_tell(&f->fil) : fr_err(fr);
}

static i64 fat_tell(void *fh) { return (i64)f_tell(&((fat_file_t *)fh)->fil); }
static i64 fat_size(void *fh) { return (i64)f_size(&((fat_file_t *)fh)->fil); }

static int fat_fstat(void *fh, cz_stat_t *st)
{
    fat_file_t *f = fh;
    /* FF_FS_LOCK prevents replacement of an open file. The directory
     * supplies the last persisted timestamp, but its size can lag writes. */
    FILINFO info;
    FRESULT fr = f_stat(f->path, &info);
    if (fr != FR_OK) return fr_err(fr);
    *st = (cz_stat_t){.size = f_size(&f->fil), .mtime = fat_to_unix(info.fdate, info.ftime),
                      .change_tag = f->fil.obj.sclust};
    return 0;
}

static int fat_truncate(void *fh) { return fr_err(f_truncate(&((fat_file_t *)fh)->fil)); }
static int fat_sync(void *fh) { return fr_err(f_sync(&((fat_file_t *)fh)->fil)); }

static int fat_close(void *fh)
{
    fat_file_t *f = fh;
    FRESULT fr = f_close(&f->fil);
    cz_free(f);
    return fr_err(fr);
}

/* ---------------------------------------------------------------- directories */
static int fat_opendir(void *fs, const char *rel, void **dh)
{
    char p[FPATH_MAX];
    int r = fpath(fs, rel, p, sizeof(p));
    if (r)
        return r;
    fat_dir_t *d = cz_calloc(1, sizeof(*d));
    if (!d)
        return -CZ_ENOMEM;
    FRESULT fr = f_opendir(&d->dir, p);
    if (fr != FR_OK) {
        cz_free(d);
        if (fr == FR_NO_PATH) {            /* maybe a file */
            FILINFO fno;
            if (f_stat(p, &fno) == FR_OK && !(fno.fattrib & AM_DIR))
                return -CZ_ENOTDIR;
        }
        return fr_err(fr);
    }
    *dh = d;
    return 0;
}

static int fat_readdir(void *dh, cz_dirent_t *ent)
{
    fat_dir_t *d = dh;
    FRESULT fr = f_readdir(&d->dir, &d->fno);
    if (fr != FR_OK)
        return fr_err(fr);
    if (!d->fno.fname[0])
        return 0;
    memset(ent, 0, sizeof(*ent));
    strlcpy(ent->name, d->fno.fname, sizeof(ent->name));
    ent->is_dir = (d->fno.fattrib & AM_DIR) != 0;
    ent->size = ent->is_dir ? 0 : (u64)d->fno.fsize;
    return 1;
}

static int fat_closedir(void *dh)
{
    fat_dir_t *d = dh;
    FRESULT fr = f_closedir(&d->dir);
    cz_free(d);
    return fr_err(fr);
}

/* ---------------------------------------------------------------- namespace */
static int fat_stat(void *fs, const char *rel, cz_stat_t *st)
{
    memset(st, 0, sizeof(*st));
    if (strcmp(rel, "/") == 0) {
        st->is_dir = true;
        return 0;
    }
    char p[FPATH_MAX];
    int r = fpath(fs, rel, p, sizeof(p));
    if (r)
        return r;
    FILINFO fno;
    FRESULT fr = f_stat(p, &fno);
    if (fr != FR_OK)
        return fr_err(fr);
    st->is_dir = (fno.fattrib & AM_DIR) != 0;
    st->size = st->is_dir ? 0 : (u64)fno.fsize;
    st->mtime = fat_to_unix(fno.fdate, fno.ftime);
    return 0;
}

static int fat_mkdir(void *fs, const char *rel)
{
    char p[FPATH_MAX];
    int r = fpath(fs, rel, p, sizeof(p));
    return r ? r : fr_err(f_mkdir(p));
}

static int fat_unlink(void *fs, const char *rel)
{
    char p[FPATH_MAX];
    int r = fpath(fs, rel, p, sizeof(p));
    if (r)
        return r;
    FRESULT fr = f_unlink(p);
    if (fr == FR_DENIED) {
        FILINFO fno;
        if (f_stat(p, &fno) == FR_OK && (fno.fattrib & AM_DIR))
            return -CZ_EBUSY;              /* directory not empty */
    }
    return fr_err(fr);
}

static int fat_publish(void *fs, const char *stage, const char *dest);

static int fat_rename(void *fs, const char *from, const char *to)
{
    char p1[FPATH_MAX], p2[FPATH_MAX];
    int r = fpath(fs, from, p1, sizeof(p1));
    if (!r)
        r = fpath(fs, to, p2, sizeof(p2));
    if (r)
        return r;
    FRESULT fr = f_rename(p1, p2);
    if (fr == FR_EXIST) {
        /* POSIX semantics: replace an existing file (not a directory) */
        FILINFO a, b;
        if (f_stat(p1, &a) == FR_OK && f_stat(p2, &b) == FR_OK &&
            !(a.fattrib & AM_DIR) && !(b.fattrib & AM_DIR)) {
            return fat_publish(fs, from, to);
        }
    }
    return fr_err(fr);
}

/* Keep a recovery name until the staged file has taken its place. */
static int fat_publish(void *fs, const char *stage, const char *dest)
{
    char src[FPATH_MAX], dst[FPATH_MAX], bak[FPATH_MAX];
    int rc = fpath(fs, stage, src, sizeof(src));
    if (!rc) rc = fpath(fs, dest, dst, sizeof(dst));
    if (rc) return rc;
    FILINFO info;
    FRESULT fr = f_stat(dst, &info);
    if (fr == FR_NO_FILE) return fr_err(f_rename(src, dst));
    if (fr != FR_OK) return fr_err(fr);
    if (info.fattrib & (AM_DIR | AM_RDO)) return -CZ_EPERM;
    fr = FR_EXIST;
    for (unsigned i = 0; i < 128; ++i) {
        snprintf(bak, sizeof(bak), "%s/CZ%06u.BAK", ((fat_vol_t *)fs)->drv, i);
        if (f_stat(bak, &info) != FR_NO_FILE) continue;
        fr = f_rename(dst, bak);
        if (fr != FR_EXIST) break;
    }
    if (fr != FR_OK) return fr_err(fr);
    fr = f_rename(src, dst);
    if (fr != FR_OK) {
        if (f_rename(bak, dst) != FR_OK)
            CZ_LOGE("vfs", "restore failed, previous file at %s", bak);
        return fr_err(fr);
    }
    if (f_unlink(bak) != FR_OK)
        CZ_LOGW("vfs", "previous file retained at %s", bak);
    return 0;
}

static int fat_statfs(void *fs, cz_fsinfo_t *info)
{
    fat_vol_t *v = fs;
    DWORD nclst = 0;
    FATFS *pfs;
    FRESULT fr = f_getfree(v->drv, &nclst, &pfs);
    if (fr != FR_OK)
        return fr_err(fr);
    u64 csize = (u64)pfs->csize * 512;
    info->type = 0x4d44; /* MSDOS_SUPER_MAGIC */
    info->block_size = (u32)csize;
    info->total_bytes = (u64)(pfs->n_fatent - 2) * csize;
    info->free_bytes = (u64)nclst * csize;
    return 0;
}

/* Asked before every operation.  FatFs answers much from its buffers (the last
 * directory sector, a file's sector), so the card itself is asked now and then. */
static bool fat_gone(void *fs)
{
    const fat_vol_t *v = fs;
    if (!v->removable)
        return false;
    cz_sd_check(CZ_SD_TRUST_MS);
    return v->gen != cz_sd_media_gen();
}

/* The volume number is free again.  FatFs marks the object unmounted (fs_type
 * 0), so every later call on one of its files fails before any disk access. */
static void fat_detach(void *fs)
{
    fat_vol_t *v = fs;
    if (v->vol < 0)
        return;
    f_mount(NULL, v->drv, 0);
#ifdef CZ_CZGITFS
    if (sd_window == v->fs.win)
        sd_window = NULL;
#endif
    vol_dev[v->vol] = NULL;
    vol_of[v->vol] = NULL;
    v->vol = -1;
}

static int fat_unmount(void *fs)
{
    fat_detach(fs);
    cz_free(fs);
    return 0;
}

static int fat_label(void *fs, char *buf, size_t len)
{
    fat_vol_t *v = fs;
    char lbl[34];
    if (f_getlabel(v->drv, lbl, NULL) != FR_OK)
        lbl[0] = 0;
    strlcpy(buf, lbl, len);
    return 0;
}

static const char *fat_type(void *fs)
{
    switch (((fat_vol_t *)fs)->fs.fs_type) {
    case FS_FAT12: return "fat12";
    case FS_FAT16: return "fat16";
    case FS_FAT32: return "fat32";
    case FS_EXFAT: return "exfat";
    default: return "fat";
    }
}

static const cz_fs_ops_t fat_ops = {
    .name = "fat",
    .open = fat_open,
    .read = fat_read,
    .write = fat_write,
    .seek = fat_seek,
    .tell = fat_tell,
    .size = fat_size,
    .fstat = fat_fstat,
    .truncate = fat_truncate,
    .sync = fat_sync,
    .close = fat_close,
    .opendir = fat_opendir,
    .readdir = fat_readdir,
    .closedir = fat_closedir,
    .stat = fat_stat,
    .mkdir = fat_mkdir,
    .unlink = fat_unlink,
    .rename = fat_rename,
    .publish = fat_publish,
    .statfs = fat_statfs,
    .unmount = fat_unmount,
    .label = fat_label,
    .type = fat_type,
    .gone = fat_gone,
    .detach = fat_detach,
};

static int alloc_vol(cz_blockdev_t *dev)
{
    for (int i = 0; i < FF_VOLUMES; i++)
        if (vol_dev[i] == dev)
            return -CZ_EBUSY;
    for (int i = 0; i < FF_VOLUMES; i++)
        if (!vol_dev[i]) {
            vol_dev[i] = dev;
            return i;
        }
    return -CZ_ENOSPC;
}

int cz__fat_mount(const char *mountpoint, cz_blockdev_t *dev)
{
    cz__vfs_lock();
    int vol = alloc_vol(dev);
    if (vol < 0) {
        cz__vfs_unlock();
        return vol;
    }
    fat_vol_t *v = cz_memalign(64, sizeof(*v));
    if (!v) {
        vol_dev[vol] = NULL;
        cz__vfs_unlock();
        return -CZ_ENOMEM;
    }
    memset(v, 0, sizeof(*v));
    v->dev = dev;
    v->vol = vol;
    snprintf(v->drv, sizeof(v->drv), "%d:", vol);
    strlcpy(v->mp, mountpoint, sizeof(v->mp));
    v->removable = strncmp(dev->name, "sd0", 3) == 0;
    v->gen = cz_sd_media_gen();
    vol_of[vol] = v;
    FRESULT fr = f_mount(&v->fs, v->drv, 1);
    int r = fr_err(fr);
    if (r == 0) {
        DWORD sn = 0;
        if (f_getlabel(v->drv, NULL, &sn) == FR_OK)
            v->serial = sn;
        r = cz_mount_fs(mountpoint, &fat_ops, v, dev->name);
#ifdef CZ_CZGITFS
        if (!r && !strcmp(mountpoint, "/sd"))
            sd_window = v->fs.win;
#endif
    }
    if (r)
        fat_unmount(v);               /* FatFs keeps the object registered even if mounting failed */
    cz__vfs_unlock();
    return r;
}

u32 cz__fat_serial(const char *mountpoint)
{
    for (int i = 0; i < FF_VOLUMES; i++)
        if (vol_of[i] && !strcmp(vol_of[i]->mp, mountpoint))
            return vol_of[i]->serial;
    return 0;
}

int cz__fat_format(cz_blockdev_t *dev, const char *label)
{
    int vol = alloc_vol(dev);
    if (vol < 0)
        return vol;
    char drv[4];
    snprintf(drv, sizeof(drv), "%d:", vol);
    const size_t wsz = 32 * 1024;
    void *work = cz_malloc(wsz);
    int r = -CZ_ENOMEM;
    if (work) {
        MKFS_PARM opt = { .fmt = FM_ANY | FM_SFD, .n_fat = 2, .align = 0, .n_root = 0, .au_size = 0 };
        r = fr_err(f_mkfs(drv, &opt, work, (UINT)wsz));
        cz_free(work);
    }
    if (r == 0 && label && *label) {
        FATFS *tmp = cz_calloc(1, sizeof(FATFS));
        if (tmp) {
            if (f_mount(tmp, drv, 1) == FR_OK) {
                char l[40];
                snprintf(l, sizeof(l), "%s%s", drv, label);
                f_setlabel(l);
            }
            f_mount(NULL, drv, 0);
            cz_free(tmp);
        }
    }
    vol_dev[vol] = NULL;
    return r;
}
