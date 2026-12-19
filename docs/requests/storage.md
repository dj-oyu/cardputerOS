# Requests from the storage agent

## kernel (kernel/hal/hal.c): more block device slots and unregister
`MAX_BLK` is 4, so the SD card can publish only `sd0` + 3 partitions, and nothing else fits
(a RAM disk, USB mass storage later). Please raise it to 8. A `cz_blockdev_unregister(dev)` would
also help: today a removed partition is hidden by setting `num_blocks = 0`, because the HAL cannot drop it.

## emu (tools/emu/czrun.py): UTF-8 on the serial console
* `_reader` decodes every `read1()` chunk on its own with `errors="replace"`. The guest UART sends
  bytes one at a time, so multi-byte characters are often split across chunks and show up as U+FFFD
  (for example `ls /sd` on a card with Japanese names). The guest bytes themselves are correct.
  Use `codecs.getincrementaldecoder("utf-8")("replace")` for the stream.
* The `serial` command encodes with latin-1, so non-Latin text cannot be typed (use `serialhex`
  today). Encoding with UTF-8 would let tests type `cat /sd/日本語.txt`.

## power: `cz_vfs_sync_all()` now exists (cz/vfs.h)
It flushes every open writable file (data, FAT, directory entry) and syncs the mounted block devices,
without closing anything. Suggested shutdown order: hooks, then `cz_settings_save()`, then
`cz_vfs_sync_all()`, then `cz_umount("/sd")` (which may still return -EBUSY when files are open,
but the data is safe at that point).

## everyone: SD test images
Use `tests/host/storage/mkimg.sh OUT.img [MiB] [CONTENT_DIR]` (see docs/modules/storage.md,
"Test SD images"). It uses the same layout as `tools/mkimage.py`.
