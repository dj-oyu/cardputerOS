# Requests from the core hardware bring-up review (kernel, drivers/soc, config.txt)

Scope of the review: kernel/**, drivers/soc/**, include/cz/{board,soc,kernel,mem}.h, config/config.txt.
What was fixed inside the scope is listed in docs/modules/kernel.md and docs/modules/soc.md
("Hardware bring-up checklist"). The items below are outside that scope.

## lead (tools/build.py): Cortex-A53 erratum 843419 is not worked around - high
* The BCM2837 cores are Cortex-A53 r0p4. Erratum 843419 (an ADRP at page offset 0xff8/0xffc followed by
  certain load/store sequences can access the wrong address) affects them. Linux always links arm64 kernels
  with `--fix-cortex-a53-843419` (CONFIG_ARM64_ERRATUM_843419). The fix is applied at link time.
* `aarch64-elf-gcc` 16.2 reports `-mfix-cortex-a53-843419 [enabled]`, but its link spec passes
  `--fix-cortex-a53-843419` to ld **only when the option is on the command line**. `gcc -###` with our
  ARCH_FLAGS shows that the flag is not passed. QEMU cannot show this bug.
* Fix: add `"-mfix-cortex-a53-835769", "-mfix-cortex-a53-843419"` to `ARCH_FLAGS` in tools/build.py. They are
  used for both compiling and linking (`cmd = [CC] + ARCH_FLAGS + ld ...`). 835769 is already handled by the
  compiler default, but listing it explicitly makes that clear.
* Current image: 19 ADRPs sit at 0xff8/0xffc, and an approximate scan found no vulnerable sequence. The layout
  changes with every build, so this is luck, not safety.

## soc tests (tests/host/soc/test_soc.c): 2 stale expectations - low
* `tests/host/soc/run.sh` reports 159 checks with 2 failures, at lines 810 and 824. This happened before this
  review: the same failures appear with the old `soc_priv.h`.
* Cause: `cz_spi_write_dma()` with a `done` callback now posts `q_sem` once more, so that the `spi` thread
  wakes up and arms the watchdog for the async job (`spi.c`, "let the done thread arm the watchdog"). The
  watchdog is needed: without it, a DMA that never completes (no DREQ on real hardware) keeps the SPI bus
  busy forever.
* Expected counts are now `posts + 2` after a completed async job and `posts + 1` after the abort case. An
  alternative is to count `done()` calls instead of semaphore posts.

## image (docs/modules/image.md, tools/mkimage.py) - FYI
* `config/config.txt` no longer has `start_file=start_cd.elf` / `fixup_file=fixup_cd.dat`. Raspberry Pi's
  config_txt documentation says: "Cut-down firmware (start*cd.elf and fixup*cd.dat) cannot be selected this
  way – the system will fail to boot. The only way to enable the cut-down firmware is to specify
  gpu_mem=16."
* `gpu_mem=16` stays. mkimage must keep copying `start_cd.elf` and `fixup_cd.dat` (it does), plus
  `start.elf`/`fixup.dat` as a fallback.
* docs/modules/image.md line 51 ("`gpu_mem=16` + `start_cd.elf`/`fixup_cd.dat`") is still right as a list of
  files, but should say that `gpu_mem=16` is what selects them.
* `kernel_address=0x80000` is required: the documented firmware default for 64-bit kernels is 0x200000.
* No DTB is shipped. That is intended: the firmware boots without one, and x0 is then 0.

## everyone doing DMA (storage, audio, display, wifi) - FYI
* On hardware, heap pool 2 (0x1B000000-0x1F000000) is cacheable, and TLSF serves large allocations from it
  first. Never infer "uncached" from an address ≥ 0x1A000000: only `cz_dma_alloc()` memory is uncached.
* The soc driver had exactly this bug (`soc_is_cacheable`), and it is fixed.
* Checked: storage `sd_dma_xfer` always cleans/invalidates direct buffers (OK). `bcm_pcm` and the st7789
  staging buffer come from the DMA pool (OK). All bus addresses use `CZ_PHYS_TO_BUS` (0xC0000000 alias, OK).

## display (drivers/display) - done
* `int cz_spi_last_dma_result(void)` (soc.h) is new. Inside `done()` it returns that transfer's result: 0,
  -CZ_EIO, or -CZ_ETIMEDOUT after a watchdog abort. Elsewhere it returns the result of the last finished DMA
  transfer. The timing-based detection in st7789.c can switch to it.
* board.h IO-expander comments now say "offset N (pinctrl IO(N+1))". The values are unchanged.

## input (config.txt `gpio=27=ip,pu`) - not done, on purpose
* drivers/input sets the GPIO27 pull-up before talking to the TCA8418, so nothing needs it.
* The kernel also sets the GPIO15 (console RX) pull-up itself. config.txt keeps no `gpio=` lines, so the
  firmware and the drivers never disagree about pin state.
