# storage: SD card drivers, block layer, FatFs, VFS, RAM fs, settings

Owner paths: `drivers/storage/**`, `fs/**`, `third_party/fatfs/**`, `include/cz/fs_*.h`,
additions at the end of `include/cz/vfs.h`, `tests/host/storage/**`.

## Files
| File | What |
|---|---|
| `drivers/storage/sdhost.c` | BCM2835 SDHOST (0x3F202000, GPIO48-53 ALT0) driver: the card controller on the board |
| `drivers/storage/sdhci.c` | Arasan SDHCI (0x3F300000) driver (polled; in QEMU when GPIO48-53 are inputs) |
| `drivers/storage/sd_card.c` | Card protocol (CMD0/8/ACMD41/2/3/9/7/ACMD51/ACMD6/CMD6/CMD16), retries, recovery, read cache, HAL `sd0`, `sdinfo` command |
| `drivers/storage/sd_util.c` | Sleeping and interrupt-driven waits with statistics, DMA (weak refs to drivers/soc), mailbox clock queries, GPIO fallback |
| `drivers/storage/blk.c` | MBR parser: registers `sd0p1`..`sd0p3` (superfloppy cards: only `sd0`) |
| `drivers/storage/sd_priv.h` | Host controller interface shared by the two drivers |
| `fs/vfs.c` | Mount table, path normalisation, every function of `cz/vfs.h` |
| `fs/fs_fat.c` | FatFs backend: diskio on `cz_blockdev`, `get_fattime` from `cz_wallclock`, error mapping, mkfs |
| `fs/ramfs.c` | RAM filesystem at `/tmp` (32 MiB cap, data lost at power off) |
| `fs/settings.c` | Settings store (`settings.ini`), `cfg` command |
| `fs/fs_init.c` | `CZ_INIT_FS`: mount `/tmp`, mount `/sd`, load settings |
| `fs/selftest_fs.c` | QEMU self test, only with `-D CZ_SELFTEST_FS` |
| `third_party/fatfs/` | FatFs R0.16 with local direct-read coalescing in `source/ff.c` and configuration in `source/ffconf.h` |
| `include/cz/fs_sd.h` | `cz_sd_info()`, `cz_sd_reinit()`, `cz_sd_set_dma()`, `cz_sd_cache_flush()` |
| `include/cz/fs_backend.h` | `cz_fs_ops_t` + `cz_mount_fs()` for other filesystem implementations |
| `include/cz/fs_settings.h` | Extra settings API (unset, enumerate, dirty, reload) |
| `tests/host/storage/` | `mkimg.sh` (test image), `run.sh` (host unit tests), `qemu_test.sh` (QEMU integration) |

## Using files (apps)
* `#include <cz/vfs.h>`. Paths are absolute UTF-8 (`cz_path_join(out, len, cwd, rel)` normalises
  `.`, `..` and `//`; the result is at most `CZ_PATH_MAX` = 512 bytes). Long names and Japanese names work.
* Mounts: `/sd` (first FAT/exFAT partition of the card, FAT12/16/32/exFAT), `/tmp` (RAM). `/` is a
  virtual directory that lists the mount points. `cz_is_mounted("/sd")` is false without a card.
* `cz_open` flags: `CZ_O_RDONLY/WRONLY/RDWR | CREAT | TRUNC | APPEND | EXCL`. `cz_read/cz_write` return the
  number of bytes or `-CZ_E*`. `cz_seek` returns the new position. `cz_fsize`, `cz_fsync`, `cz_ftruncate`
  (shrink or extend; the position is clamped to the new size).
* Errors: `-CZ_ENOENT` (no file or path), `-CZ_EEXIST`, `-CZ_EISDIR`, `-CZ_ENOTDIR`, `-CZ_EPERM`
  (read-only file or handle, or mkdir outside a mount), `-CZ_EBUSY` (directory not empty, file open
  twice for writing, unmount with open files), `-CZ_ENOSPC`, `-CZ_ENODEV` (no filesystem / no card),
  `-CZ_EIO`.
