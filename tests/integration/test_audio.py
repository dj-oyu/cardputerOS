"""Audio output: play files from the SD card, record the PV audio stream, check it is not silent."""
import os
import time

from czlib import test, check, Skip, Fail, wav_analysis
from test_shell import shell_session


def _play(ctx, name, track, seconds):
    ctx.require_symbols("cz_decoder_open", what="codecs")
    ctx.require_symbols("cz_open", "cz_read", "cz_mount", what="storage/VFS (music files)")
    play = ctx.require_cmd("play")
    wav = ctx.artifact(f"audio-{name}.wav")
    sd = ctx.cache.get("audio_sd") or ctx.sd_image("audio")
    ctx.cache["audio_sd"] = sd
    g = shell_session(ctx, f"audio-{name}", sd=sd, audio=wav)
    try:
        out = g.cmd(f"{play} /sd/music/{track}", timeout=8, quiet_s=0.8)
        time.sleep(seconds)
        if ctx.info.has_cmd("stop"):
            g.cmd("stop", timeout=5)
        log = g.log
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    try:
        a = wav_analysis(wav)
    except FileNotFoundError:
        raise Fail(f"no audio captured at all (`{play}` said: {out.strip()[-200:]!r})")
    check(a["peak"] > 1000 and a["rms_dbfs"] > -45,
          f"captured audio is silent (peak {a['peak']}, {a['rms_dbfs']:.0f} dBFS); `{play}`: {out.strip()[-160:]!r}")
    return a, log


@test("wav", "audio")
def audio_wav(ctx):
    """Plays /sd/music/04-tone440.wav: captured stream is ~440 Hz and loud enough."""
    a, _ = _play(ctx, "tone440", "04-tone440.wav", 3.0)
    check(400 <= a["freq_hz"] <= 480, f"expected ~440 Hz, measured {a['freq_hz']:.0f} Hz")
    return f"{a['rate']} Hz x{a['channels']}, {a['active_s']:.1f}s audible, {a['rms_dbfs']:.0f} dBFS, ~{a['freq_hz']:.0f} Hz"


@test("mp3", "audio")
def audio_mp3(ctx):
    """Plays /sd/music/03-chiptune.mp3 (MP3 decoder)."""
    a, _ = _play(ctx, "mp3", "03-chiptune.mp3", 3.0)
    return f"{a['rate']} Hz x{a['channels']}, {a['active_s']:.1f}s audible, {a['rms_dbfs']:.0f} dBFS"


@test("flac", "audio")
def audio_flac(ctx):
    """Plays /sd/music/02-chords.flac (FLAC decoder)."""
    a, _ = _play(ctx, "flac", "02-chords.flac", 3.0)
    return f"{a['rate']} Hz x{a['channels']}, {a['active_s']:.1f}s audible, {a['rms_dbfs']:.0f} dBFS"


@test("keyclick", "audio")
def audio_keyclick(ctx):
    """audio.keyclick=1: four key presses in Settings play four 4 ms clicks at 2.4 kHz (recorded from
    the PV audio stream, which holds only what the guest wrote); with the setting off, nothing."""
    ctx.require_symbols("cz_audio_beep", what="audio")
    import wave
    results = {}
    for on in (1, 0):
        wav = ctx.artifact(f"audio-keyclick-{on}.wav")
        if os.path.exists(wav):
            os.unlink(wav)
        sd = ctx.sd_image(f"keyclick-{on}", settings=[f"audio.keyclick={on}"], no_music=True)
        g = shell_session(ctx, f"audio-keyclick-{on}", sd=sd, audio=wav)
        try:
            g.serial("app settings\n")
            time.sleep(1.0)
            for k in ("DOWN", "DOWN", "UP", "UP"):
                g.key(k)
                time.sleep(0.3)
            time.sleep(1.0)
            check(not g.faulted(), f"fault: {g.faulted()}")
        finally:
            g.stop()
        frames = 0
        if os.path.exists(wav):
            with wave.open(wav, "rb") as w:
                frames = w.getnframes()
                rate = w.getframerate()
        results[on] = frames
        if on:
            check(frames, "no audio recorded with the key click on")
            a = wav_analysis(wav)
            check(a["peak"] > 1000, f"the clicks are silent (peak {a['peak']})")
            ms = frames / rate * 1000
            check(10 <= ms <= 60, f"{ms:.1f} ms of audio for 4 clicks of 4 ms")
            check(1800 <= a["freq_hz"] <= 3200, f"click tone at {a['freq_hz']:.0f} Hz, not ~2400")
        else:
            check(frames == 0, f"{frames} frames of audio with the key click off")
    return f"on: {results[1]} frames for 4 keys, off: {results[0]}"
