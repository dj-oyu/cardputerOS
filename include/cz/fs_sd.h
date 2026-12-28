/* SD card driver + block layer (owner: drivers/storage).
 *
 * The driver registers HAL block devices (cz_blockdev_find):
 *   "sd0"    whole card (512-byte blocks)
 *   "sd0p<n>"  its partitions, at most 5: MBR primary (n = 1..4) and logical
 *              (n = 5..), or GPT basic data / EFI system (n = entry + 1)
 * Filesystems are mounted by fs/ (FatFs at "/sd", see cz/vfs.h).          */
#pragma once
#include <cz/types.h>

enum { CZ_SD_CTRL_NONE = 0, CZ_SD_CTRL_SDHOST = 1, CZ_SD_CTRL_SDHCI = 2 };

typedef struct {
    bool present;
    int  controller;          /* CZ_SD_CTRL_*                                */
    const char *ctrl_name;    /* "sdhost" / "sdhci"                          */
    bool sdhc;                /* SDHC/SDXC (block addressed)                 */
    bool high_speed;          /* switched to 50 MHz high-speed mode          */
    bool dma;                 /* transfers use the DMA engine                */
    int  bus_width;           /* 1 or 4                                      */
    u32  clock_hz;            /* card clock                                  */
    u64  blocks;              /* capacity in 512-byte blocks                 */
    u32  rca, ocr;
    u32  cid[4], csd[4];      /* raw registers, [0] = bits 31..0             */
    u8   manufacturer;
    char oem[3];
    char product[6];
    u8   revision;
    u32  serial;
    u16  year;
    u8   month;
    /* statistics since boot */
    u64  read_blocks, write_blocks;
    u32  read_reqs, write_reqs;
    u32  errors, retries, reinits;
    u32  cache_hits, cache_misses;
    u32  insertion;           /* ++ each time a card is identified           */
} cz_sd_info_t;

int  cz_sd_info(cz_sd_info_t *out);          /* 0, or -CZ_ENODEV (no card) */
/* (Re)initialise the card on a controller (CZ_SD_CTRL_NONE = default for the
 * platform).  Unmount filesystems on it first.  Used by self tests to run
 * the same card through both controllers in QEMU.  On the board SDHCI is
 * refused (-CZ_EBUSY): the Arasan controller belongs to the WiFi SDIO driver
 * (build with -DCZ_SD_SDHCI to use it for the card instead).               */
int  cz_sd_reinit(int controller);
/* Allow/forbid the DMA engine (testing; default on when drivers/soc has DMA). */
void cz_sd_set_dma(bool enable);
/* Drop the sector cache (e.g. after writing the raw device behind the FS). */
void cz_sd_cache_flush(void);

/* ---- partitions ------------------------------------------------------------- */
typedef struct {
    char name[16];            /* "sd0p1"                                     */
    bool esp;                 /* EFI system partition                        */
    bool fat_type;            /* the table says FAT/exFAT (or ESP)           */
    u8   mbr_type;            /* 0 in a GPT                                  */
    u64  start, blocks;
} cz_sd_partition_t;
int  cz_sd_partition(int idx, cz_sd_partition_t *out);   /* idx 0.., -CZ_ENOENT at the end */
const char *cz_sd_table_name(void);          /* "MBR", "GPT", "none", ...   */

/* ---- removable card ------------------------------------------------------------
 * The slot has no card detect line.  A card that is pulled is noticed when a
 * command to it stays unanswered: that request returns -CZ_ENODEV and every
 * later one fails at once.  /sd is then unmounted; open files stay invalid
 * (-CZ_ENODEV) for good, whichever card comes next.  The system looks for a
 * card again when something opens a path below /sd, when the display wakes
 * and on cz_sd_mount() (never on a timer).                                  */

/* Changes whenever a card comes, goes or is partitioned anew. */
u32  cz_sd_media_gen(void);
/* Is the card still there?  Asks it (one short command) unless it answered
 * something within the last max_age_ms.  0 or -CZ_ENODEV.                   */
int  cz_sd_check(u32 max_age_ms);
#define CZ_SD_TRUST_MS 1000   /* how old the answer may be when cached data is used */
/* fn runs when a card is found missing, in the thread that noticed, with the
 * driver locked: it may only wake something.  One slot (fs/media.c).       */
void cz_sd_on_removed(void (*fn)(void));

enum { CZ_SD_ST_NONE = 0,     /* no card (never one, or removed)            */
       CZ_SD_ST_MOUNTED,
       CZ_SD_ST_EJECTED,      /* cz_sd_eject(): may be pulled; not mounted by itself */
       CZ_SD_ST_UNMOUNTED };  /* a card without a file system, or lent to a PC (USB) */
int  cz_sd_state(void);
/* Finds the card if need be and mounts /sd.  part: "sd0p2" etc., or NULL to
 * choose: a partition with CardputerOS on it (/system, kernel8.img), else a
 * data partition, else an EFI system partition.  0 if it is mounted already,
 * -CZ_ENODEV (no card, no file system), -CZ_EBUSY (exported over USB).      */
int  cz_sd_mount(const char *part);
/* Saves the settings, flushes and unmounts /sd so the card can be pulled.
 * -CZ_EBUSY while files are open; force closes them (they stay invalid).    */
int  cz_sd_eject(bool force);
/* True while /sd is the card the settings came from.  On another card nothing
 * is saved by itself (see cz_settings_adopt).                               */
bool cz_sd_is_home(void);
