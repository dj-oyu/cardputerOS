#!/usr/bin/env python3
"""Check a WAV recorded from the guest (czrun.py --audio) for a clean sine.

  check_wav.py out.wav --freq 1000 --seconds 1.0 [--rate 48000] [--channels 2]
               [--min-snr 60] [--allow-silence-ms 300]

Checks per channel, on the non-silent region:
  * duration of the tone (+-2 %)
  * frequency by interpolated zero crossings (+-0.2 %)
  * fit to an ideal sine (amplitude/phase estimated by least squares
    over the whole region): SNR >= --min-snr.  Any gap, dropped or repeated
    chunk, or click destroys the phase fit and the SNR.
  * no sample-to-sample jump larger than the sine's maximum slope (+5 %)
  * no runs of zeros inside the tone
Pure Python (no numpy).  Exit status 0 = ok.
"""
import argparse
import math
import struct
import sys
import wave


def load(path):
    with wave.open(path, "rb") as w:
        ch, width, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        if width != 2:
            raise SystemExit(f"{path}: sample width {width} != 2")
        raw = w.readframes(n)
    data = struct.unpack("<%dh" % (len(raw) // 2), raw)
    return rate, ch, [list(data[c::ch]) for c in range(ch)]


def active_region(x, thresh=200):
    first = next((i for i, v in enumerate(x) if abs(v) > thresh), None)
    if first is None:
        return None
    last = len(x) - 1 - next(i for i, v in enumerate(reversed(x)) if abs(v) > thresh)
    return first, last


def zero_cross_freq(x, rate):
    cross = []
    for i in range(1, len(x)):
        a, b = x[i - 1], x[i]
        if a < 0 <= b:
            cross.append(i - 1 + (-a) / (b - a))
    if len(cross) < 3:
        return 0.0
    return (len(cross) - 1) * rate / (cross[-1] - cross[0])


def fit_snr(x, rate, freq):
    w = 2 * math.pi * freq / rate
    # least squares for a*sin + b*cos (+ dc)
    ss = sc = cc = xs = xc = 0.0
    for n, v in enumerate(x):
        s, c = math.sin(w * n), math.cos(w * n)
        ss += s * s; sc += s * c; cc += c * c; xs += v * s; xc += v * c
    det = ss * cc - sc * sc
    a = (xs * cc - xc * sc) / det
    b = (xc * ss - xs * sc) / det
    sig = err = 0.0
    worst = (0, 0.0)
    for n, v in enumerate(x):
        ideal = a * math.sin(w * n) + b * math.cos(w * n)
        d = v - ideal
        sig += ideal * ideal
        err += d * d
        if abs(d) > worst[1]:
            worst = (n, abs(d))
    snr = 200.0 if err == 0 else 10 * math.log10(sig / err)
    return snr, math.hypot(a, b), worst


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("wav")
    ap.add_argument("--freq", type=float, required=True)
    ap.add_argument("--seconds", type=float, required=True)
    ap.add_argument("--rate", type=int)
    ap.add_argument("--channels", type=int)
    ap.add_argument("--min-snr", type=float, default=60.0)
    ap.add_argument("--edge-ms", type=float, default=10.0, help="ignore fade edges for the SNR fit")
    a = ap.parse_args()

    rate, ch, chans = load(a.wav)
    print(f"{a.wav}: {rate} Hz, {ch} ch, {len(chans[0])} frames ({len(chans[0]) / rate:.3f} s)")
    ok = True

    def fail(msg):
        nonlocal ok
        ok = False
        print("  FAIL:", msg)

    if a.rate and rate != a.rate:
        fail(f"rate {rate} != {a.rate}")
    if a.channels and ch != a.channels:
        fail(f"channels {ch} != {a.channels}")
    for c, x in enumerate(chans):
        reg = active_region(x)
        if not reg:
            fail(f"ch{c}: silent")
            continue
        first, last = reg
        tone = x[first:last + 1]
        dur = len(tone) / rate
        f = zero_cross_freq(tone, rate)
        edge = int(rate * a.edge_ms / 1000)
        core = tone[edge:len(tone) - edge] if len(tone) > 4 * edge else tone
        snr, amp, worst = fit_snr(core, rate, a.freq)
        slope = amp * 2 * math.pi * a.freq / rate
        maxjump = max(abs(core[i] - core[i - 1]) for i in range(1, len(core)))
        zrun = run = 0
        for v in core:
            run = run + 1 if v == 0 else 0
            zrun = max(zrun, run)
        print(f"  ch{c}: tone {first / rate * 1000:.1f}..{last / rate * 1000:.1f} ms ({dur:.3f} s), "
              f"freq {f:.2f} Hz, amp {amp:.0f}, SNR {snr:.1f} dB, max jump {maxjump} "
              f"(slope limit {slope * 1.05 + 2:.0f}), longest zero run {zrun}")
        if abs(dur - a.seconds) > 0.02 * a.seconds + 0.005:
            fail(f"ch{c}: duration {dur:.3f} s != {a.seconds} s")
        if abs(f - a.freq) > 0.002 * a.freq:
            fail(f"ch{c}: frequency {f:.2f} != {a.freq}")
        if snr < a.min_snr:
            fail(f"ch{c}: SNR {snr:.1f} dB < {a.min_snr} (worst error {worst[1]:.0f} at frame {first + edge + worst[0]})")
        if maxjump > slope * 1.05 + 2:
            fail(f"ch{c}: discontinuity (jump {maxjump})")
        if zrun > 3:
            fail(f"ch{c}: gap of {zrun} zero samples")
    print("OK" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
