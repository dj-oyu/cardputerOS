#!/usr/bin/env python3
"""Generate small royalty-free (CC0, made from scratch) test tracks for /music.

  01-arpeggio.wav     44.1 kHz stereo PCM WAV, plucked arpeggios (C - Am - F - G), 12 s
  02-chords.flac      44.1 kHz stereo FLAC, warm pad chord progression, 16 s   (needs ffmpeg or flac)
  03-chiptune.mp3     44.1 kHz stereo MP3 128 kbit/s, square-wave tune + bass + drums, 16 s
                      (needs lame or ffmpeg)
  04-tone440.wav      48 kHz stereo WAV, 440 Hz sine at -12 dBFS, 5 s (audio tests)

All tracks carry title/artist/album metadata (WAV LIST/INFO, FLAC Vorbis comments, MP3 ID3v2).
Pure python synthesis (stdlib only); deterministic output.  Encoders are optional: when
neither ffmpeg nor flac/lame is installed the FLAC/MP3 tracks are skipped with a warning.

Usage: python3 tools/gen_music.py [OUTDIR]     (default tools/cache/music)
"""
import array
import math
import os
import random
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_OUT = os.path.join(ROOT, "tools", "cache", "music")
GEN_VERSION = "3"          # bump to force regeneration of cached tracks
ARTIST = "CardputerOS"
ALBUM = "CardputerOS Test Tracks"

NOTE = {n: i for i, n in enumerate(["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"])}


def freq(name):
    """'A4' -> 440.0"""
    n, octv = name[:-1], int(name[-1])
    return 440.0 * 2 ** ((NOTE[n] + 12 * (octv + 1) - 69) / 12)


class Mix:
    def __init__(self, seconds, rate=44100):
        self.rate = rate
        self.n = int(seconds * rate)
        self.l = [0.0] * self.n
        self.r = [0.0] * self.n

    def add(self, start_s, samples, pan=0.0):
        i0 = int(start_s * self.rate)
        gl, gr = math.cos((pan + 1) * math.pi / 4), math.sin((pan + 1) * math.pi / 4)
        l, r = self.l, self.r
        for k, v in enumerate(samples):
            i = i0 + k
            if i >= self.n:
                break
            l[i] += v * gl
            r[i] += v * gr

    def pcm16(self, peak=0.89):
        m = max(1e-9, max(max(abs(x) for x in self.l), max(abs(x) for x in self.r)))
        g = peak * 32767 / m
        out = array.array("h", bytes(4 * self.n))
        for i in range(self.n):
            out[2 * i] = int(self.l[i] * g)
            out[2 * i + 1] = int(self.r[i] * g)
        if sys.byteorder == "big":
            out.byteswap()
        return out.tobytes()


def pluck(f, dur, rate, bright=0.5):
    n = int(dur * rate)
    w = 2 * math.pi * f / rate
    out = []
    for i in range(n):
        t = i / rate
        env = math.exp(-t * 5.0) * min(1.0, i / (0.004 * rate))
        v = math.sin(w * i) + bright * 0.5 * math.sin(2 * w * i) * math.exp(-t * 8) \
            + bright * 0.25 * math.sin(3 * w * i) * math.exp(-t * 12)
        out.append(v * env)
    return out


def pad(f, dur, rate):
    n = int(dur * rate)
    out = []
    att, rel = 0.25 * rate, 0.4 * rate
    for i in range(n):
        env = min(1.0, i / att, (n - i) / rel)
        v = 0.0
        for det in (-0.12, 0.0, 0.12):          # slightly detuned voices (cents-ish)
            ff = f * (1 + det / 100)
            ph = 2 * math.pi * ff * i / rate
            v += math.sin(ph) + 0.3 * math.sin(2 * ph) + 0.12 * math.sin(3 * ph)
        out.append(v * env / 3)
    return out


def square(f, dur, rate, duty=0.5, decay=3.0):
    n = int(dur * rate)
    period = rate / f
    out = []
    for i in range(n):
        env = math.exp(-i / rate * decay) * min(1.0, (n - i) / (0.005 * rate))
        out.append((1.0 if (i % period) < duty * period else -1.0) * env)
    return out


def triangle(f, dur, rate):
    n = int(dur * rate)
    period = rate / f
    out = []
    for i in range(n):
        p = (i % period) / period
        env = min(1.0, (n - i) / (0.01 * rate))
        out.append((4 * abs(p - 0.5) - 1) * env)
    return out


