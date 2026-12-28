/* Partition tables (see sd_part.h).
 *
 * GPT (UEFI specification, chapter 5): used when the MBR has a 0xEE entry.  A
 * header counts only if its signature, revision, size, CRC-32 and own LBA are
 * right, its usable range and entry array lie on the disk and do not overlap,
 * and the CRC-32 of the entry array matches.  If the primary (LBA 1) does not
 * pass, the backup is tried: where the primary says it is, then in the last
 * sector.  An entry outside the usable range is left out, and so is every
 * entry that overlaps another one: a file system on such a partition cannot be
 * written without risk.  If no copy passes, the partitions stay unknown, and
 * nothing is guessed from the protective MBR.
 *
 * MBR: the four primary entries, then the chain of logical partitions of the
 * first extended one.  A chain may not leave the extended partition, go
 * backwards or have more than MAX_LOGICAL links.  (owner: drivers/storage)  */
#include "sd_part.h"
#include <string.h>
#include <stdio.h>

#define SECT        512u
#define CHUNK       8u              /* sectors per read of the entry array     */
#define MAX_USED    128             /* used GPT entries that are compared      */
#define MAX_ENTRIES 1024u
#define MAX_LOGICAL 16

typedef struct { u64 first, last; } range_t;

static u32 le32(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }
static u64 le64(const u8 *p) { return le32(p) | ((u64)le32(p + 4) << 32); }

u32 sd_part_crc32(u32 crc, const void *buf, size_t n)
{
    /* nibble table: small, and the array is 16 KiB */
    static const u32 t[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    const u8 *p = buf;
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ t[crc & 15];
        crc = (crc >> 4) ^ t[crc & 15];
    }
    return ~crc;
}

/* A FAT/exFAT boot sector in LBA 0 means "no partition table". */
static bool is_vbr(const u8 *s)
{
    if (memcmp(s + 3, "EXFAT   ", 8) == 0)
        return true;
    if (!(s[0] == 0xEB || s[0] == 0xE9))
        return false;
    u32 bps = s[11] | (s[12] << 8);
    if (bps != 512 && bps != 1024 && bps != 2048 && bps != 4096)
        return false;
    return memcmp(s + 54, "FAT", 3) == 0 || memcmp(s + 82, "FAT32", 5) == 0 ||
           (s[13] && !(s[13] & (s[13] - 1)) && s[16] >= 1 && s[16] <= 2);
}

/* ---------------------------------------------------------------- GPT */
/* GUIDs as they are on the disk (the first three fields are little endian) */
static const u8 GUID_BASIC_DATA[16] = { 0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                        0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 };
static const u8 GUID_ESP[16]        = { 0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B };

typedef struct {
    u64 my_lba, alt_lba, first_usable, last_usable, array_lba;
    u32 entries, entry_size, array_crc;
} gpt_hdr_t;

/* Reads and checks the header at lba.  NULL = fine, else what is wrong with it.
 * alt (may be NULL) gets the other copy's LBA once this header's CRC is right. */
static const char *gpt_header(sd_part_read_fn rd, void *ctx, u64 blocks, u64 lba, u8 *buf, gpt_hdr_t *h, u64 *alt)
{
    if (lba < 1 || lba >= blocks)
        return "off the disk";
    if (rd(ctx, lba, 1, buf))
        return "unreadable";
    if (memcmp(buf, "EFI PART", 8))
        return "no signature";
    u32 size = le32(buf + 12), crc = le32(buf + 16);
    if (le32(buf + 8) < 0x00010000 || size < 92 || size > SECT)
        return "bad size or revision";
    memset(buf + 16, 0, 4);
    if (sd_part_crc32(0, buf, size) != crc)
        return "bad header CRC";
    h->my_lba = le64(buf + 24);
    h->alt_lba = le64(buf + 32);
    h->first_usable = le64(buf + 40);
    h->last_usable = le64(buf + 48);
    h->array_lba = le64(buf + 72);
    h->entries = le32(buf + 80);
    h->entry_size = le32(buf + 84);
    h->array_crc = le32(buf + 88);
    if (h->my_lba != lba)
        return "wrong LBA";
    if (alt)
        *alt = h->alt_lba;
    if (h->first_usable > h->last_usable || h->last_usable >= blocks || h->first_usable < 2)
        return "bad usable range";
    if (h->entry_size < 128 || h->entry_size > CHUNK * SECT || (h->entry_size & (h->entry_size - 1)) ||
        !h->entries || h->entries > MAX_ENTRIES)
        return "bad entry size or count";
    u64 sectors = ((u64)h->entries * h->entry_size + SECT - 1) / SECT;
    if (h->array_lba < 2 || h->array_lba >= blocks || sectors > blocks - h->array_lba)
        return "entry array off the disk";
    u64 end = h->array_lba + sectors - 1;
    if (h->array_lba <= h->last_usable && end >= h->first_usable)
        return "entry array in the usable range";
    if (lba >= h->array_lba && lba <= end)
        return "entry array over the header";
    return NULL;
}

