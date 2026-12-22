# audio: ES8389 codec + BCM PCM/I2S + DMA, PV audio, DSP helpers, `audio` command

Owner paths: `drivers/audio/**`, `include/cz/audio_*.h`, `tests/host/audio/**`.

## Files
| File | What |
|---|---|
| `drivers/audio/core.c` | HAL front end (`cz_audio_ops_t`): format conversion, beep mixing, power hold, backend selection, `audio.volume` setting |
| `drivers/audio/pv_audio.c` | Emulator backend `pv-audio` (PV PCM ring, `CZPV_F_AUDIO`) |
| `drivers/audio/hw_audio.c` | Hardware backend `es8389`: power states, speaker amp, headphone detect, idle power down |
| `drivers/audio/bcm_pcm.c/.h` | BCM2835 PCM/I2S master + looped TX DMA ring (hardware only) |
| `drivers/audio/es8389.c/.h` | ES8389 register sequences (init, hw_params, power on/standby, mute, volume) |
| `drivers/audio/mic.c` | Microphone core: picks the source (built-in, headset, Bluetooth), converts the rate, gain settings |
| `drivers/audio/null_audio.c` | `null` backend: discards samples at real-time pace (no codec / no PV audio) |
| `drivers/audio/util.c` | Portable DSP (also built on the host): resampler, channel conversion, volume, mixing, tone generator, `cz_audio_beep` |
| `drivers/audio/shell_audio.c` | `audio` shell command |
| `drivers/audio/selftest_audio.c` | Self test, only with `-D CZ_SELFTEST_AUDIO` |
| `include/cz/audio_util.h` | DSP API (portable, no kernel dependencies) |
| `include/cz/audio_in.h` | Microphone API (`cz_mic_*`) |
| `services/recorder/`, `include/cz/recorder.h` | WAV recorder service (`cz_rec_*`, `/sd/recordings`) and the `mic` shell command; the app is `apps/recorder` |
| `include/cz/audio_drv.h` | Status, blocking tone, power-down delay |
| `tests/host/audio/` | `run.sh` (host unit tests), `emu_test.sh` (QEMU + WAV capture), `check_wav.py` |

## API (users)
* The HAL in `include/cz/hal.h`: `cz_audio_open(rate, ch)`, `cz_audio_write(frames, n)` (S16LE interleaved;
  blocks while the device buffer is full and returns `n`), `cz_audio_queued()`, `cz_audio_close()` (drains),
  `cz_audio_set_volume/get_volume` (0..100, default 50, restored from setting `audio.volume` at `CZ_INIT_APP`),
  `cz_audio_headphones()`.
* Any rate from 4000 to 192000 Hz, 1 or 2 channels. When the backend cannot take the format, the core converts
  (stereo to mono, polyphase sinc resampler, mono to stereo). `cz_audio_status()` shows `out_rate`,
  `out_channels`, `resampling`, and `buffer_frames` (device buffer, in output frames). Calling `cz_audio_open`
  again while open is allowed: the same format is a no-op, and a new format drains the old data first.
* `cz_audio_flush()` (HAL) drops everything queued at once; the stream stays open. On PV, the driver sets
  `enabled=0`, waits 2 ms, rewinds `write_pos` to `read_pos`, then re-enables. On HW, it cuts the playing DMA
  period 32 frames ahead of the read position, and new data starts at the next period boundary (<=43 ms).
  `cz_audio_pause(bool)` (HAL) silences output at once and keeps the unplayed frames, which play first on resume.
  The emulator test checks that this is bit-exact. While paused, `write` returns `-CZ_EAGAIN`, `queued` still
  counts the held frames, `flush` drops them, and `open`/`close` end the pause. Both are optional ops in
  `cz_audio_ops_t` (HAL returns `-CZ_ENOSYS` without them).
* `cz_audio_set_sink(ops)` (`audio_drv.h`) routes the output (streams and beeps, after conversion) to an external
  sink such as Bluetooth A2DP; NULL restores the local output. An open stream moves over: it is drained on the old
  output and reopened on the new one. The sink gets the stream's own rate and channels, and the
  `audio force` debug override does not apply to it. `cz_audio_get_backend()` (weak) returns the core's HAL ops.
* Idle suspend: if a user stream receives no writes for 3 s, its backend stream stops. This lets the codec power
  down and releases the PM hold. It restarts on the next write.
* `cz_audio_beep(freq, ms)` (`audio_util.h`) does not block: 50..12000 Hz, 1..2000 ms. It is mixed into a running
  stream, or plays on its own short internal stream when idle. `cz_audio_tone(freq, ms, amp%)` blocks.