* `cz_rename` replaces an existing target file. Moving between mounts gives `-CZ_EINVAL` (copy, then unlink).
* `cz_publish_file` stages a replacement in the same mount under the VFS mutex,
  optionally copying the original for append. Other VFS clients cannot open
  the staging file or see the switch in progress. The caller yields between
  chunks but keeps the mutex through sync, close, publication and cleanup.
  RAM readers with an existing handle retain the old object. FAT can return
  `-CZ_EBUSY` for open destinations. FAT replacement uses an unused recovery
  name and attempts to restore it on rename failure. No journal is present.
  Media failure or power loss may leave a CZnnnnnn.TMP or CZnnnnnn.BAK at
  the volume root. Check recovery files before cleanup. Ordinary in-place
  `cz_write` calls retain their existing semantics.
* `cz_stage_begin`, `cz_stage_write` and `cz_stage_finish` support one writer
  producing a replacement incrementally. The open handle pins the mount.
  Active CZSnnnnn.TMP entries at its root are hidden from listings and
  reserved by the VFS. The mutex is released between writes. Finish consumes
  the handle, publishing only after successful sync and close, or unlinks
  the temporary file on discard or error. A crash may leave a temporary
  file on the medium. This is an atomic visibility mechanism for VFS clients.
  FAT does not allow deleting a file that is open; the RAM fs does (POSIX semantics).
* Helpers: `cz_read_file(path, &buf, &len)` (malloc'd, NUL terminated, up to 64 MiB; release it with
  `cz_free`), `cz_write_file`, `cz_mkdir_p`, `cz_statfs`, `cz_mount_get(i, &info)` (mount point, source,
  fstype, label, open files), `cz_umount`, `cz_format(blockdev, label)`, `cz_vfs_sync_all()`.
* `cz_statfs` looks up capacity by mount, even for a future destination.
  `cz_fsinfo(path, &info)` checks the entry and reads the volume under the
  same lock. It returns total and free bytes, the allocation unit (one
  FAT cluster or one byte of RAM quota) and the filesystem type code.
* Every call takes one global VFS mutex (FatFs is not reentrant). Our `f_read` follows
  `get_fat` links for whole sectors in the caller's request. Adjacent clusters share
  a transfer up to 128 sectors (64 KiB). Larger single-cluster reads keep their
  original size. The file cursor tracks the last cluster transferred, including
  partial clusters. No extent cache or extra data buffer is needed. Writes and
  partial-sector reads use the original paths. Keep this change when updating
  FatFs and rerun the split-file test and `sdread`.
  Use chunks of 32 KiB or more for media files. Do not keep files open forever: power off
  unmounts `/sd` only when no file is open. Close files, or flush them from a `cz_pm_add_shutdown_hook()`.
* Timestamps are written in UTC from `cz_wallclock()` (2025-01-01 until the clock is set).
  `cz_stat()` gives `mtime` in Unix seconds. `cz_fstat()` reads the open
  handle's size without moving the cursor. FAT keeps the volume path
  alongside the open file to query the last directory timestamp on demand.
  RAM files retain their node after unlink. `cz_stage_stat()` includes
  the current destination size for suffix-only append stages.
* Backends can implement the optional `clone_stage` callback for whole-file
  copies into an empty stage. The callback runs under the VFS lock and
  advances the destination cursor on success. Return `-CZ_ENOSYS` with
  both handles unchanged to use the ordinary copy loop. czgitfs shares
  immutable roots this way for staged updates and atomic appends.

## Settings (`cz/services.h` + `cz/fs_settings.h`)
* `cz_setting_get(key, def)` returns a pointer that stays valid until the next `set` of the same key. Use
  `cz_setting_get_int(key, def)`: it accepts decimal, `0x` hex, `true/yes/on`, and `false/no/off`.
  Then `cz_setting_set(key, value)`, `cz_setting_set_int`, `cz_setting_unset`.