static void add_part(sd_part_t *out, int max, int *n, sd_table_info_t *info, const sd_part_t *p)
{
    if (*n < max) {
        out[(*n)++] = *p;
        return;
    }
    /* No room: data partitions go before the others. */
    for (int i = *n - 1; i >= 0; i--)
        if (out[i].kind > p->kind) {
            memmove(&out[i], &out[i + 1], sizeof(*out) * (size_t)(*n - 1 - i));
            out[*n - 1] = *p;
            break;
        }
    info->ignored++;
}

/* The entries of a checked header.  NULL = fine. */
static const char *gpt_entries(sd_part_read_fn rd, void *ctx, const gpt_hdr_t *h, sd_part_t *out, int max, int *count,
                               sd_table_info_t *info, u8 *buf, range_t *used)
{
    u64 bytes = (u64)h->entries * h->entry_size, lba = h->array_lba;
    u32 crc = 0, idx = 0, per = CHUNK * SECT / h->entry_size;
    int n = 0, nused = 0;
    info->ignored = 0;
    while (bytes) {
        u32 len = (u32)CZ_MIN(bytes, (u64)(CHUNK * SECT));
        u32 sect = (len + SECT - 1) / SECT;
        if (rd(ctx, lba, sect, buf))
            return "entry array unreadable";
        crc = sd_part_crc32(crc, buf, len);
        for (u32 i = 0; i < per && idx < h->entries; i++, idx++) {
            const u8 *e = buf + i * h->entry_size;
            static const u8 zero[16];
            if (!memcmp(e, zero, 16))
                continue;
            range_t r = { le64(e + 32), le64(e + 40) };
            if (r.first > r.last || r.first < h->first_usable || r.last > h->last_usable) {
                info->ignored++;
                continue;
            }
            if (nused == MAX_USED)
                return "too many partitions";
            used[nused++] = r;
            bool data = !memcmp(e, GUID_BASIC_DATA, 16), esp = !memcmp(e, GUID_ESP, 16);
            if ((!data && !esp) || idx >= 255)
                continue;
            sd_part_t p = { .num = (u8)(idx + 1), .kind = data ? SD_PART_DATA : SD_PART_ESP,
                            .start = r.first, .count = r.last - r.first + 1 };
            add_part(out, max, &n, info, &p);
        }
        bytes -= len;
        lba += sect;
    }
    if (crc != h->array_crc)
        return "bad entry array CRC";
    /* leave out what overlaps another entry, of any type */
    int kept = 0;
    for (int i = 0; i < n; i++) {
        u64 first = out[i].start, last = first + out[i].count - 1;
        int hits = 0;
        for (int k = 0; k < nused; k++)
            hits += first <= used[k].last && last >= used[k].first;
        if (hits > 1)                       /* itself is one */
            info->ignored++;
        else
            out[kept++] = out[i];
    }
    *count = kept;
    return NULL;
}

static bool gpt_scan(sd_part_read_fn rd, void *ctx, u64 blocks, sd_part_t *out, int max, int *n,
                     sd_table_info_t *info, void *work)
{
    u8 *buf = work;
    range_t *used = (range_t *)((u8 *)work + CHUNK * SECT);
    gpt_hdr_t h;
    u64 at[3] = { 1, 0, blocks - 1 };       /* [1]: where the primary says */
    for (int i = 0; i < 3; i++) {
        if (!at[i] || (i == 2 && at[2] == at[1]) || (i && at[i] == 1))
            continue;
        const char *why = gpt_header(rd, ctx, blocks, at[i], buf, &h, i == 0 ? &at[1] : NULL);
        if (!why)
            why = gpt_entries(rd, ctx, &h, out, max, n, info, buf, used);
        if (!why) {
            info->gpt_backup = i > 0;
            return true;
        }
        if (i == 0)
            snprintf(info->note, sizeof(info->note), "primary GPT: %s", why);
    }
    *n = 0;
    info->ignored = 0;
    return false;
}