def noise_hit(dur, rate, rng, decay=30.0):
    n = int(dur * rate)
    return [rng.uniform(-1, 1) * math.exp(-i / rate * decay) for i in range(n)]


def kick(dur, rate):
    n = int(dur * rate)
    out, ph = [], 0.0
    for i in range(n):
        t = i / rate
        f = 50 + 100 * math.exp(-t * 30)
        ph += 2 * math.pi * f / rate
        out.append(math.sin(ph) * math.exp(-t * 12))
    return out


# ---------------------------------------------------------------- containers
def write_wav(path, pcm, rate, channels, info):
    def ck(tag, data):
        if len(data) & 1:
            data += b"\0"
        return tag + struct.pack("<I", len(data)) + data

    info_data = b"INFO" + b"".join(ck(k, v.encode() + b"\0") for k, v in info.items())
    fmt = struct.pack("<HHIIHH", 1, channels, rate, rate * channels * 2, channels * 2, 16)
    body = b"WAVE" + ck(b"fmt ", fmt) + ck(b"LIST", info_data) + ck(b"data", pcm)
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", len(body)) + body)


def encode(src_wav, dst, title, kind):
    meta = {"title": title, "artist": ARTIST, "album": ALBUM}
    ff = shutil.which("ffmpeg")
    if kind == "mp3" and shutil.which("lame"):
        cmd = ["lame", "--quiet", "-b", "128", "--tt", title, "--ta", ARTIST, "--tl", ALBUM,
               "--id3v2-only", src_wav, dst]
    elif kind == "flac" and shutil.which("flac"):
        cmd = ["flac", "--silent", "-f", "-8", "-o", dst] + \
              [f"--tag={k.upper()}={v}" for k, v in meta.items()] + [src_wav]
    elif ff:
        cmd = [ff, "-loglevel", "error", "-y", "-i", src_wav, "-map_metadata", "-1"]
        for k, v in meta.items():
            cmd += ["-metadata", f"{k}={v}"]
        if kind == "mp3":
            cmd += ["-c:a", "libmp3lame", "-b:a", "128k", "-id3v2_version", "3"]
        else:
            cmd += ["-c:a", "flac", "-compression_level", "8"]
        cmd += [dst]
    else:
        print(f"  WARNING: no {kind} encoder (install ffmpeg, or `brew install flac lame`): skipping {os.path.basename(dst)}")
        return False
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        print(f"  WARNING: encoding {dst} failed: {r.stdout.strip()[:300]}")
        return False
    return True


# ---------------------------------------------------------------- tracks
def track_arpeggio(rate=44100):
    m = Mix(12.4, rate)
    chords = [["C4", "E4", "G4", "C5"], ["A3", "C4", "E4", "A4"], ["F3", "A3", "C4", "F4"], ["G3", "B3", "D4", "G4"]]
    step = 0.1875   # 16th notes at 80 bpm; 8 notes (1.5 s) per chord, 4 chords x 2 = 12 s
    t = 0.0
    for rep in range(2):
        for ch in chords:
            pattern = ch + ch[-2:0:-1]          # up and down: 6 notes
            for k in range(8):
                n = pattern[k % len(pattern)]
                m.add(t + k * step, pluck(freq(n), 0.7, rate, 0.6), pan=-0.5 + (k % 4) / 3.0)
            root = ch[0][:-1] + str(int(ch[0][-1]) - 1)     # bass note one octave down
            m.add(t, pluck(freq(root), 1.6, rate, 0.2), pan=0.0)
            t += 8 * step
    return m


def track_chords(rate=44100):
    m = Mix(16.5, rate)
    prog = [["C3", "E4", "G4", "C5"], ["G2", "D4", "G4", "B4"], ["A2", "C4", "E4", "A4"], ["F2", "C4", "F4", "A4"]]
    for rep in range(2):
        for i, ch in enumerate(prog):
            t0 = (rep * 4 + i) * 2.0
            for j, n in enumerate(ch):
                m.add(t0, pad(freq(n), 2.3, rate), pan=(j - 1.5) / 2.0)
    # gentle melody on top in the second half
    mel = ["E5", "D5", "C5", "D5", "E5", "G5", "E5", "D5"]
    for k, n in enumerate(mel):
        m.add(8.0 + k * 1.0, pluck(freq(n), 1.2, rate, 0.3), pan=0.2)
    return m