* Changes are written to `/sd/system/settings.ini` 2 s after the last change (debounced, so a burst
  of changes is one write) or right away with `cz_settings_save()`. Power off saves too.
  The file is written as `settings.ini.new` and then renamed over the old one, and loading falls
  back to `.new`. Without a card the settings live in RAM only (`cz_settings_save` returns
  `-CZ_ENODEV`).
* Key naming: `module.name` (for example `display.brightness`, `wifi.ssid`). Keys are 1..63 bytes with no `=`,
  no line breaks, and no leading or trailing blanks. Values are up to 255 bytes, UTF-8, on one line.
* File format: `key=value` lines. `#` and `;` start comments. A `[section]` header prefixes the
  following keys with `section.`, and quotes around values are stripped. Saving rewrites the file
  flat (`section.key=value`). Comments are not kept: the first line is always a fixed header comment.
* Shell: `cfg` (list), `cfg get K`, `cfg set K V`, `cfg unset K`, `cfg save`, `cfg reload`.

## SD driver
* Boot: `CZ_INIT_DRIVER` identifies the card (SDSC byte addressing / SDHC / SDXC). The clock goes
  from 400 kHz to 25 MHz with a 4-bit bus. With CMD6 high-speed mode it then runs at 50 MHz.
  Multi-block transfers use CMD18 and CMD25 with CMD12. DMA is used when drivers/soc provides it
  (DREQ 13 for SDHOST, 11 for EMMC; 2 KiB or more), otherwise the FIFO is used (PIO).
  No card: `W sd: no SD card`, boot continues and settings stay in RAM.
* Errors: each request is tried 4 times. The 2nd try is the same request again. The 3rd uses PIO at
  25 MHz. The 4th re-identifies the card first. `sdinfo` shows the card registers, the clock and
  bus, and statistics (errors, retries, cache hits).
* Power: the card clock is stopped between requests (SDHOST: divider set to the maximum; SDHCI:
  `CLK_EN` off). DMA completion is an IRQ (`cz_dma_wait`). There is no polling when the driver is idle.