/* ---------------------------------------------------------------- MBR */
static bool is_extended(u8 t) { return t == 0x05 || t == 0x0F || t == 0x85; }

static sd_part_kind_t mbr_kind(u8 t)
{
    switch (t) {
    case 0x01: case 0x04: case 0x06: case 0x07: case 0x0B: case 0x0C: case 0x0E:
        return SD_PART_DATA;
    case 0xEF:
        return SD_PART_ESP;
    default:
        return SD_PART_OTHER;
    }
}

/* Logical partitions: each EBR holds one, relative to that EBR, and the
 * next EBR relative to the start of the extended partition. */
static void logical_scan(sd_part_read_fn rd, void *ctx, u64 ext, u64 ext_count, sd_part_t *out, int max, int *n,
                         sd_table_info_t *info, u8 *s)
{
    u64 ebr = ext, end = ext + ext_count;
    for (int k = 0; k < MAX_LOGICAL; k++) {
        if (rd(ctx, ebr, 1, s) || s[510] != 0x55 || s[511] != 0xAA)
            return;
        const u8 *e = s + 446;
        u64 start = ebr + le32(e + 8), count = le32(e + 12);
        u64 link = le32(e + 16 + 8);
        bool more = is_extended(e[16 + 4]) && le32(e + 16 + 12) && link;
        if (more && (ext + link <= ebr || ext + link >= end)) {
            info->ignored++;                /* backwards or out: the chain ends here */
            more = false;
        }
        u64 stop = more ? ext + link : end;
        if (e[4] && count && !is_extended(e[4])) {
            if (start > ebr && start < stop && count <= stop - start) {
                sd_part_t p = { .num = (u8)(5 + k), .kind = mbr_kind(e[4]), .mbr_type = e[4],
                                .start = start, .count = count };
                add_part(out, max, n, info, &p);
            } else {
                info->ignored++;
            }
        }
        if (!more)
            return;
        ebr = ext + link;
    }
}

int sd_part_scan(sd_part_read_fn rd, void *ctx, u64 blocks, sd_part_t *out, int max, sd_table_info_t *info,
                 void *work)
{
    u8 *s = work;
    memset(info, 0, sizeof(*info));
    int r = rd(ctx, 0, 1, s);
    if (r)
        return r;
    if (s[510] != 0x55 || s[511] != 0xAA)
        return 0;
    if (is_vbr(s)) {
        info->table = SD_TABLE_SFD;
        return 0;
    }
    u8 ent[64];
    memcpy(ent, s + 446, sizeof(ent));
    int n = 0, others = 0;
    bool gpt = false;
    for (int i = 0; i < 4; i++) {
        gpt |= ent[16 * i + 4] == 0xEE;
        others += ent[16 * i + 4] && ent[16 * i + 4] != 0xEE;
    }
    if (gpt && blocks > 2) {
        if (gpt_scan(rd, ctx, blocks, out, max, &n, info, work)) {
            info->table = SD_TABLE_GPT;
            return n;
        }
        if (!others) {
            info->table = SD_TABLE_BAD;
            return 0;
        }
        /* hybrid MBR: its own entries still say where the partitions are */
    }
    info->table = SD_TABLE_MBR;
    int ext = -1;
    for (int i = 0; i < 4; i++) {
        const u8 *e = ent + 16 * i;
        u64 start = le32(e + 8), count = le32(e + 12);
        if (!e[4] || !count || e[4] == 0xEE)
            continue;
        if (!start || start >= blocks) {
            info->ignored++;
            continue;
        }
        count = CZ_MIN(count, blocks - start);      /* image written to a smaller card */
        if (is_extended(e[4])) {
            if (ext < 0)
                ext = i;
            continue;
        }
        sd_part_t p = { .num = (u8)(i + 1), .kind = mbr_kind(e[4]), .mbr_type = e[4], .start = start, .count = count };
        add_part(out, max, &n, info, &p);
    }
    if (ext >= 0) {
        u64 start = le32(ent + 16 * ext + 8), count = le32(ent + 16 * ext + 12);
        logical_scan(rd, ctx, start, CZ_MIN(count, blocks - start), out, max, &n, info, s);
    }
    return n;
}
