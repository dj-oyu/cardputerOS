/* SD card driver + block layer (owner: drivers/storage).
 *
 * The driver registers HAL block devices (cz_blockdev_find):
 *   "sd0"    whole card (512-byte blocks)
 *   "sd0p1".."sd0p3"   MBR primary partitions (HAL table holds 4 devices)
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
