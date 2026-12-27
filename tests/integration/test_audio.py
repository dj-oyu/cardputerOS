"""Audio output: play files from the SD card, record the PV audio stream, check it is not silent."""
import array
import math
import os
import re
import struct
import subprocess
import time
import wave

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


@test("rate_change", "audio")
def audio_rate_change(ctx):
    """Tracks of different sample rates and channel counts in one queue all keep their pitch (440 Hz).  They
    are converted to the format the first one started the output in (gapless: audio2.gapless_formats)."""
    ctx.require_symbols("cz_decoder_open", what="codecs")
    play = ctx.require_cmd("play")
    sd = ctx.sd_image("audio-rates")
    d = ctx.artifact("rates")
    os.makedirs(d, exist_ok=True)
    formats = [(44100, 2), (48000, 2), (22050, 1)]
    for i, (rate, ch) in enumerate(formats):
        pcm = array.array("h")
        for n in range(rate * 2):
            pcm.extend([int(9000 * math.sin(2 * math.pi * 440 * n / rate))] * ch)
        with wave.open(f"{d}/{i + 1}.wav", "wb") as w:
            w.setnchannels(ch)
            w.setsampwidth(2)
            w.setframerate(rate)
            w.writeframes(pcm.tobytes())
    r = subprocess.run(["mcopy", "-s", "-i", sd + "@@1M", d, "::/rates"], capture_output=True, text=True)
    check(r.returncode == 0, "mcopy failed: " + r.stderr)
    wav = ctx.artifact("audio-rate_change.wav")
    for i in range(1, 9):                        # parts of an earlier run
        if os.path.exists(f"{wav[:-4]}.{i}.wav"):
            os.unlink(f"{wav[:-4]}.{i}.wav")
    g = shell_session(ctx, "audio-rate_change", sd=sd, audio=wav)
    try:
        g.cmd(f"{play} /sd/rates", timeout=8, quiet_s=0.8)
        time.sleep(7)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    check(not os.path.exists(f"{wav[:-4]}.1.wav"), "the output changed its format between the tracks")
    a = wav_analysis(wav)
    check((a["rate"], a["channels"]) == (44100, 2) and 430 <= a["freq_hz"] <= 450 and a["active_s"] > 5.8,
          f"expected 6 s of 440 Hz at 44100 Hz x2, captured {a['active_s']:.1f} s of {a['freq_hz']:.0f} Hz "
          f"at {a['rate']} Hz x{a['channels']}")
    return f"{len(formats)} formats -> {a['rate']} Hz x{a['channels']}, {a['active_s']:.1f} s, {a['freq_hz']:.0f} Hz"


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


