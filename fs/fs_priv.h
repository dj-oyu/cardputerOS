/* fs/ internal declarations. (owner: fs/) */
#pragma once
#include <cz/types.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include <cz/fs_backend.h>

/* fs_fat.c */
int  cz__fat_mount(const char *mountpoint, cz_blockdev_t *dev);
int  cz__fat_format(cz_blockdev_t *dev, const char *label);

/* ramfs.c */
#define CZ_RAMFS_DEFAULT_MAX (32u * 1024 * 1024)
int  cz__ramfs_mount(const char *mountpoint, size_t max_bytes);

u32  cz__fat_serial(const char *mountpoint);     /* volume serial number, 0 unknown */

/* media.c: the removable SD card */
bool cz__is_sd_path(const char *norm);
void cz__media_start(void);
int  cz__media_access(void);                     /* something wants /sd: 0 = mounted now */
int  cz__media_mount(cz_blockdev_t *hint);       /* cz_mount("/sd", "sd0...") */

/* settings.c */
int  cz__settings_load(void);
/* /sd was mounted: loads what changed on the settings' own card (or the first
 * card there is), and saves what waits.  false: another card, left alone. */
bool cz__settings_mounted(void);
void cz__settings_start(void);

/* vfs.c */
void cz__vfs_lock(void);
void cz__vfs_unlock(void);
