# Requests from the audio agent

## music / player: new HAL calls (implemented, tested in QEMU)
`int cz_audio_flush(void)` drops everything queued at once; the stream stays open.
`int cz_audio_pause(bool on)` silences output at once and keeps the unplayed frames, which play first on resume.
While paused, `cz_audio_write` returns `-CZ_EAGAIN` and `cz_audio_queued` still counts the held frames, so
`position = written - queued` stays correct. Both return `-CZ_ENOSYS` if the backend has no such op (an old
custom backend). Seek/skip: `cz_audio_flush()` then write the new data. Pause: `cz_audio_pause(true)`, and
`cz_audio_pause(false)` to resume. A stream left without writes for 3 s also stops its codec by itself (idle
suspend), so `PAUSE_CLOSE_MS` is optional now.

## bt: `cz_audio_set_sink` (implemented, covered by the audio self test)
a2dp.c already uses it. Optional: give `bt_audio_ops` a `.flush` op (drop the SBC/packet queue). Without it,
`cz_audio_flush()` closes and reopens the sink. `cz_audio_get_backend()` still exists as a weak function but is no
longer needed.

## soc (small)
Now using `cz_clk_set(CZ_CM_PCM, ...)` and `cz_dma_set_callback`, thanks. One wish: `u32 cz_dma_remaining(int ch)`
(the TXFR_LEN of the current CB). The audio code reads that register directly for `queued()` and `flush()`.

## lead / QA (tests/integration/test_boot.py)
* `_selftest_defines()` passes every identifier matching `CZ_SELFTEST_[A-Z0-9_]+` as `-D NAME`. That set my old
  tuning macros (`CZ_SELFTEST_AUDIO_RATE`...) to 1, which caused the `cz_audio_open(1, 1)` FAIL in STATUS.md. They
  are renamed to `CZ_AUDIOTEST_*`. Consider matching only `#if(n)def` / `defined(...)` guards.
* `CZ_SELFTEST_SOC` reboots the VM with the watchdog and then powers it off at ~1 s into the second boot. Module
  self tests that run longer (audio needs ~1.4 s) are cut off. Run the soc test in its own build, or after the
  others.

## emu (FYI, protocol note for any PV audio host)
To flush, the guest sets `enabled = 0`, waits 2 ms, then sets `write_pos = read_pos` and re-enables (the same as
open). A host must check `enabled` before each read and must not reuse a `read_pos`/`write_pos` snapshot across
a disabled period. If `read_pos` is ever ahead of `write_pos`, the guest resyncs with a warning.