* Key click (`audio.keyclick`, Settings > Keyboard > *Key click*): `gui/ui/ui.c` calls `cz_audio_beep(2400, 4)` on
  every key press from any keyboard (built-in, USB, the emulator), except while a stream is open (a tick mixed
  into music is only noise). The setting is re-read at most every 2 s. The key that wakes the display does not
  click (the power manager takes it before the UI sees it). From standby the first click comes about 0.6 s late,
  because the codec is powered up first (below); during the 2 s grace that follows, clicks are immediate.
  Checked in QEMU (`audio.keyclick`: the PV audio ring) and on the device (run 38: the click's frames reach the
  codec in its "normal" state with the amp on); nobody has listened to it yet.
* `audio_util.h`: `cz_resampler_*` (`CZ_RESAMPLE_LINEAR/CUBIC/SINC`, streaming, exact rational position,
  `flush` emits `ceil(in*out/in_rate)` frames in total), `cz_audio_mono_to_stereo` (in place is OK),
  `stereo_to_mono`, `downmix_stereo`, `apply_volume` / `scale` / `volume_gain_q16`, `cz_audio_mix` (saturating),
  `cz_tone_*` (sine generator with fades).
* Volume curve: 0 = mute, 1..100 maps to -49.5..0 dB (0.5 dB per step). The codec DAC volume register is
  `0xBF + 2*(dB)` (0.5 dB/LSB), and the PV backend passes the percentage to the host.

## Microphones (`include/cz/audio_in.h`)
* `cz_mic_open(rate, source)`, `cz_mic_read(buf, n, timeout_ms)` (mono S16), `cz_mic_close()`. One user at a time; a second
  gets `-CZ_EBUSY`. 8..48 kHz; the core resamples when the source runs at another rate, also when that changes meanwhile.
* Sources: `CZ_MIC_BUILTIN`, `CZ_MIC_HEADSET` (a 4-pole plug in the headphone jack), `CZ_MIC_BLUETOOTH`
  ([bt.md](bt.md)). `CZ_MIC_AUTO` takes the headset, else Bluetooth headphones, else the built-in one.
* Gain: `audio.mic_gain` and `audio.headset_gain`, 0..42 dB in steps of 3, default 24. `audio.headset` = `ctia` (default) or
  `omtp`: how the plug is wired.
* Hardware: the built-in microphone is on the codec's LIN1/RIN1, the headset's on LIN2/RIN2; IO expander pin 5 switches the
  plug's wiring. The PCM block records with the clock of the output and a DMA ring of 8 x 1024 frames. The ADC and
  the ring run only while a microphone is open; the speaker amplifier stays off when nothing plays. No detection of
  a plug without a microphone: it records silence.
* Emulator: `CZPV_F_MIC`; czrun feeds 440 Hz as the built-in and 1000 Hz as the headset microphone (`--headphones`), or
  `--mic FILE`. The GUI emulator has no microphone yet.

## Emulator backend (`pv-audio`)
* Writes into the 1 MiB PV ring with ~150 ms of buffering, then sleeps (~37 ms) when the buffer is full.
  `czrun` drains the ring instantly every 10 ms, so the driver also paces itself against a real-time clock: playback
  then takes real time, and `queued()` behaves like real hardware. If the host stops consuming for 400 ms, the
  driver drops data at real-time pace (with a warning) and keeps going.
* `close` drains, then sets `enabled = 0`. Volume and headphones go through `czpv_audio.volume/headphones`.

## Hardware backend (`es8389`), hardware only
* **I2S**: the PCM block (0x3F203000) is bit and frame clock master on GPIO18-21 ALT0 (DT dai-link
  `bitclock-master`/`frame-master` = cpu). I2S format, 2 x 16-bit in 32 fs by default (16-bit slots, the frame the
  vendor Linux stack produces for S16_LE: bcm2835-i2s frame = 2 x sample width). 64 fs (32-bit slots) is
  selectable with `audio bclk 64` at run time or `-DCZ_AUDIO_BCLK_FS=64`. The FIFO is packed (one FIFO word is
  one stereo frame). MODE/TXC are the Linux bcm2835-i2s values for I2S NB_NF: CLKI, FSI, FLEN = fs-1,
  FSLEN = fs/2, CH1POS 1, CH2POS fs/2+1. The bit clock comes from `cz_clk_set(CZ_CM_PCM, fs*rate)`: PLLD with
  MASH-1 (1.536 MHz = 500 MHz / 325.52), and it is also the codec's MCLK.
* **DMA**: DREQ 2, 4 looped control blocks of 2048 frames each (4 x 42.7 ms at 48 kHz). `cz_dma_set_callback`
  marks each finished period: the IRQ zeroes it (an underrun plays silence, not stale data), counts underruns, and
  wakes the writer. The writer sleeps on a wait queue and does not poll. If the callback cannot be registered, a
  periodic timer takes over.
