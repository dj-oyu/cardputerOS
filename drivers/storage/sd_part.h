/* Partition tables: GPT, MBR and MBR logical partitions.  Portable: no kernel
 * calls, so tests/host/storage/test_part.c runs it against damaged tables.
 * It only reads.  (owner: drivers/storage)                                  */
#pragma once
#include <cz/types.h>

typedef enum {
    SD_TABLE_NONE = 0,      /* no partition table                              */
    SD_TABLE_SFD,           /* a FAT/exFAT file system without a table         */
    SD_TABLE_MBR,
    SD_TABLE_GPT,
    SD_TABLE_BAD,           /* a GPT whose header and backup are both damaged  */
} sd_table_t;

/* What a partition is, as far as the choice of /sd goes. */
typedef enum {
    SD_PART_DATA = 0,       /* FAT/exFAT type in an MBR, basic data in a GPT   */
    SD_PART_ESP,            /* EFI system partition                            */
    SD_PART_OTHER,          /* MBR: any other type (may still hold a FAT)      */
} sd_part_kind_t;

typedef struct {
    u8  num;                /* "sd0p<num>": MBR slot 1-4, logical 5.., GPT entry + 1 */
    u8  kind;               /* sd_part_kind_t                                  */
    u8  mbr_type;           /* 0 for GPT                                       */
    u64 start, count;       /* 512-byte sectors                                */
} sd_part_t;

typedef struct {
    sd_table_t table;
    bool gpt_backup;        /* the primary GPT was bad: read from the backup   */
    int  ignored;           /* entries left out (bounds, overlap, no room)     */
    char note[80];          /* why, for the log; may be empty                  */
} sd_table_info_t;

/* Reads count sectors at lba into buf: 0 or -CZ_E*. */
typedef int (*sd_part_read_fn)(void *ctx, u64 lba, u32 count, void *buf);

/* Bytes of the work buffer sd_part_scan needs (64-byte aligned for DMA). */
#define SD_PART_WORK (8 * 512 + 128 * 16)

/* Reads the table of a disk of `blocks` 512-byte sectors.  Returns the number
 * of partitions in out (at most max), or a read error of sector 0. */
int sd_part_scan(sd_part_read_fn rd, void *ctx, u64 blocks, sd_part_t *out, int max,
                 sd_table_info_t *info, void *work);

u32 sd_part_crc32(u32 crc, const void *buf, size_t n);     /* CRC-32 (IEEE), start with 0 */
