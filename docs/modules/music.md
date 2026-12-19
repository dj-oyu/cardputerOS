# music: audio decoders, player service, Music app

Owner paths: `lib/codecs/**`, `services/player/**`, `apps/music/**`, `third_party/{minimp3,dr_libs,stb_vorbis}/**`,
`tests/host/music/**`, `include/cz/music_*.h`, and the decoder/player part of `include/cz/services.h`.

## Files
| File | What |
|---|---|
| `lib/codecs/decoder.c` | `cz_decoder_*` front end: VFS or memory I/O, format sniffing (magic, then extension), ID3v2 skipping, default title |
| `lib/codecs/wav.c` | RIFF/RF64/BW64 WAVE: PCM 8/16/24/32, float 32/64, A-law, µ-law, EXTENSIBLE, LIST/INFO and `id3 ` tags |
| `lib/codecs/mp3.c` | MPEG-1/2/2.5 layer I/II/III (minimp3), Xing/Info/LAME gapless trim, VBRI, frame-exact seek |
| `lib/codecs/flac.c` | FLAC (dr_flac, native and Ogg FLAC), Vorbis comments, seek tables |
| `lib/codecs/ogg.c` | Ogg Vorbis (stb_vorbis, pull API over buffered VFS I/O), Vorbis comments |
| `lib/codecs/meta.c` | ID3v2.2/2.3/2.4 (unsync, UTF-16/Latin-1/UTF-8), ID3v1, Vorbis comments: title, artist, album |
| `lib/codecs/selftest_music.c` + `selftest_data.S` | In-kernel self test and benchmark, only with `-D CZ_SELFTEST_MUSIC` |
| `services/player/player.c` | Player thread, queue, shuffle/repeat, transport, spectrum snapshots, media keys, shutdown hook |
| `services/player/dsp.c/.h` | 512-point FFT spectrum (16 log bands), natural sort, PRNG, small math helpers |
| `services/player/cmds.c` | Shell commands `play pause stop next prev np seek queue shuffle repeat` |
| `apps/music/music.c` | Music app (library browser and now-playing screen) and the `music` shell command |
| `include/cz/music_codec.h`, `include/cz/music_player.h` | Extensions to the base API in `cz/services.h` |
| `tests/host/music/` | `run.sh` (host unit tests), `e2e.py` (QEMU end to end), `mkselftest.sh` (in-kernel test) |

## Decoders (`cz_decoder_*`)
* `cz_decoder_open(path, &d, &info)` sniffs the content and falls back to the extension. `info` gives the rate,
  channels, total frames (0 = unknown), title, artist, and album. If there is no tag, the title is the file name.
  `cz_decoder_read(d, pcm, max)` returns interleaved S16 frames (0 = end, <0 = error). `cz_decoder_seek(d, frame)`
  is sample exact for WAV, FLAC, Vorbis and CBR MP3. VBR MP3 seeks through the Xing TOC, which is about 1 % of the
  length. `cz_decoder_supported(path)` checks the extension only.
* More than two channels are downmixed to stereo (L = (2·FL + C + BL)/3). Rates are passed through, and the player
  resamples only outside 8..96 kHz.
* `cz_decoder_open_mem()`, `cz_decoder_codec()`, `cz_decoder_bitrate()`, `cz_decoder_tell()`, and
  `cz_decoder_extensions()` (`wav,wave,mp3,mp2,mpga,mp1,flac,fla,ogg,oga`) are in `music_codec.h`.
* Decoders call `cz_yield()` when more than 4 ms have passed since the last yield (one MP3 frame takes about 30 µs).
* MP3 gapless: the LAME encoder delay (+529) and padding are trimmed, so playlists from the same encoder join
  sample-exact.

## Player service (`cz_player_*`, `services.h` + `music_player.h`)
* The thread `player` (`CZ_PRIO_HIGH`, 96 KiB stack) is started at `CZ_INIT_SERVICE`. The API calls only change
  state and wake the thread, so they return at once and are safe from any thread or from key hooks.
* `play_dir(dir, recursive, start_path)` and `queue_dir` build a queue of supported files: natural sort, files
  before sub-directories, depth 8, up to 4096 entries, dot-files skipped. `play_file` queues one file. `resume`
  or `toggle` while stopped with an empty queue loads `/sd/music`. Shuffle uses a random order that keeps the
  current track first, and repeat wraps the queue. Both persist as settings `player.shuffle` and `player.repeat`.
* `prev` restarts the track when more than 3 s have played. `next` and `prev` always wrap. When the queue ends
  without repeat, the player stops. Tracks that fail to open are skipped (`stats.errors`).
* Pipeline: decode 1152 frames, resample only if needed, `cz_audio_write`. The loop blocks while the device holds
  more than half of its buffer (about 75 ms), so the CPU idles between bursts of about 13 wakeups per second.
  While playing, the player holds `cz_pm_hold(CZ_PM_HOLD_CPU)`. Paused or stopped releases the hold. Stopped
  closes the audio device at once.
* Latency: a user seek, skip, or stop calls `cz_audio_flush()` first. Pause and resume call `cz_audio_pause()`, which
  holds the queued frames and plays them first on resume, so nothing is lost or repeated. The audio core powers the
  output down when the device stays idle. Automatic track changes do not flush, so playback stays gapless.
  Backends without these calls return `-CZ_ENOSYS`; the fallback lets the buffer play out (up to about 75 ms) and
  closes the device after 15 s of pause.
* `position_ms` is the audible position: decoded frames minus `cz_audio_queued()`.
* `cz_player_levels(bands)` gives 16 bands (0..255, about -50..0 dB, log spaced from 86 Hz to 22 kHz) from a
  Hann-windowed 512-point FFT. A snapshot is taken only while somebody polled levels in the last 1.5 s, so there
  is no FFT cost when no UI is showing. Snapshots are matched to the audible position, and bars fall at full
  scale per 0.45 s.
