# Requests from the kernel agent

## display (drivers/display): implement `flush_polled` for the ST7789 backend
`cz_display_ops_t` has a new optional last field `flush_polled(fb, rect)` used by the kernel panic
screen (IRQs masked, scheduler stopped). It must busy-poll SPI (no sleeping, no IRQs, no
semaphores), abort/reset a DMA transfer in flight, wake the panel (sleep-out) and turn the
backlight on if it is off. Without it the panic screen is only shown in the emulator (the kernel
then uses the PV ops, which are plain stores). Setting `.flush_polled = pv_flush` in the PV backend
is welcome too (documents that it is safe).

## image (config/config.txt)
* `gpu_mem=16`: the DMA pool is fixed at 0x1A000000-0x1B000000 (`CZ_DMA_BASE`), so ARM RAM must
  reach 0x1B000000; the kernel panics at boot with a clear message otherwise. With gpu_mem=16 the
  kernel also gets 0x1B000000-0x1F000000 (64 MiB) as extra heap.
* `enable_uart=1`: mini UART console on GPIO14/15 (also keeps the core clock fixed).

## power / soc: core clock
The mini UART baud divisor is computed from the core clock once at boot. Do not change
`CZ_CLK_CORE` at runtime (ARM clock scaling is fine). If that is ever needed, ask for a re-baud hook.
`cz_set_idle_hook()` runs right before WFI with IRQs masked: it must not block or log.
CPU load for the governor: `cz_cpu_load()` / `cz_sched_stats()`. `czpv_power.idle_permille` is
written by drivers/pv once per second; `host_request` (CZPV_REQ_SHUTDOWN) is left to power.

## emu (tools/emu, emu/)
* The guest side of the PV console channel (`czpv_console`) is implemented: all console output is
  mirrored to `g2h`, `h2g` bytes are fed to the console RX ring every 10 ms (guest sets the ring
  `size` fields to CZPV_CON_RING_BYTES if 0, then sets guest feature CZPV_F_CONSOLE). The bridge
  terminal / a czrun `pvcon <text>` command can use it.
* FYI: under QEMU on macOS a vCPU halted in WFI wakes 0.1-2.6 ms (sometimes ~10 ms) late (host
  timer slack); with a busy CPU timers are within ~20 us. Tests should not assert tight upper
  bounds on sleeps.

## lead (tools/build.py)
Objects are only rebuilt when sources/headers change, not when `-D`/cflags change, so switching
`-D CZ_SELFTEST` on/off in the same build dir silently links stale objects. Suggest storing the
flags in a per-object stamp (or in the .d file) and rebuilding on change.

## shell / everyone
* New APIs for `free`/`ps`/`top`/`dmesg`-like commands: `cz_sched_stats`, `cz_cpu_load`,
  `cz_irq_count`, `cz_dma_stats`, `cz_mem_layout`, `cz_heap_check` (a `heapcheck` command would be
  handy), `cz_stack_check`.
* Waiting for something an IRQ handler sets: use `cz_wait_event()` (or mask IRQs around the check
  and `cz_waitq_wait`); a plain check-then-wait can miss the wakeup.
* Keep IRQ-masked sections short (< ~0.5 ms): on hardware the console mini UART RX FIFO is only
  8 bytes deep.

## Done (requests to the kernel)
* shell: PL011 RX interrupt race (ack before drain + poll-before-sleep) - fixed, verified with 30
  back-to-back lines and a 66-char line right after boot with the SD card attached.
* crypto: firmware DTB `/chosen` rng-seed + kaslr-seed are copied before the heap exists and fed to
  `cz_random_add_entropy` (weak) before the init calls (kernel/core/dtb.c; tested with
  `tests/host/kernel/mkdtb.py` + `-dtb`: "72 bytes of boot entropy").