def track_chiptune(rate=44100):
    rng = random.Random(1234)
    bpm = 120
    beat = 60.0 / bpm
    m = Mix(16.2, rate)
    melody = ["E5", "G5", "A5", "G5", "E5", "D5", "C5", "D5",
              "E5", "E5", "D5", "C5", "D5", "E5", "G5", "A5",
              "C6", "A5", "G5", "E5", "G5", "A5", "G5", "E5",
              "D5", "E5", "C5", "D5", "C5", "A4", "C5", "-"]
    bass = ["A2", "A2", "F2", "F2", "C3", "C3", "G2", "G2"]
    for k in range(64):
        n = melody[k % len(melody)]
        if n != "-":
            m.add(k * beat / 2, square(freq(n), beat / 2 * 0.9, rate, 0.25, 4.0), pan=0.3)
    for k in range(32):
        m.add(k * beat, triangle(freq(bass[(k // 4) % len(bass)]), beat * 0.95, rate), pan=-0.3)
    for k in range(32):
        m.add(k * beat, kick(0.25, rate) if k % 2 == 0 else noise_hit(0.12, rate, rng, 25.0))
        m.add(k * beat + beat / 2, [0.35 * x for x in noise_hit(0.04, rate, rng, 80.0)], pan=0.5)
    return m


def track_tone(rate=48000, seconds=5.0, f=440.0):
    n = int(seconds * rate)
    a = 0.25 * 32767          # -12 dBFS
    out = array.array("h", bytes(4 * n))
    for i in range(n):
        env = min(1.0, i / (0.01 * rate), (n - i) / (0.01 * rate))
        v = int(a * env * math.sin(2 * math.pi * f * i / rate))
        out[2 * i] = v
        out[2 * i + 1] = v
    if sys.byteorder == "big":
        out.byteswap()
    return out.tobytes()


def info(title):
    return {b"INAM": title, b"IART": ARTIST, b"IPRD": ALBUM, b"ICOP": "CC0 1.0 (public domain)",
            b"ISFT": "CardputerOS tools/gen_music.py"}


def generate(outdir=DEFAULT_OUT, quiet=False):
    """Generate (or reuse cached) tracks; returns list of file paths."""
    os.makedirs(outdir, exist_ok=True)
    stamp = os.path.join(outdir, ".version")
    files = ["01-arpeggio.wav", "02-chords.flac", "03-chiptune.mp3", "04-tone440.wav"]
    try:
        cached = open(stamp).read().strip() == GEN_VERSION
    except OSError:
        cached = False
    if cached and all(os.path.exists(os.path.join(outdir, f)) for f in files):
        return [os.path.join(outdir, f) for f in files]
    for f in os.listdir(outdir):
        if f.endswith((".wav", ".flac", ".mp3", ".tmp.wav")):
            os.remove(os.path.join(outdir, f))
    if not quiet:
        print("  generating test music (CC0) ...")
    write_wav(os.path.join(outdir, "01-arpeggio.wav"), track_arpeggio().pcm16(), 44100, 2,
              info("Arpeggio in C"))
    tmp = os.path.join(outdir, "chords.tmp.wav")
    write_wav(tmp, track_chords().pcm16(), 44100, 2, info("Warm Chords"))
    encode(tmp, os.path.join(outdir, "02-chords.flac"), "Warm Chords", "flac")
    os.remove(tmp)
    tmp = os.path.join(outdir, "chip.tmp.wav")
    write_wav(tmp, track_chiptune().pcm16(peak=0.8), 44100, 2, info("Chiptune Loop"))
    encode(tmp, os.path.join(outdir, "03-chiptune.mp3"), "Chiptune Loop", "mp3")
    os.remove(tmp)
    write_wav(os.path.join(outdir, "04-tone440.wav"), track_tone(), 48000, 2, info("Test Tone 440 Hz"))
    with open(os.path.join(outdir, "LICENSE.txt"), "w") as f:
        f.write("These test tracks were synthesised by CardputerOS tools/gen_music.py.\n"
                "They are dedicated to the public domain (CC0 1.0). Use them for anything.\n")
    with open(stamp, "w") as f:
        f.write(GEN_VERSION + "\n")
    return [os.path.join(outdir, f) for f in files if os.path.exists(os.path.join(outdir, f))]


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_OUT
    for p in generate(out):
        print(f"{os.path.getsize(p):>9d}  {p}")