* Media keys (`CZ_KEY_PLAYPAUSE / NEXTSONG / PREVIOUSSONG`) work everywhere through `cz_input_add_hook`. On
  power-off or reboot a shutdown hook stops playback and closes the file before `/sd` is unmounted.

## Shell
`play [-n] [file|dir]` (no argument resumes or starts `/sd/music`, `-n` = not recursive), `pause` (toggle),
`stop`, `next`, `prev`, `np` (state, position, tags, codec, rates, decode load, underruns), `seek <[+|-]secs|mm:ss>`,
`queue`, `shuffle [on|off]`, `repeat [on|off]`, and `music` (opens the app).

## Music app
* Browser for `/sd/music`: a "Play all" row, folders, and tracks with a format tag. The track that is playing has
  a speaker icon. A mini player bar (title, artist, time, progress line) appears while something is queued.
* Now playing: generated cover art (colour from the album name), a scrolling title, the artist (UTF-8, CJK through
  the gfx fallback font), the album, a codec/bitrate/rate line, a 16-bar segmented spectrum with peak caps, a
  progress bar with times, and a bottom row with state, shuffle, repeat, `i / n`, and volume.
* Keys:

  | Key | Action |
  |---|---|
  | Enter | Play the selection / open a folder |
  | Space | Play / pause |
  | n / p | Next / previous track |
  | s / r | Shuffle / repeat |
  | + (=) / - | Volume, with OSD; saved as `audio.volume` |
  | Tab | Switch between the browser and now playing |
  | Left / Right | Folder up / open in the browser; seek ±10 s in now playing |
  | Up / Down | Move the selection in the browser; volume in now playing |
  | Esc | Back, then quit (playback continues in the background) |
* The tick is 50 ms only while the now-playing screen is shown and playing (or while the peak caps are still
  falling). It is 250 ms to 1 s otherwise, and nothing is drawn while the display is off.

## Tests
* `tests/host/music/run.sh`: host build of the codecs with a stdio shim that injects short reads. It covers 17
  generated vectors (`gen.py`, which needs ffmpeg, lame, and oggenc): WAV/FLAC must match bit exact, MP3/MP2/Vorbis
  must reach an SNR of at least 60 dB against ffmpeg, plus length checks, total frames, seeking to 40 %, and seek(0).
  It also runs DSP tests (band placement, log2/sin accuracy, natural sort) and benchmarks.
  Result: **ALL MUSIC HOST TESTS PASSED** (17 cases, 0 failures).
* `python3 tests/host/music/e2e.py [-k build/music/kernel8.img]` (about 45 s) runs four checks:
  1. **playback**: SD image with `/music/e2e` (WAV, FLAC, MP3, Vorbis, MP2). `play /sd/music/e2e` over serial,
     with the PV audio ring recorded. All 5 tracks are found back to back with no gap: WAV and FLAC bit exact,
     MP3 81.9 dB, Vorbis 82.3 dB, MP2 85.3 dB, and 0 trailing frames.
  2. **transport**: pause/np/resume/next/seek/prev (restart and back), media keys, shuffle/repeat/queue/stop,
     with the expected states in order, and `audio` must report the stream as paused. The real-time recording must
     be exact track pieces: 8 segments, sample exact across pause/resume, seeks, and skips, with 0 extra frames.
  3. **skip latency**: old-track audio after `next` is 14 to 40 ms, which includes czrun's 50 ms start burst; the
     limit is 60 ms. The build without the flush measured 85 to 91 ms.
  4. **UI**: `music` command, browse into folders, play, the scrolling title, pause with Space, seek with Right,
     Tab to the browser with the mini bar, and Esc to quit while playback continues. Screenshots are saved as
     `build/music/e2e/ui_*.png`.

  Result: **MUSIC E2E: PASS**.
* `tests/host/music/mkselftest.sh --run`: builds `build/music-st` with `-D CZ_SELFTEST_MUSIC`, then checks the
  decoders against references and benchmarks them in QEMU. Result: **PASS**.

## Performance (QEMU raspi3ap, TCG; not cycle accurate)
| | realtime factor | CPU share |
|---|---|---|
| MP3 128 kbps 44.1 kHz | 90x | 1.1 % |
| Vorbis q4 | 90x | 1.1 % |
| FLAC 16/44.1 | 338x | 0.3 % |
| Whole player thread (MP3: decode, write, spectrum, `top`) | | 3.2 % of the CPU |

* While playing MP3 the system is 96 % idle. Seek plus first frame takes 0.9 ms (MP3) and 1.4 ms (FLAC), track
  open takes 2 to 6 ms (Vorbis about 18 ms), and one spectrum frame takes 117 µs.
* Not yet measured on hardware. minimp3 builds with its NEON paths (`-mcpu=cortex-a53`, `__ARM_NEON`), and the
  decoder works in short bursts followed by blocking. The budget is below 15 % at 600 MHz for 44.1 kHz MP3. On the
  device, check it with `np` (decode load = decode time / audio time) and `top` (player thread).
* Code size: codecs 158 KiB text, player 13 KiB text + 16 KiB bss, app 14 KiB.

## Limitations
* VBR MP3 without a seek table is seeked through the Xing TOC (about 1 % precision), and the position is then
  exact. A file with neither a table nor a TOC is seeked by a byte estimate.
* No gapless playback across a format change (the device is reopened). There is no Opus, AAC, or ALAC, no cover
  art (the art is generated), and no on-device playlists (.m3u).
