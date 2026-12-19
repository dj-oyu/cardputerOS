/* Filesystem bring-up at CZ_INIT_FS: RAM fs at /tmp, the SD card's FAT
 * partition at /sd (first mountable of sd0p1..sd0p3, else the whole card),
 * then the settings store.  No card: log and continue (RAM only).
 * (owner: fs/)                                                              */
#include <cz/kernel.h>
#include <cz/hal.h>
#include <cz/vfs.h>
#include "fs_priv.h"

static int fs_init(void)
{
    int r = cz__ramfs_mount("/tmp", CZ_RAMFS_DEFAULT_MAX);
    if (r)
        CZ_LOGW("fs", "cannot mount /tmp: %d", r);

    static const char *const cands[] = { "sd0p1", "sd0p2", "sd0p3", "sd0" };
    r = -CZ_ENODEV;
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(cands) && r; i++) {
        cz_blockdev_t *d = cz_blockdev_find(cands[i]);
        if (d && d->num_blocks)
            r = cz_mount("/sd", cands[i]);
    }
    if (r)
        CZ_LOGW("fs", "no SD card filesystem mounted (%d): settings are RAM only", r);
    else
        cz__settings_load();
    cz__settings_start();
    return 0;
}
CZ_INIT(fs_init, CZ_INIT_FS);