* One DMA channel, control-block chain and bounce buffer serve both hosts (SDHOST for the card, SDHCI
  for the WiFi chip's SDIO); `sd_dma_xfer` holds a mutex over the whole transfer. Without it a WiFi
  bring-up during a card read rewrote the chain under the read, which then waited for ever (found on
  the device: a screenshot read right after boot, while WiFi retried its bring-up).
* Interrupt (SDHOST, IRQ 56) for the waits that take milliseconds, as Linux `bcm2835.c` does:
  * R1b commands (CMD12 after a multi-block write = the card programming flash, CMD7): `SDCMD_NEW_FLAG`
    stays set until the card releases DAT0. The thread sleeps until `SDHSTS_BUSY_IRPT`, then checks
    NEW_FLAG.
  * End of a write: `SDHCFG_BLOCK_IRPT_EN` while the data state machine finishes. On the Kioxia card,
    one block takes ~1.5 ms to program, up to 15 ms when the card does garbage collection.
  * The ISR acknowledges BUSY/BLOCK/SDIO (write 1 to clear) and records them for the waiter. The
    waiter always re-reads the hardware: the interrupt only says "look again", and a lost one costs at
    most 4 ms (1 ms at the end of a transfer). A line that interrupts 64 times in a row with nothing to
    acknowledge is switched off, and the driver polls.
  * Short waits (command response, the PIO tail of a multi-block read) spin for 30 µs, then sleep 50 µs
    at a time.
  * `sdinfo` shows per-site wait statistics (waits, how many outlasted the spin, timer sleeps, interrupt
    waits and wakes, maximum) and the IRQ state. `sdinfo -r` resets them. `sdinfo irq on|busy|off`
    switches at run time for A/B measurements.
  * Measured on HW (copy 4 MiB, 1550 write requests, ~1.9 s): all polling 24 260 timer wake-ups; BUSY
    interrupt only 8 731; BUSY + block end 87 timer wake-ups + 2 516 interrupts, and 4 % faster.
* Read cache: 32 recently read single 512-byte blocks (FAT and directory sectors), write-through.
  Writes are synchronous: the driver waits until the card leaves the programming state.
* Optional `-D CZ_SELFTEST_SDREAD` adds the read-only `sdread` command. It needs
  at least 1 MiB in `/sd/go-time.bin` on hardware or `/sd/probe.bin` in QEMU.
  It records direct FAT data reads into a private buffer and replays the same
  sectors through the block device, splitting at physical gaps. It compares
  all bytes after each pass. Keep the file and mount unchanged during the test.
  Times sum read calls only, excluding explicit yields, comparison and setup.
  Card counters include concurrent traffic. See HW_BRINGUP run 36.
* SDHOST "hazardous sectors" (rpi `bcm2835-sdhost.c`): without CMD23 the controller may read on past the last
  requested block until CMD12 arrives. When a multi-block read touches sector (capacity - 64) or (capacity - 32),
  the next data command waits until 250 µs after that read's CMD12 (`sd_host_t.card_blocks`, set by sd_card.c).
* `cz_sd_reinit(CZ_SD_CTRL_SDHCI/SDHOST)` moves the card to the other controller (QEMU only. On the
  board SDHCI is the WiFi SDIO controller, so it returns -CZ_EBUSY unless the build has `-DCZ_SD_SDHCI`).

## Test SD images (recipe for all agents)
```sh
tests/host/storage/mkimg.sh OUT.img [SIZE_MiB=64] [CONTENT_DIR]
```
* The size must be a power of two of at least 64 MiB: QEMU requires power-of-two SD images. Up to 2048 MiB the card
  is SDSC, above that SDHC. The image is sparse, so 4096 MiB costs only a few MB on disk.
* Layout (the same as `tools/mkimage.py`): MBR, one partition of type 0x0C (FAT32 LBA) from LBA 2048
  (1 MiB) to the end, volume label `CZTEST`. The cluster size is the largest that still leaves
  at least 65600 clusters (64 MiB: 512 B, 256 MiB: 2 KiB, 4 GiB: 32 KiB).
* With `CONTENT_DIR` its contents are copied to the root. Without it, the storage fixtures are used:
  `hello.txt`, `dir/nested.txt`, `dir/sub/deep.txt`, `日本語のファイル名.txt`, a long name with spaces,
  `pattern.bin` (1 MiB, byte i = (i*7 + i/512) & 255) and `system/settings.ini`.
* Manually: create an MBR partition at LBA 2048, then
  `MTOOLS_SKIP_CHECK=1 mformat -i img@@1M -F -T <sectors> -h 64 -s 32 -H 2048 ::`. Copy files with
  `mcopy -s -i img@@1M dir/ ::/`, and read them back with `mtype -i img@@1M ::/system/settings.ini`.
  Set `LC_ALL=en_US.UTF-8` for non-ASCII names.
* Boot: `python3 tools/emu/czrun.py -k build/X/kernel8.img --sd OUT.img ...`. The guest's writes
  are on the image file after QEMU exits.

## Tests
* `tests/host/storage/run.sh`: native build (ASan + UBSan) of vfs, ramfs, the FatFs glue, settings and
  FatFs against a file-backed image, 250 checks. Afterwards mtools and `fsck_msdos`/`fsck.fat`
  check the result (UTF-8 names, rename, delete, nested 200 KB file, settings.ini, a mkfs'd RAM disk).
* `tests/host/storage/qemu_test.sh` (env `SKIP=` passes `--skip` to build.py): builds with
  `-D CZ_SELFTEST_FS` and boots a 64 MiB SDSC image twice. Each boot must PASS 823 checks, the
  settings counter must go from `boots=1` to `boots=2`, and mtools must see the files
  (`selftest/result.txt`, `settings.ini`) and fsck must report the volume clean. Then it boots a
  4 GiB SDHC image and a run without a card. The self test covers path_join, the full set of file
  operations on `/tmp`, `/sd` and a mkfs'd RAM disk, LFN + Japanese + emoji names, `pattern.bin` with odd-sized
  reads and seeks, raw `sd0` multi-block and unaligned I/O, a multi-block read across the last 80 sectors
  (hazardous-sector path) followed at once by another read, throughput with DMA and with PIO,
  two writer threads plus a lister, settings persistence, and the same card through SDHCI and back.
* Throughput in QEMU (only an indication, QEMU's emulation dominates): SDHOST DMA ~5 MB/s (64 MiB,
  512 B clusters) to ~7.7 MB/s (4 GiB, 32 KiB clusters), PIO ~5 MB/s, SDHCI ~9-10 MB/s.

## Hardware only / not verified
* SDHOST on real silicon: firmware clock tag `SET_SDHOST_CLOCK` (0x00038042) and the VDD power cycle
  timing (20 ms). Real DREQ pacing: QEMU's DMA model ignores DREQs, so the DMA-drain path for
  multi-block reads (DMA all blocks except the last, then PIO for the last one, as in Linux) is not
  verified. The same goes for 50 MHz high-speed signal integrity and the error-recovery paths
  (CRC/timeout retries).
* SDHCI on the board (ALT3 on GPIO48-53) is unused: the controller drives WiFi.
* UHS-I (1.8 V, SDR50/104) is not supported: the board has no 1.8 V switch on the SD slot.

## Limitations
* MBR only: GPT and extended partitions are not supported (a warning is logged). The HAL block device table
  holds 4 devices (`sd0` + 3 partitions, see docs/requests/storage.md). Partitions cannot be removed
  (`cz_sd_reinit` updates them in place).
* `/sd` is the first partition with a valid FAT/exFAT filesystem (sd0p1, p2, p3, or the whole card).
* No hot plug: a card inserted after boot needs `cz_sd_reinit(0)` + `cz_mount("/sd", "sd0p1")`.

## Hardware bring-up checklist

Checked against the Raspberry Pi CM0 device tree (`bcm2710-rpi-cm0.dts`, `bcm270x-rpi.dtsi`: `mmc0 = &sdhost`,
GPIO48-53 ALT0, DMA channel DREQ 13, 4-bit, no card-detect GPIO), the rpi `bcm2835-sdhost.c` driver and the
CardputerZero spec (CM0 Lite, no eMMC, microSD slot on the CM0 SD interface). The slot is SDHOST; the Arasan
controller (GPIO34-39 ALT3) is the WiFi SDIO bus and must never be used for the card on hardware. The card is
powered at 3.3 V permanently: no S18R in ACMD41, no UHS. Check in this order:

1. **Boot log**: `sd: ... via sdhost: 4-bit 50000 kHz high-speed DMA`. If the line says 25 MHz or PIO, look for
   "CMD6" / DMA errors before it. `sdinfo`: errors 0, retries 0 after `ls -R /sd`.
2. **Firmware clock**: the boot line `sdhost: core clock 250000000 Hz, divider set by the firmware
   (SET_SDHOST_CLOCK)` is expected on real firmware (0x00038042, as Linux). `sdinfo` must show 50000 kHz (HS)
   or 25000 kHz, never more, whatever `core_freq` is.
3. **DMA tail**: copy a large file (> 1 MiB) from `/sd` to `/tmp` and compare checksums: multi-block DMA reads
   leave the last 3 FIFO words to PIO (`bcm2835-sdhost.c` FIFO_READ_THRESHOLD). Corruption at block ends
   points there. Request: DMA CS DISDEBUG (bit 29) for the SDHOST channel, see docs/requests/review-power.md.
4. **Hazardous sectors**: reading the whole raw card (`sd0`) to its end must give no errors or retries.
5. **Several cards**: one SDSC (<= 2 GB) and one SDHC/SDXC; the card has no detect switch, so a card inserted
   after boot needs `cz_sd_reinit(0)` + mount (no hot plug).
6. **Power fail**: slide the power switch off while writing: the next boot must mount `/sd` cleanly (fsck on a
   PC shows at most lost chains from the file being written, never a dirty FAT from settings.ini).