* **MCLK decision**: the DT `sound` node does not set `everest,mclk-src`, so the vendor driver uses
  `ES8389_MCLK_SOURCE` = SCLK pin: the codec derives its system clock from BCLK (the 12.288 MHz fixed clock in the
  DT is a dummy, and the PCM block has no MCLK output). The vendor's `clk_prepare_enable(mclk)` is commented out,
  and there is no 12.288 MHz/44.1 kHz coefficient row, so 44.1 kHz only works through BCLK (1.4112 MHz). The
  driver therefore sets `MASTER_CLK[7:6]` = 01 (datasheet: CSM and filter clocks from SCLK) and uses the vendor
  coefficient rows with mclk = fs*rate (all 9 rows checked against the vendor table). Rows exist for
  8k/16k/44.1k/48k at 32 and 64 fs, plus 96k at 64 fs, and the driver opens the codec at one of these rates.
  Any other rate is resampled to 48000 Hz (or 44100 Hz for multiples of 11025). The output is always stereo.
* **Codec**: `es8389_init` is the vendor `es8389_init` sequence plus DT ADC PGA defaults, then standby (in a worker
  thread, so it does not hold up boot). Power on/standby/mute/volume follow the vendor `set_bias_level`,
  `mute`, and `hw_params` sequences. The order is PCM clock first (the codec needs SCLK as its MCLK), then
  hw_params, power on, volume, unmute, and the amp. The CSM state is read from `0xF1[4:0]` (bits 7:6 are a time
  unit that the 96 kHz row sets). After power on the driver waits until the state is "normal" (13), polling
  every 10 ms for at most 1 s: the codec stays in a transition state (0x04) for about 0.5 s (511 ms on the
  device, run 38), and anything sent before that is not heard (a key click from standby was lost entirely, and a
  track lost its first ~0.3 s). The amp follows, and only then does the open return. A warning is logged if the
  state is not normal after 1 s.
  A rate change goes through standby and back up (with BCLK running), the same path as a first open.
* **Outputs**: the speaker amp (GPIO24, active high) is driven from HPOL only, so on the speaker the stream is
  downmixed to (L+R)/2. Headphone detect is GPIO17 with a pull-up, high = plugged (`-DCZ_AUDIO_HP_ACTIVE_HIGH=0`
  inverts this). It uses a both-edge IRQ with 150 ms debounce (polling every 300 ms if the IRQ is unavailable).
  Plugging in headphones switches the amp off (no speaker mute needed); unplugging switches it back on.
* **Power**: `cz_audio_close` starts a 2 s grace timer (`cz_audio_set_powerdown_delay_ms`). When it expires, the
  driver turns the amp off, mutes, puts the codec in standby (vendor sequence: DAC/ADC/analog off), and stops
  PCM DMA and the PCM clock. The standby runs before the clock stops, as the datasheet recommends (DC
  characteristics, note 2). VMID stays up in standby, so there is no headphone pop between plays. A
  `cz_pm_add_shutdown_hook` does the same at power off and reboot, about 100 ms. While a stream is open, the core
  holds `CZ_PM_HOLD_CPU`.
* If the codec does not ACK on I2C 0x10, the driver logs an error and falls back to the `null` backend
  (checked in QEMU with `-DCZ_AUDIO_FORCE_HW`).

## Shell
`mic status` · `mic level [s] [source]` · `mic rec FILE [s] [source]` · `mic gain DB [source]`

`audio` (status) · `audio vol <0-100>` (also saved to `audio.volume`) · `audio tone <hz> <ms> [amp%]` ·
`audio beep [hz] [ms]` · `audio force <rate|0>` (debug: force the backend rate to exercise the resampler).
Bring-up (es8389 only): `audio codec` (driver state, amp, raw headphone GPIO, PCM CS/MODE/TXC/DREQ, PCM clock, CSM
state, register dump) · `audio reg <r> [v]` (read or write a codec register) · `audio bclk [32|64]` (BCLK per
frame, used from the next power up; refused while the codec is on).

## Tests
* `tests/host/audio/run.sh`: 416 checks with ASan/UBSan. They cover the tone/sine table, mix and volume saturation,
  channel conversion, and the resampler. Every rate pair (44.1k/48k both ways, 8k/16k/22.05k/32k/96k) is tested at
  all 3 qualities, mono and stereo, for frame count and chunking invariance. Sinc SNR is 77-93 dB, alias
  rejection (96k to 48k, 30 kHz tone) is -81 dB, and the passband is flat at 19 kHz.
