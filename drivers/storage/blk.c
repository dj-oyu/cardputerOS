/* Block layer: registers the whole-disk device and its MBR primary
 * partitions ("sd0p1".."sd0p4") as HAL block devices.  A card formatted
 * without a partition table ("superfloppy") only gets the disk device.
 * Re-publishing (after cz_sd_reinit) updates the existing devices in place
 * because the HAL has no unregister.  (owner: drivers/storage)             */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <string.h>
#include <stdio.h>
#include "sd_priv.h"

#define MAX_PARTS 4

typedef struct {
    cz_blockdev_t dev;
    char name[16];
    cz_blockdev_t *parent;
    u64 start;
    u8 type;
    bool registered;
} part_t;

static part_t parts[MAX_PARTS];
static cz_blockdev_t *published_disk;

static int part_read(cz_blockdev_t *d, u64 lba, u32 count, void *buf)
{
    part_t *p = d->priv;
    if (!d->num_blocks || lba + count > d->num_blocks || lba + count < lba)
        return d->num_blocks ? -CZ_EINVAL : -CZ_ENODEV;
    return p->parent->read(p->parent, p->start + lba, count, buf);
}

static int part_write(cz_blockdev_t *d, u64 lba, u32 count, const void *buf)
{
    part_t *p = d->priv;
    if (!d->num_blocks || lba + count > d->num_blocks || lba + count < lba)
        return d->num_blocks ? -CZ_EINVAL : -CZ_ENODEV;
    return p->parent->write(p->parent, p->start + lba, count, buf);
}

static int part_sync(cz_blockdev_t *d)
{
    part_t *p = d->priv;
    return p->parent->sync ? p->parent->sync(p->parent) : 0;
}

static u32 le32(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }

/* A FAT/exFAT boot sector in LBA 0 means "no partition table". */
static bool is_vbr(const u8 *s)
{
    if (memcmp(s + 3, "EXFAT   ", 8) == 0)
        return true;
    if (!(s[0] == 0xEB || s[0] == 0xE9))
        return false;
    u16 bps = s[11] | (s[12] << 8);
    if (bps != 512 && bps != 1024 && bps != 2048 && bps != 4096)
        return false;
    return memcmp(s + 54, "FAT", 3) == 0 || memcmp(s + 82, "FAT32", 5) == 0 ||
           (s[13] && !(s[13] & (s[13] - 1)) && s[16] >= 1 && s[16] <= 2);
}

int sd_blk_publish(cz_blockdev_t *disk)
{
    if (published_disk != disk) {
        int r = cz_blockdev_register(disk);
        if (r)
            return r;
        published_disk = disk;
    }
    for (int i = 0; i < MAX_PARTS; i++)
        parts[i].dev.num_blocks = 0;            /* hide stale partitions */

    u8 *s = cz_memalign(64, 512);
    if (!s)
        return -CZ_ENOMEM;
    int r = disk->read(disk, 0, 1, s);
    if (r) {
        CZ_LOGW("blk", "%s: cannot read MBR (%d)", disk->name, r);
        cz_free(s);
        return r;
    }
    int found = 0;
    if (s[510] != 0x55 || s[511] != 0xAA) {
        CZ_LOGI("blk", "%s: no partition table", disk->name);
    } else if (is_vbr(s)) {
        CZ_LOGI("blk", "%s: unpartitioned (superfloppy) filesystem", disk->name);
    } else {
        for (int i = 0; i < MAX_PARTS; i++) {
            const u8 *e = s + 446 + 16 * i;
            u8 type = e[4];
            u64 start = le32(e + 8), count = le32(e + 12);
            if (!type || !count)
                continue;
            if (type == 0xEE) {
                CZ_LOGW("blk", "%s: GPT partition table not supported", disk->name);
                continue;
            }
            if (type == 0x05 || type == 0x0F || type == 0x85)
                continue;                        /* extended: not supported */
            if (start >= disk->num_blocks)
                continue;
            if (start + count > disk->num_blocks)
                count = disk->num_blocks - start;
            part_t *p = &parts[i];
            snprintf(p->name, sizeof(p->name), "%sp%d", disk->name, i + 1);
            p->parent = disk;
            p->start = start;
            p->type = type;
            p->dev.name = p->name;
            p->dev.block_size = 512;
            p->dev.read = part_read;
            p->dev.write = part_write;
            p->dev.sync = part_sync;
            p->dev.priv = p;
            p->dev.num_blocks = count;
            found++;
            if (!p->registered) {
                int rr = cz_blockdev_register(&p->dev);
                if (rr) {
                    CZ_LOGW("blk", "%s: cannot register (%d)", p->name, rr);
                    p->dev.num_blocks = 0;
                    continue;
                }
                p->registered = true;
            }
            CZ_LOGI("blk", "%s: type %02x start %llu size %llu MiB", p->name, type,
                    (unsigned long long)start, (unsigned long long)(count >> 11));
        }
    }
    cz_free(s);
    return found;
}
