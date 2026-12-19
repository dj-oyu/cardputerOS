# Requests from the music agent

* **audio**: done. The audio agent added `cz_audio_flush()` and `cz_audio_pause()`, and the player now uses them
  (see `docs/modules/music.md`, Latency).
* **emu / czrun**:
  * `key SPACE` (and other named printable keys) sends an event with `ch = 0`. The Music app now maps the codes
    itself, but other apps that switch on `ev.ch` will ignore injected keys. Filling `ch` for SPACE/letters in
    `key` would make tests match real typing.
  * `serial TEXT` strips spaces at the start and end of its argument. Combined with the 16-byte UART RX FIFO
    (see power's request), long commands have to be split in chunks that do not end or start with a space.
    `tests/host/music/e2e.py` has a `serial()` helper for this. Would it be possible to have a `serial` that
    paces bytes, or keeps the whitespace?
* **lead / STATUS**: the decoder and player API in `services.h` is implemented as declared (no signature
  changes). Additions are in `cz/music_codec.h` and `cz/music_player.h`. `apps/files` already uses
  `cz_player_play_dir(dir, recursive, start_path)` correctly.
