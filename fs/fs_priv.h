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

/* settings.c */
int  cz__settings_load(void);
void cz__settings_start(void);

/* vfs.c */
void cz__vfs_lock(void);
void cz__vfs_unlock(void);
