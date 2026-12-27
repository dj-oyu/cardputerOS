/* Block layer: registers the whole-disk device and its partitions
 * ("sd0p<n>", from sd_part.c: GPT, MBR, logical) as HAL block devices.  A
 * card formatted without a partition table ("superfloppy") only gets the disk
 * device.  Publishing again (another card, a table the PC rewrote) replaces
 * the partitions; the structures are static, and whoever still has a file
 * system on an old one finds out from cz_sd_media_gen().
 * (owner: drivers/storage)                                                  */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/hal.h>
#include <cz/fs_sd.h>
#include <string.h>
#include <stdio.h>
#include "sd_priv.h"
#include "sd_part.h"

#define MAX_PARTS 5             /* the HAL holds 8 devices: leave some for others */

typedef struct {
    cz_blockdev_t dev;
    char name[16];
    cz_blockdev_t *parent;
    sd_part_t p;
    bool registered;
} part_t;

static part_t parts[MAX_PARTS];
static int nparts;
static sd_table_info_t tinfo;
static cz_blockdev_t *published_disk;

static int part_read(cz_blockdev_t *d, u64 lba, u32 count, void *buf)
{
    part_t *p = d->priv;
    if (!d->num_blocks || lba + count > d->num_blocks || lba + count < lba)
        return d->num_blocks ? -CZ_EINVAL : -CZ_ENODEV;
    return p->parent->read(p->parent, p->p.start + lba, count, buf);
}

static int part_write(cz_blockdev_t *d, u64 lba, u32 count, const void *buf)
{
    part_t *p = d->priv;
    if (!d->num_blocks || lba + count > d->num_blocks || lba + count < lba)
        return d->num_blocks ? -CZ_EINVAL : -CZ_ENODEV;
    return p->parent->write(p->parent, p->p.start + lba, count, buf);
}

static int part_sync(cz_blockdev_t *d)
{
    part_t *p = d->priv;
    return p->parent->sync ? p->parent->sync(p->parent) : 0;
}

static int disk_rd(void *ctx, u64 lba, u32 count, void *buf)
{
    cz_blockdev_t *d = ctx;
    return d->read(d, lba, count, buf);
}

void sd_blk_hide(void)
{
    for (int i = 0; i < MAX_PARTS; i++) {
        parts[i].dev.num_blocks = 0;
        if (parts[i].registered)
            cz_blockdev_unregister(&parts[i].dev);
        parts[i].registered = false;
    }
    nparts = 0;
    memset(&tinfo, 0, sizeof(tinfo));
}

bool sd_blk_inside(u64 lba, u32 count)
{
    for (int i = 0; i < nparts; i++)
        if (lba >= parts[i].p.start && lba + count <= parts[i].p.start + parts[i].p.count)
            return true;
    return false;
}

int cz_sd_partition(int idx, cz_sd_partition_t *o)
{
    if (idx < 0 || idx >= nparts)
        return -CZ_ENOENT;
    const part_t *p = &parts[idx];
    memset(o, 0, sizeof(*o));
    strlcpy(o->name, p->name, sizeof(o->name));
    o->esp = p->p.kind == SD_PART_ESP;
    o->fat_type = p->p.kind != SD_PART_OTHER;
    o->mbr_type = p->p.mbr_type;
    o->start = p->p.start;
    o->blocks = p->p.count;
    return 0;
}

const char *cz_sd_table_name(void)
{
    static const char *const names[] = { "none", "none (one file system)", "MBR", "GPT", "damaged GPT" };
    return tinfo.table == SD_TABLE_GPT && tinfo.gpt_backup ? "GPT (backup copy)" : names[tinfo.table];
}

int sd_blk_publish(cz_blockdev_t *disk, bool *changed)
{
    *changed = false;
    if (published_disk != disk) {
        int r = cz_blockdev_register(disk);
        if (r)
            return r;
        published_disk = disk;
    }
    u8 *work = cz_memalign(64, SD_PART_WORK);
    if (!work)
        return -CZ_ENOMEM;
    sd_part_t list[MAX_PARTS];
    sd_table_info_t ti;
    int n = sd_part_scan(disk_rd, disk, disk->num_blocks, list, MAX_PARTS, &ti, work);
    cz_free(work);
    if (n < 0) {
        CZ_LOGW("blk", "%s: cannot read the partition table (%d)", disk->name, n);
        *changed = nparts > 0;
        sd_blk_hide();
        return n;
    }
    bool same = n == nparts && ti.table == tinfo.table;
    for (int i = 0; same && i < n; i++)
        same = parts[i].p.num == list[i].num && parts[i].p.start == list[i].start &&
               parts[i].p.count == list[i].count;
    if (same && n) {
        tinfo = ti;
        return n;
    }
    *changed = true;
    sd_blk_hide();
    tinfo = ti;
    if (ti.note[0])
        CZ_LOGW("blk", "%s: %s", disk->name, ti.note);
    if (ti.table == SD_TABLE_BAD)
        CZ_LOGE("blk", "%s: both copies of the GPT are damaged: no partitions", disk->name);
    else
        CZ_LOGI("blk", "%s: partition table: %s", disk->name, cz_sd_table_name());
    if (ti.ignored)
        CZ_LOGW("blk", "%s: %d partition table entr%s left out", disk->name, ti.ignored, ti.ignored == 1 ? "y" : "ies");
    for (int i = 0; i < n; i++) {
        part_t *p = &parts[nparts];
        p->p = list[i];
        p->parent = disk;
        snprintf(p->name, sizeof(p->name), "%sp%u", disk->name, list[i].num);
        p->dev = (cz_blockdev_t){ .name = p->name, .block_size = 512, .num_blocks = list[i].count,
                                  .read = part_read, .write = part_write, .sync = part_sync, .priv = p };
        int r = cz_blockdev_register(&p->dev);
        if (r) {
            CZ_LOGW("blk", "%s: cannot register (%d)", p->name, r);
            p->dev.num_blocks = 0;
            break;
        }
        p->registered = true;
        nparts++;
        CZ_LOGI("blk", "%s: type %02x%s start %llu size %llu MiB", p->name, p->p.mbr_type,
                p->p.kind == SD_PART_ESP ? " (EFI system)" : "", (unsigned long long)p->p.start,
                (unsigned long long)(p->p.count >> 11));
    }
    return nparts;
}