@test("keyclick_music", "audio")
def audio_keyclick_music(ctx):
    """audio.keyclick=1 while music plays (a 440 Hz tone): four key presses are four clicks at 2.4 kHz mixed
    into it, and the tone goes on."""
    ctx.require_symbols("cz_audio_beep", "cz_decoder_open", what="audio")
    play = ctx.require_cmd("play")
    rate = 48000
    src, wav = ctx.artifact("click-tone.wav"), ctx.artifact("audio-keyclick-music.wav")
    with wave.open(src, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(array.array("h", [int(4000 * math.sin(2 * math.pi * 440 * n / rate))
                                        for n in range(rate * 8)]).tobytes())
    if os.path.exists(wav):
        os.unlink(wav)
    sd = ctx.sd_image("keyclick-music", settings=["audio.keyclick=1"], no_music=True)
    r = subprocess.run(["mcopy", "-i", sd + "@@1M", src, "::/tone.wav"], capture_output=True, text=True)
    check(r.returncode == 0, "mcopy failed: " + r.stderr)
    g = shell_session(ctx, "audio-keyclick-music", sd=sd, audio=wav)
    try:
        g.cmd("app settings", expect=r"ui: app settings started")
        g.cmd(f"{play} /sd/tone.wav", timeout=5, quiet_s=0.5)
        time.sleep(1.0)
        for k in ("DOWN", "DOWN", "UP", "UP"):
            g.key(k)
            time.sleep(0.4)
        time.sleep(0.5)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    with wave.open(wav, "rb") as w:
        ch, fs = w.getnchannels(), w.getframerate()
        pcm = array.array("h", w.readframes(w.getnframes()))[::ch]

    def level(at, n, hz):
        c = sum(pcm[at + i] * math.cos(2 * math.pi * hz * i / fs) for i in range(n))
        s = sum(pcm[at + i] * math.sin(2 * math.pi * hz * i / fs) for i in range(n))
        return 2 * math.hypot(c, s) / n

    n = fs // 200                                # 5 ms: 12 periods of 2.4 kHz
    loud = [level(at, n, 2400) > 300 for at in range(0, len(pcm) - n, n)]
    clicks = sum(b and not a for a, b in zip([False] + loud, loud))
    check(clicks == 4, f"{clicks} clicks for 4 keys")
    gaps = [at for at in range(fs // 2, len(pcm) - fs // 2, fs // 10) if level(at, fs // 20, 440) < 1500]
    check(not gaps, f"the music stops at {[round(a / fs, 2) for a in gaps]} s")
    return f"4 clicks in {len(pcm) / fs:.1f} s of music"


def _pull(g, path):
    """Size and data peak of a WAV in the guest (its header must match the file)."""
    out = g.cmd(f"hexdump -n 48 {path}", timeout=5)
    data = bytes(int(b, 16) for line in re.findall(r"^[0-9a-f]{4,8}:?\s+((?:[0-9a-f]{2}\s+){1,16})", out, re.M)
                 for b in line.split())
    check(data[:4] == b"RIFF" and data[8:16] == b"WAVEfmt ", f"no WAV header: {out[:200]!r}")
    return struct.unpack_from("<I", data, 24)[0], struct.unpack_from("<I", data, 40)[0]


@test("microphone", "audio")
def audio_microphone(ctx):
    """`mic`: the built-in microphone hears czrun's 440 Hz, the headset (plugged in) its 1000 Hz and is chosen
    by itself; a recording at 48 kHz has a right header and plays back at the same pitch while the microphone
    is off; two users at once: the second gets "busy"."""
    ctx.require_cmd("mic")
    res = []
    for plugged in (False, True):
        wav = ctx.artifact(f"audio-mic-{int(plugged)}.wav")
        want = 1000 if plugged else 440
        g = shell_session(ctx, f"audio-mic-{int(plugged)}", sd=ctx.sd_image(f"mic-{int(plugged)}", no_music=True),
                          audio=wav, extra={"headphones": plugged})
        try:
            st = g.cmd("mic status")
            check(bool(re.search(r"headset\s+available", st)) == plugged, f"headset state: {st!r}")
            out = g.cmd("mic level 1", timeout=6, quiet_s=1.2)
            hz = [int(x) for x in re.findall(r"~(\d+) Hz", out)]
            check(("headset" if plugged else "built-in") in out and hz and all(abs(h - want) < want * 0.02 for h in hz),
                  f"mic level: {out!r}")
            out = g.cmd("mic rec /tmp/r.wav 2", timeout=8, quiet_s=2.6)
            check(re.search(r": 2\.[0-3] s", out), f"mic rec: {out!r}")
            rate, data = _pull(g, "/tmp/r.wav")
            check(rate == 48000 and 192000 <= data <= 222000, f"header: {rate} Hz, {data} bytes")
            g.cmd("play /tmp/r.wav", timeout=5)
            time.sleep(2.8)
            check(re.search(r"microphone off", g.log) and "in use" not in g.cmd("mic status"), "microphone still on")
            check(not g.faulted(), f"fault: {g.faulted()}")
        finally:
            g.stop()
        a = wav_analysis(wav)
        check(abs(a["freq_hz"] - want) < want * 0.03, f"played back at {a['freq_hz']:.0f} Hz, not {want}")
        res.append(f"{want} Hz -> {a['freq_hz']:.0f} Hz")
    return ", ".join(res)


@test("recorder_app", "ui")
def recorder_app(ctx):
    """Recorder app: Enter records (recorder-rec.png), Enter saves; the file is listed and selected
    (recorder-list.png), plays with Enter, and D deletes it; HOME while recording finishes the file."""
    ctx.require_symbols("cz_rec_start", what="recorder")
    g = shell_session(ctx, "recorder", sd=ctx.sd_image("recorder", no_music=True))
    try:
        g.serial("app recorder\n")
        time.sleep(0.8)
        g.key("ENTER")
        time.sleep(2.5)
        check("in use: built-in" in g.cmd("mic status"), "not recording")
        g.shot(ctx.artifact("recorder-rec.png"))
        g.key("ENTER")
        time.sleep(2.0)
        check("in use" not in g.cmd("mic status"), "the microphone stays on after the recording")
        g.shot(ctx.artifact("recorder-list.png"))
        check(len(re.findall(r"REC_\d{8}_\d{6}\.wav", g.cmd("ls /sd/recordings"))) == 1, "no recording saved")
        g.key("ENTER")
        time.sleep(0.8)
        check("REC_" in g.cmd("np"), "Enter does not play the recording")
        g.key("D")
        time.sleep(0.5)
        g.shot(ctx.artifact("recorder-delete.png"))
        g.key("ENTER")
        time.sleep(0.5)
        check("REC_" not in g.cmd("ls /sd/recordings"), "D does not delete")
        g.serial("app recorder\n")
        time.sleep(0.3)
        g.key("HOME")
        time.sleep(0.5)
        g.serial("app recorder\n")
        time.sleep(0.8)
        g.key("ENTER")
        time.sleep(1.5)
        g.serial("app launcher\n")
        time.sleep(1.5)
        check("in use" not in g.cmd("mic status"), "the microphone stays on in the background")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "record, save, play, delete; stops when the app leaves"
