/* Filesystem bring-up at CZ_INIT_FS: RAM fs at /tmp, the SD card at /sd (which
 * partition: fs/media.c), then the settings store.  No card: log and continue
 * (RAM only).  (owner: fs/)                                                 */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include "fs_priv.h"

static int fs_init(void)
{
    int r = cz__ramfs_mount("/tmp", CZ_RAMFS_DEFAULT_MAX);
    if (r)
        CZ_LOGW("fs", "cannot mount /tmp: %d", r);

    cz_blockdev_t *d = cz_blockdev_find("sd0");
    r = d ? cz_mount("/sd", "sd0") : -CZ_ENODEV;
    if (r)
        CZ_LOGW("fs", "no SD card filesystem mounted (%d): settings are RAM only", r);
    else
        cz__settings_load();
    cz__settings_start();
    cz__media_start();
    return 0;
}
CZ_INIT(fs_init, CZ_INIT_FS);