* `tests/host/audio/emu_test.sh` (QEMU + `czrun --audio`; set `SKIP=` for broken modules). It covers 48k stereo
  passthrough, 44.1k mono passthrough, 44.1k mono resampled to 48k stereo, and 22.05k resampled to 48k. It also
  covers a beep mixed into a running stream plus idle suspend/resume, and pause/resume: 1.000 s of tone with
  nothing lost or doubled, split with `split_wav.py`. The remaining cases are flush (300 ms written, ~200 ms
  captured), `audio vol/tone/status` over serial, and an idle beep. The main self test also covers the sink
  route, reopen, and error codes. `check_wav.py` checks the
  duration, the frequency (±0.2 %), sine-fit SNR (≥60 dB; measured 80-86 dB), jumps, and zero runs. A dropped or
  repeated chunk is detected.
* The QEMU check of the HW probe path (`-DCZ_AUDIO_FORCE_HW`, no codec on I2C) falls back to `null`.
* The integration selftest build defines every `CZ_SELFTEST_*` identifier found in the sources. The self test's
  tuning macros are therefore named `CZ_AUDIOTEST_RATE/CH/FREQ/MS/BEEPMIX`.

## Limitations / TODO
* Playback works on the device (speaker and headphones, "実機の記録" in `docs/HW_BRINGUP.md`).
* The built-in microphone works on the device (HW run 42); the headset's gave no signal with
  the one headset tried, cause unknown. While playback changes the rate, the
  codec restarts and a capture reads about 0.6 s of silence.
* There is a single output stream. Beeps are the only mixing; a multi-client mixer would go in `core.c`.

## Hardware bring-up checklist
Results of the hardware review (Dec 2026) against M5Stack's `es8389_m5stack.c`, `cardputerzero-audio.c`, the
`cardputerzero-v5-overlay.dts`, the ES8389 datasheet (Rev 5.0), the BCM2835 PCM chapter, and Linux bcm2835-i2s.
These items are confirmed from the sources: codec at I2C1 0x10 (datasheet: `0010 0 AD1 AD0`, AD pins low).
Register addresses and the init, bias, mute, hw_params and shutdown values match the vendor driver. Amp enable is
SoC GPIO24, active high (`enable-gpios = <&gpio 24 0>`), not the m5ioe1 expander. Headphone detect is SoC GPIO17,
active high with a pull-up (`hp-det-gpios = <&gpio 17 0>`, `brcm,pull = <2>`, 150 ms debounce like
simple-card). The speaker is off while headphones are in (`m5stack,hp-mute-pins = "Speaker"`). Check on the
device in this order (serial console, `log` for the messages):
1. **Codec probe**: boot log `es8389 chip id xx xx` and `es8389 ready (standby)`. If it says `not responding on i2c
   0x10`, check I2C1 and the codec supply. `audio codec` must show `csm 0x07: standby`.
2. **Headphone GPIO**: `audio codec` without a plug must show `gpio17 = 0 -> speaker`, and with a plug
   `gpio17 = 1 -> headphones`. If this is inverted, build with `-DCZ_AUDIO_HP_ACTIVE_HIGH=0`.
3. **Clock and DMA**: run `audio tone 440 3000` and, while it plays, `audio codec`. Expect a PCM clock of 1536000 Hz
   (32 fs) and `cs` = `0x020002a5` (EN, TXON, TXTHR/RXTHR 1, DMAEN, STBY) plus FIFO status bits 13-24. A `pcm: DMA did not fill
   the TX FIFO` warning means the DREQ/DMA path is broken. If the PCM clock is right but the pitch is wrong,
   the PLLD rate is not 500 MHz (see `docs/requests/review-audio.md`).
4. **Codec running**: during the tone, `csm 0x0d: normal (playing)`. A warning `CSM state ... not normal`
   means BCLK/LRCK do not reach the codec, or the clock row does not fit. Try `audio bclk 64` (after the 2 s
   power down) and play again: the vendor table has 64 fs rows for 8k/16k/44.1k/48k/96k too. Check GPIO18-21
   with a scope: BCLK 1.536 MHz, LRCK 48 kHz, low for the left channel.
5. **Speaker**: the amp turns on 20 ms after the codec reports "normal" (`es8389 normal N ms after power on`, then
   `speaker amp on`, at debug log level). Speaker output is
   HPOL only, so the driver plays (L+R)/2. No sound but a good CSM: check GPIO24 and the amp's EN pin. The
   amp may also have a pulse-count mode pin; the vendor only drives it as a level.
6. **Headphones**: plug in during a tone. The amp must go off and stereo must play. The vendor (v5) never
   sets `HPSW` (0x69) bits 1:0, so the outputs stay in "lineout" mode. If headphones are faint or distorted,
   try `audio reg 0x69 0xa3` (HP driver on), and report it if that helps.
7. **Rates**: `play` a 44.1 kHz file (codec at 44100, BCLK 1.4112 MHz) and then a 48 kHz file. The rate change
   goes through standby. Listen for pops and check `underruns` in `audio`.
8. **Pops**: open/close a few times within 2 s (stays on), then wait over 2 s (standby), then play again. Also
   test poweroff during playback: the shutdown hook switches the amp off first.
