#!/usr/bin/env python3
"""Split a WAV at silent gaps (>= 20 ms of exact zeros) into PREFIX-1.wav,
PREFIX-2.wav, ...  Usage: split_wav.py in.wav PREFIX [--gap-ms 20]"""
import argparse, struct, sys, wave

ap = argparse.ArgumentParser()
ap.add_argument("wav")
ap.add_argument("prefix")
ap.add_argument("--gap-ms", type=float, default=20)
a = ap.parse_args()
w = wave.open(a.wav)
rate, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
data = w.readframes(n)
fb = 2 * ch
silent = [data[i * fb:(i + 1) * fb] == b"\0" * fb for i in range(n)]
gap = int(rate * a.gap_ms / 1000)
segs, start, zeros = [], None, 0
for i, s in enumerate(silent + [True] * (gap + 1)):
    if not s:
        if start is None:
            start = i
        zeros = 0
    elif start is not None:
        zeros += 1
        if zeros >= gap:
            segs.append((start, i - zeros + 1))
            start, zeros = None, 0
for k, (s, e) in enumerate(segs, 1):
    o = wave.open(f"{a.prefix}-{k}.wav", "wb")
    o.setnchannels(ch); o.setsampwidth(2); o.setframerate(rate)
    o.writeframes(data[s * fb:e * fb])
    o.close()
    print(f"  segment {k}: {(e - s) * 1000 / rate:.1f} ms ({e - s} frames)")
sys.exit(0 if segs else 1)
