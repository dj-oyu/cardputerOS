#!/usr/bin/env python3
"""Make CHIMERA speak like a reference voice by its parameters alone.

    fit.py score  <refs> <lib> [params.json]...         how far it is from the sentences (dB)
    fit.py fit    <refs> <lib> <out.json> [rounds] [seed]  adjust by the sentences t*; v* only watch
    fit.py elsewhere <refs> <lib> <out.json> [seed]     the consonants again, from random places
    fit.py polish <refs> <lib> <out.json> [rounds]      everything at once, downhill
    fit.py render <refs> <lib> <out dir> [params.json]  WAV files
    fit.py compare <refs> <lib> <out.wav> <params.json> <name>...  each sentence: the reference, before, after

refs: what refs.py wrote; lib: the shared library of fitlib.c and the engine. The timing and the pitch are the reference's;
adjusted are the body, the source, the five vowels' postures, the consonants' targets, the openings of folds and velum and
the timing, by the distance of smoothed mel spectra; and the breath of every mora by its loudness. Needs numpy and scipy."""
import ctypes
import json
import multiprocessing as mp
import os
import pathlib
import sys
import time
import wave

os.environ.setdefault("OMP_NUM_THREADS", "1")
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
import numpy as np
from scipy.fft import dct, idct
from scipy.signal import resample_poly

BODY = 2  # the child's table is where the search begins, and what the consonants' places are taken from
FS, M = 32000, 2  # as the app at its best
WORKERS = min(20, (os.cpu_count() or 2) * 2 // 3)

# the articulators' places in the engine (ch_human.h)
JAW, TBX, TBY, TTX, TTY, LIP_AP, LIP_PROT, LIP_WIDTH, LATERAL = 0, 1, 2, 3, 4, 7, 8, 9, 15
KEYS = {JAW: ("jaw", -0.1, 2.0, 0.8), TBX: ("tbX", 1.4, 4.4, 3.2), TBY: ("tbY", 5.4, 9.0, 7.4), TTX: ("ttX", 5.0, 7.2, 6.2),
        TTY: ("ttY", 7.8, 10.6, 9.0), LIP_AP: ("lipAp", -0.25, 1.2, 0.3), LIP_PROT: ("lipProt", -0.2, 1.4, 0.2),
        LIP_WIDTH: ("lipWidth", 0.0, 1.0, 0.5), LATERAL: ("lateral", 0.0, 1.0, 0.0)}  # name, range, where the tables have none
# consonants that share their targets: the engine's sounds, the reference's, what is adjusted
GROUPS = {"s": (["s", "z"], ["s", "z", "ts"], [TTX, TTY, JAW, TBX, TBY]),
          "sh": (["ɕ", "ʑ"], ["sh", "j", "ch"], [TTX, TTY, TBX, TBY, JAW, LIP_PROT, LIP_WIDTH]),
          "ch": (["tɕ", "dʑ"], ["ch", "j"], [TTX, TTY, TBX, TBY]),
          "t": (["t", "d", "ts"], ["t", "d", "ts"], [TTX, TTY, TBX, TBY, JAW]),
          "n": (["n"], ["n", "N"], [TTX, TTY, TBX, TBY, JAW]),
          "r": (["ɾ"], ["r"], [TTX, TTY, TBX, TBY, JAW, LATERAL]),
          "k": (["k", "g", "ŋ"], ["k", "g", "N"], [TBX, TBY, JAW]),
          "ny": (["ɲ", "ç"], ["ny", "hy", "ni", "hi"], [TBX, TBY, JAW]),
          "y": (["j"], ["y"], [TBX, TBY, JAW]),
          "w": (["w"], ["w"], [LIP_AP, LIP_PROT, LIP_WIDTH, TBX, TBY]),
          "f": (["ɸ"], ["f"], [LIP_AP, LIP_PROT]),
          "h": (["h"], ["h"], []),
          "m": (["m", "b", "p"], ["m", "b", "p"], [LIP_AP, JAW])}

NAMES = ["scale", "pharynx", "tongue_radius", "lip_width", "fold_length", "open_phase",
         "pressure", "breathiness", "tension", "roughness", "brightness"]
LOW = [0.48, 0.70, 1.7, 3.0, 0.12, -0.05, 4.0, 0.0, 0.1, 0.0, 0.0]
HIGH = [1.0, 1.1, 2.4, 5.0, 1.0, 0.25, 12.0, 0.7, 0.95, 0.3, 0.9]
VOWEL = ["tbX", "tbY", "jaw", "lipAp", "lipProt", "lipWidth", "root", "larynx"]
for w in "aiueo":
    NAMES += [f"{w}.{k}" for k in VOWEL]
    LOW += [1.4, 5.4, -0.1, 0.1, -0.2, 0.0, -0.9, -1.2]
    HIGH += [4.4, 8.1, 2.2, 2.2, 1.2, 1.0, 0.9, 1.2]
OPEN = ["velum", "voiced_fricative", "voiceless", "aspiration", "h", "affricate", "exhale", "inset", "into", "out_of"]
NAMES += OPEN
LOW += [0.1, 0.02, 0.1, 0.1, 0.1, 0.1, 0.05, 0.0, 0.2, 0.0]
HIGH += [0.9, 0.25, 0.6, 0.6, 0.6, 0.6, 0.4, 0.06, 1.1, 0.9]
AIR = ["noise_folds", "noise_mouth", "noise_teeth", "nose_width", "nose_length", "ostium", "sinus", "parting", "speed"]  # in octaves
NAMES += AIR
LOW += [-2, -1, -1, -1, -0.4, -3, -2, -2.5, -1]
HIGH += [2, 3.5, 3, 1, 0.5, 2, 2, 0.3, 1.2]
N_ENGINE = len(NAMES)
# seconds: what of k and of t, p follows the release; all is made this much earlier; the folds stay apart after a release;
# a phrase ends earlier; y and w begin earlier. hiss: the part of a devoiced vowel that is still its fricative
TIMING = ["burst_k", "burst_t", "lead", "vot", "end", "glide", "hiss"]
TIMING_BEFORE = [0.03, 0.03, 0.0, 0.03, 0.0, 0.0, 0.0]
AT_TIMING = len(NAMES)
NAMES += TIMING
LOW += [0.005, 0.0, -0.03, 0.0, -0.02, 0.0, 0.0]
HIGH += [0.06, 0.05, 0.04, 0.07, 0.1, 0.06, 0.9]
TARGETS = []  # the consonants' targets: the engine's sounds, the articulator, its place in the parameters
PART = {v: np.arange(11 + 8 * i, 19 + 8 * i) for i, v in enumerate("aiueo")}
for g, (ipas, _, keys) in GROUPS.items():
    PART[g] = np.arange(len(NAMES), len(NAMES) + len(keys))
    for k in keys:
        TARGETS.append((ipas, k, len(NAMES)))
        NAMES.append(f"{g}.{KEYS[k][0]}")
        LOW.append(KEYS[k][1])
        HIGH.append(KEYS[k][2])
# what else is adjusted along with a group, by its frames
for g, names in {"s": ["noise_teeth", "voiceless"], "sh": ["hiss", "inset"], "ch": ["affricate"], "k": ["noise_mouth", "aspiration", "burst_k"],
                 "t": ["burst_t", "vot"], "n": ["velum", "nose_width", "nose_length", "ostium", "sinus"], "h": ["h", "noise_folds"],
                 "y": ["glide"]}.items():
    PART[g] = np.append(PART[g], [NAMES.index(n) for n in names]).astype(int)
COMMON = np.array(list(range(11)) + list(range(51, AT_TIMING + len(TIMING))))
JUDGED = list(PART)  # what has a figure of its own
HISSES = {"s", "sh", "ch", "t", "f", "h", "k"}  # these by all bands alike: theirs are the high ones
LOW, HIGH = np.array(LOW), np.array(HIGH)


class Seg(ctypes.Structure):
    _fields_ = [("ipa", ctypes.c_char * 8), ("t0", ctypes.c_double), ("t1", ctypes.c_double), ("hz", ctypes.c_double),
                ("vot", ctypes.c_double), ("phrase", ctypes.c_int32), ("palatal", ctypes.c_int32),
                ("whispered", ctypes.c_int32), ("nucleus", ctypes.c_int32), ("level", ctypes.c_double)]


class Target(ctypes.Structure):
    _fields_ = [("ipa", ctypes.c_char * 8), ("key", ctypes.c_int32), ("x", ctypes.c_double)]


# ---------------------------------------------------------------- sounds

VOWELS = {"a": "a", "i": "i", "u": "ɯ", "e": "e", "o": "o"}
CONS = {"k": "k", "g": "g", "s": "s", "sh": "ɕ", "z": "z", "j": "dʑ", "t": "t", "ch": "tɕ", "ts": "ts", "d": "d", "n": "n",
        "h": "h", "f": "ɸ", "b": "b", "p": "p", "m": "m", "y": "j", "r": "ɾ", "w": "w", "v": "v", "ny": "ɲ", "hy": "ç"}


def sounds(segs, timing, levels=None):
    """The reference's sounds as the engine's. timing: as TIMING; levels: the breath of every mora."""
    burst_k, burst_t, lead, wait, early_end, early_glide, hiss = timing
    out, phrase, held = [], 0, 0.0  # held: a small tsu, the closure of the consonant after it
    for i, (name, t0, t1, hz) in enumerate(segs):
        nxt = segs[i + 1][0] if i + 1 < len(segs) else "pau"
        if name == "pau":
            phrase += 1
            continue
        if name == "cl":
            if nxt in CONS or nxt[:-1] in CONS:
                held = t1 - t0
            else:
                out.append(["ʔ", t0, t1, 0, -1, phrase, 0, 0, 0])
            continue
        t0, held = t0 - held, 0.0
        if name == "N":
            c = nxt[:-1] if nxt not in CONS and nxt[:-1] in CONS else nxt
            place = "m" if c in ("p", "b", "m") else "n" if c in ("t", "d", "n", "ts", "z", "r", "ch", "j", "ny") else "ŋ"
            out.append([place, t0, t1, hz, -1, phrase, 0, 0, 1])
        elif name.lower() in VOWELS:
            if out and out[-1][5] == phrase:
                t0 = out[-1][2]
                if name.isupper() and out[-1][0] in ("s", "ɕ", "tɕ", "ts", "ɸ", "ç"):
                    t0 = out[-1][2] = t0 + hiss * (t1 - t0)
            out.append([VOWELS[name.lower()], t0, t1, hz, -1, phrase, 0, int(name.isupper()), 1])
        else:
            glide = name not in CONS and name[-1] in "yw"
            ipa = CONS[name[:-1] if glide else name]
            if ipa == "h" and nxt.lower() == "i":
                ipa = "ç"
            if ipa == "n" and nxt.lower() == "i":
                ipa = "ɲ"
            vot, end = -1, t1
            if ipa in ("k", "t", "p"):  # the reference counts burst and breath to the consonant, the engine to the vowel
                end = max(t0 + 0.35 * (t1 - t0), t1 - (burst_k if ipa == "k" else burst_t))
                vot = wait + (t1 - end)
            palatal = int(glide and name[-1] == "y")
            if glide and end - t0 > 0.03:
                cut = t0 + 0.6 * (end - t0)
                out.append([ipa, t0, cut, hz, vot, phrase, palatal, 0, 0])
                out.append(["j" if palatal else "w", cut, end, hz, -1, phrase, 0, 0, 0])
            else:
                out.append([ipa, t0, end, hz, vot, phrase, palatal, 0, 0])
    for i, o in enumerate(out):
        before = out[i - 1] if i and out[i - 1][5] == o[5] else None
        if o[0] in ("j", "w", "ɲ", "ç") and before:
            cut = min(early_glide, 0.4 * (before[2] - before[1]))
            o[1] -= cut
            before[2] -= cut
        if i + 1 == len(out) or out[i + 1][5] != o[5]:
            o[2] -= min(early_end, 0.5 * (o[2] - o[1]))
    a = (Seg * len(out))()
    for s, o in zip(a, out):
        s.ipa, (s.t0, s.t1, s.hz, s.vot, s.phrase, s.palatal, s.whispered, s.nucleus) = o[0].encode(), o[1:]
        s.t0, s.t1 = s.t0 - lead, s.t1 - lead
    if levels is not None and levels is not False:
        for s, x in zip([s for s in a if s.nucleus], levels):
            s.level = x
    return a


# ---------------------------------------------------------------- distance

RATE, WIN, HOP, FFT, BANDS, KEEP = 24000, 600, 240, 1024, 48, 20


def mel_bank():
    mel = lambda f: 2595 * np.log10(1 + f / 700)
    edge = 700 * (10 ** (np.linspace(mel(100), mel(11000), BANDS + 2) / 2595) - 1)
    f = np.arange(FFT // 2 + 1) * RATE / FFT
    b = [np.maximum(0, np.minimum((f - a) / (c - a), (d - f) / (d - c))) for a, c, d in zip(edge, edge[1:], edge[2:])]
    return np.array(b) / np.sum(b, axis=1, keepdims=True)


BANK, WINDOW = mel_bank(), np.hanning(WIN)
# a recogniser hardly minds what is above 4 kHz; below, the reference's shape is what makes consonants
BAND = np.where(np.arange(BANDS) < 32, 1.0, 0.3)
BAND /= BAND.sum()


def spectrum(x):
    """Frames x bands in dB, smooth over frequency: the harmonics go, the formants stay."""
    n = 1 + (len(x) - WIN) // HOP
    fr = np.lib.stride_tricks.sliding_window_view(x, WIN)[::HOP][:n] * WINDOW
    e = np.abs(np.fft.rfft(fr, FFT)) ** 2 @ BANK.T
    db = 10 * np.log10(e + 1e-9 * e.max() + 1e-20)
    c = dct(db, norm="ortho", axis=1)
    c[:, KEEP:] = 0
    return idct(c, norm="ortho", axis=1)


def compare(ref, got):
    """Frames' weights (how loud the reference is) and squared differences (dB2), after one gain for the sentence."""
    n = min(len(ref), len(got))
    ref, got = ref[:n], got[:n]
    loud = ref.max(axis=1)
    w = np.clip((loud - loud.max() + 45) / 25, 0, 1)
    # what either has 50 dB under its peak is not heard
    d = np.maximum(got, got.max() - 50) - np.maximum(ref, ref.max() - 50)
    d -= np.sum(w * d.mean(axis=1)) / w.sum()
    return w, (d ** 2).mean(axis=1)


def errors(ref, got):
    """Every frame's weight and squared difference (dB2), of the spectrum and of how it changes over 40 ms. Quiet frames
    count too: by the loud ones alone a voice without consonants looks good. The last: all bands alike."""
    n = min(len(ref), len(got))
    ref, got = np.maximum(ref[:n], ref.max() - 50), np.maximum(got[:n], got.max() - 50)
    loud = ref.max(axis=1)
    w = np.clip((loud - loud.max() + 50) / 20, 0.4, 1)
    d = got - ref
    d -= np.sum(w * (d @ BAND)) / w.sum()
    d2 = d ** 2
    d2[2:-2] += 0.5 * (d[4:] - d[:-4]) ** 2
    return w, d2 @ BAND, d2.mean(axis=1)


def frames_of(segs, n):
    """For each of JUDGED: the frames of its sounds, a little more for consonants."""
    at = (np.arange(n) * HOP + WIN / 2) / RATE
    out = []
    for g in JUDGED:
        m = np.zeros(n, bool)
        for i, (s, t0, t1, _) in enumerate(segs):
            nxt = segs[i + 1][0] if i + 1 < len(segs) else ""
            if g in "aiueo":
                hit, a, b = s == g, t0, t1
            else:
                base = s[:-1] if len(s) > 1 and s[-1] in "yw" and s not in ("ny", "hy") else s
                hit, a, b = (base + nxt.lower() if nxt.lower() == "i" and s in "nh" else base) in GROUPS[g][1], t0 - 0.02, t1 + 0.04
            if hit:
                m |= (at >= a) & (at < b)
        out.append(m)
    return out


def pitch(x, segs):
    """Cents between the pitch heard in x (24 kHz) and the one asked for, at the middle of every voiced vowel."""
    out = []
    for name, t0, t1, hz in segs:
        if name not in VOWELS or not hz or t1 - t0 < 0.05:
            continue
        at = int((t0 + t1) / 2 * RATE)
        fr = x[max(0, at - 480):at + 480]
        if len(fr) < 960 or np.max(np.abs(fr)) < 1e-3:
            continue
        fr = fr * np.hanning(960)
        ac = np.fft.irfft(np.abs(np.fft.rfft(fr, 4096)) ** 2)
        lo, hi = int(RATE / hz / 1.35), int(RATE / hz * 1.35) + 1
        k = lo + int(np.argmax(ac[lo:hi]))
        a, b, c = ac[k - 1:k + 2]
        k += 0.5 * (a - c) / (a - 2 * b + c) if a - 2 * b + c else 0
        out.append(1200 * np.log2(RATE / k / hz))
    return np.array(out)


# ---------------------------------------------------------------- the engine

LIB = REFS = None
LEVELS = {}  # of sentences: the breath of every mora (measure_levels)


def fast(on):
    """Half the time, for searching; 1.4 dB from the real sound."""
    ctypes.c_int.in_dll(LIB, "fit_fast").value = on


def setup(refs, lib):
    global LIB, REFS
    LIB = ctypes.CDLL(lib)
    LIB.fit_render.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int,
                               ctypes.c_double, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_int]
    LIB.fit_table.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_double]
    LIB.fit_table.restype = ctypes.c_double
    REFS = {}
    for f in sorted(pathlib.Path(refs).glob("*.json")) if refs else []:
        refer(f.stem, json.loads(f.read_text(encoding="utf8"))["segs"], str(f.with_suffix(".wav")))


def refer(name, segs, sound):
    with wave.open(sound) as w:
        x = np.frombuffer(w.readframes(w.getnframes()), np.int16).astype(float) / 32768
        assert w.getframerate() == RATE and w.getnchannels() == 1
    REFS[name] = (segs, x, spectrum(x))


def timing(p):
    return p[AT_TIMING:AT_TIMING + len(TIMING)]


def defaults(body=BODY):
    p = (ctypes.c_double * N_ENGINE)()
    LIB.fit_defaults(body, p)
    return np.array(list(p) + TIMING_BEFORE + [LIB.fit_table(i[0].encode(), body, k, KEYS[k][3]) for i, k, _ in TARGETS])


def targets(p):
    out = [(ipa, k, p[at]) for ipas, k, at in TARGETS for ipa in ipas]
    a = (Target * len(out))()
    for x, (ipa, k, v) in zip(a, out):
        x.ipa, x.key, x.x = ipa.encode(), k, v
    return a


def speak(s, p, seconds):
    out = np.zeros(int(seconds * FS) + 64, np.float32)
    q = np.ascontiguousarray(p[:N_ENGINE], dtype=float)
    tg = targets(p)
    n = LIB.fit_render(s, len(s), BODY, q.ctypes.data, tg, len(tg), seconds, FS, M, out.ctypes.data, len(out))
    return out[:n].astype(float) if n > 0 else None


def render(p, name, levels=None):
    segs, x, _ = REFS[name]
    return speak(sounds(segs, timing(p), LEVELS.get(name) if levels is None else levels), p, len(x) / RATE)


def heard(y):
    """The spectrum of a render, or None when there is nothing in it."""
    if y is None or not np.all(np.isfinite(y)) or np.max(np.abs(y)) < 1e-3:
        return None
    return spectrum(resample_poly(y, 3, 4))


def levels_of(job):
    """The breath of every mora with which the render is as loud there as the reference."""
    p, name = job
    segs, _, ref = REFS[name]
    mora = [s for s in segs if s[0] in VOWELS or s[0].lower() in VOWELS or s[0] == "N"]
    level = np.ones(len(mora))
    for _ in range(4):
        got = heard(render(p, name, level))
        if got is None:
            return level
        d = np.array([np.mean([(np.maximum(ref[k], ref.max() - 50) - np.maximum(got[k], got.max() - 50)) @ BAND for k in {min(len(got) - 1, max(0, int(t * 100) - 1))
                      for t in np.linspace(t0 + 0.25 * (t1 - t0), t1 - 0.25 * (t1 - t0), 4)}]) for _, t0, t1, _ in mora])
        level = np.clip(level * 10 ** ((d - np.median(d)) / 32), 0.4, 1.5)
    return level


def cost(job):
    """Weight and squared difference of all frames, then of each of JUDGED."""
    p, name, *level = job
    segs, _, ref = REFS[name]
    got = heard(render(p, name, *level))
    if got is None:
        return np.array([[1, 1600.0]] * (1 + len(JUDGED)))
    w, e, flat = errors(ref, got)
    judged = [(m, flat if g in HISSES else e) for g, m in zip(JUDGED, frames_of(segs, len(w)))]
    return np.array([(w.sum(), w @ e)] + [(w[m].sum(), w[m] @ x[m]) for m, x in judged])


def old_cost(job):
    """As compare: by the loud frames."""
    got = heard(render(*job))
    if got is None:
        return np.array([[1, 1600.0]])
    w, e = compare(REFS[job[1]][2], got)
    return np.array([(w.sum(), w @ e)])


def rms(x):
    """Of weights and squared differences, sentences first: one figure (dB) for all frames and for each vowel."""
    x = np.sum(x, axis=0)
    return np.sqrt(x[:, 1] / np.maximum(x[:, 0], 1e-9))


def load(path):
    d = json.loads(pathlib.Path(path).read_text(encoding="utf8"))
    return np.array([d.get(k, x) for k, x in zip(NAMES, defaults())])  # what an older file lacks: the tables'


def save(path, p):
    pathlib.Path(path).write_text(json.dumps(dict(zip(NAMES, np.round(p, 4).tolist())), indent=1), encoding="utf8")


def score(pool, p, how=cost, levels=None):
    names = list(REFS)
    levels = levels or {}
    d = dict(zip(names, pool.map(how, [(p, n, levels.get(n)) for n in names])))
    mean = lambda c: rms([v for k, v in d.items() if k[0] == c])
    return {k: rms([v])[0] for k, v in d.items()}, mean("t"), mean("v")


class Search:
    """CMA-ES over some of the parameters, each in 0..1 of its range."""

    def __init__(self, x0, index, sigma, lam):
        self.index, self.x0 = index, x0[index].copy()
        self.n, self.lam, self.g = len(index), lam, 0
        n, mu = self.n, lam // 2
        w = np.log(mu + 0.5) - np.log(np.arange(1, mu + 1))
        self.w = w / w.sum()
        self.me = 1 / np.sum(self.w ** 2)
        self.cs, self.cc = (self.me + 2) / (n + self.me + 5), (4 + self.me / n) / (n + 4 + 2 * self.me / n)
        self.c1 = 2 / ((n + 1.3) ** 2 + self.me)
        self.cm = min(1 - self.c1, 2 * (self.me - 2 + 1 / self.me) / ((n + 2) ** 2 + self.me))
        self.ds = 1 + 2 * max(0, np.sqrt((self.me - 1) / (n + 1)) - 1) + self.cs
        self.chi = np.sqrt(n) * (1 - 1 / (4 * n) + 1 / (21 * n * n))
        self.mean, self.sigma, self.C = self.x0.copy(), sigma, np.eye(n)
        self.ps, self.pc = np.zeros(n), np.zeros(n)

    def ask(self, rng):
        d, self.B = np.linalg.eigh(self.C)
        self.D = np.sqrt(np.maximum(d, 1e-12))
        self.y = rng.standard_normal((self.lam, self.n)) * self.D @ self.B.T
        return np.clip(self.mean + self.sigma * self.y, 0, 1)

    def tell(self, f):
        raw = self.mean + self.sigma * self.y
        x = np.clip(raw, 0, 1)
        # outside of its range costs; so, a little, does a posture far from the one it began with
        f = f + 20 * np.sum((raw - x) ** 2, axis=1) + 0.1 * np.sum((x - self.x0) ** 2, axis=1)
        self.g += 1
        y = self.y[np.argsort(f)[:len(self.w)]]
        yw = self.w @ y
        cs, cc, c1, cm = self.cs, self.cc, self.c1, self.cm
        self.mean = np.clip(self.mean + self.sigma * yw, 0, 1)
        self.ps = (1 - cs) * self.ps + np.sqrt(cs * (2 - cs) * self.me) * (self.B @ ((self.B.T @ yw) / self.D))
        length = np.linalg.norm(self.ps)
        h = length / np.sqrt(1 - (1 - cs) ** (2 * self.g)) < (1.4 + 2 / (self.n + 1)) * self.chi
        self.pc = (1 - cc) * self.pc + h * np.sqrt(cc * (2 - cc) * self.me) * yw
        C = (1 - c1 - cm) * self.C + cm * (y.T * self.w) @ y
        C += c1 * (np.outer(self.pc, self.pc) + (1 - h) * cc * (2 - cc) * self.C)
        self.C = (C + C.T) / 2
        self.sigma *= np.exp((cs / self.ds) * (length / self.chi - 1))


def fit(pool, out, rounds, seed=1, pop=24, steps=26):
    """In turns: the body and the source by all that is heard, then the vowels at once, each by its own frames, then the
    consonants. The moras' levels are measured again between the turns."""
    rng = np.random.default_rng(seed)
    start = np.clip((load(out) if pathlib.Path(out).exists() else defaults()), LOW, HIGH)
    x = (start - LOW) / (HIGH - LOW)
    names = list(REFS)
    train = [k for k in names if k[0] == "t"]
    measure = lambda p: dict(zip(names, pool.map(levels_of, [(p, n) for n in names])))
    levels = measure(start)
    best = score(pool, start, levels=levels)[1][0]
    print(f"start: t {best:.2f}", flush=True)
    began = time.time()
    for r in range(rounds):
        for part, groups in (("common", [None]), ("vowels", list("aiueo")), ("consonants", list(GROUPS))):
            search = [Search(x, COMMON if g is None else PART[g], 0.2 / (1 + 0.7 * r), pop) for g in groups]
            for _ in range(steps):
                q = np.repeat(x[None], pop, axis=0)
                for s in search:
                    q[:, s.index] = s.ask(rng)
                some = rng.choice(train, 10, replace=False)
                jobs = [(LOW + v * (HIGH - LOW), k, levels[k]) for v in q for k in some]
                f = np.array(pool.map(cost, jobs, chunksize=2)).reshape(pop, len(some), 1 + len(JUDGED), 2)
                f = np.array([rms(v) for v in f])
                for g, s in zip(groups, search):
                    s.tell(f[:, 0] if g is None else f[:, 1 + JUDGED.index(g)] + 0.3 * f[:, 0])
            y = x.copy()
            for s in search:
                y[s.index] = s.mean
            p = LOW + y * (HIGH - LOW)
            new = measure(p)
            _, t, v = score(pool, p, levels=new)
            print(f"{r + 1} {part}: t {t[0]:.2f}  v {v[0]:.2f}  {time.time() - began:.0f} s", flush=True)
            if t[0] < best:
                best, x, levels = t[0], y, new
                save(out, p)


def elsewhere(pool, out, seed=1, designs=300, pop=20, steps=20):
    """The consonants once more from other places, for a search ends in the valley it began in: the best of many random
    designs, then a search from there. Every consonant keeps what is better by its own frames."""
    rng, p = np.random.default_rng(seed), load(out)
    span, train = HIGH - LOW, [k for k in REFS if k[0] == "t"]
    x = np.clip((p - LOW) / span, 0, 1)
    levels = dict(zip(train, pool.map(levels_of, [(p, k) for k in train])))

    def judge(q, some):
        f = pool.map(cost, [(LOW + v * span, k, levels[k]) for v in q for k in some], chunksize=4)
        return np.array([rms(v) for v in np.array(f).reshape(len(q), len(some), 1 + len(JUDGED), 2)])

    q = np.repeat(x[None], designs, axis=0)
    for g in GROUPS:
        q[:, PART[g]] = rng.random((designs, len(PART[g])))
    f = judge(q, rng.choice(train, 10, replace=False))
    y = x.copy()
    for g in GROUPS:
        y[PART[g]] = q[np.argmin(f[:, 1 + JUDGED.index(g)])][PART[g]]
    search = {g: Search(y, PART[g], 0.12, pop) for g in GROUPS}
    for _ in range(steps):
        q = np.repeat(x[None], pop, axis=0)
        for s in search.values():
            q[:, s.index] = s.ask(rng)
        f = judge(q, rng.choice(train, 10, replace=False))
        for g, s in search.items():
            s.tell(f[:, 1 + JUDGED.index(g)] + 0.3 * f[:, 0])
    for g, s in search.items():
        y[s.index] = s.mean
    old, new = judge([x, y], train)
    z = x.copy()
    for g in GROUPS:
        a, b = old[1 + JUDGED.index(g)], new[1 + JUDGED.index(g)]
        print(f"{g}: {a:.2f}, elsewhere {b:.2f}", end="; ")
        if b < a:
            z[PART[g]] = y[PART[g]]
    both = judge([z], train)[0]
    print(f"all: {old[0]:.2f} -> {both[0]:.2f}", flush=True)
    if both[0] < old[0] + 0.25:  # the rest adapts to it in the next search
        save(out, LOW + z * span)


def residual(ref, got):
    """What errors() squares, as a vector."""
    n = len(ref)
    got = np.vstack([got[:n], np.repeat(got[-1:], max(0, n - len(got)), axis=0)])
    ref, got = np.maximum(ref, ref.max() - 50), np.maximum(got, got.max() - 50)
    loud = ref.max(axis=1)
    w = np.clip((loud - loud.max() + 50) / 20, 0.4, 1)
    d = got - ref
    d -= np.sum(w * (d @ BAND)) / w.sum()
    s = np.sqrt(w)[:, None] * np.sqrt(BAND)
    return np.concatenate([(s * d).ravel(), (s[2:-2] * np.sqrt(0.5) * (d[4:] - d[:-4])).ravel()]).astype(np.float32), w.sum()


def slopes(job):
    """One sentence's part of the normal equations: how the residual changes with every parameter (0..1 of its range)."""
    x, name, level = job
    span, ref = HIGH - LOW, REFS[name][2]
    at = lambda v: residual(ref, heard(render(LOW + v * span, name, level)))[0]
    r = at(x)
    J = np.zeros((len(x), len(r)), np.float32)
    for i in range(len(x)):
        h = 0.03 if x[i] < 0.5 else -0.03
        v = x.copy()
        v[i] += h
        try:
            J[i] = (at(v) - r) / h
        except TypeError:  # silent: no slope
            pass
    return J @ J.T, J @ r


def polish(pool, out, rounds=2):
    """All parameters at once by Gauss-Newton: the search's last part, where it is far quicker than fit()."""
    names = list(REFS)
    train, span = [k for k in names if k[0] == "t"], HIGH - LOW
    x = np.clip((load(out) - LOW) / span, 0, 1)
    measure = lambda p: dict(zip(names, pool.map(levels_of, [(p, n) for n in names])))
    began, levels = time.time(), measure(LOW + x * span)
    best = score(pool, LOW + x * span, levels=levels)[1][0]
    print(f"start: t {best:.3f}", flush=True)
    for r in range(rounds):
        some = train  # all: with a part of them the steps go astray
        parts = pool.map(slopes, [(x, k, levels[k]) for k in some], chunksize=1)
        A, b = sum(p[0] for p in parts).astype(float), sum(p[1] for p in parts).astype(float)
        scale, tries = np.trace(A) / len(x), []
        for damp in (0.0003, 0.001, 0.003, 0.01, 0.03, 0.1, 0.3, 1):
            free, step = np.ones(len(x), bool), np.zeros(len(x))
            for _ in range(6):  # what would leave its range stays at the edge
                i = np.flatnonzero(free)
                step[i] = np.linalg.solve(A[np.ix_(i, i)] + damp * scale * np.eye(len(i)), -(b[i] + A[np.ix_(i, ~free)] @ step[~free]))
                y = np.clip(x + step, 0, 1)
                hit = free & (np.abs(y - x - step) > 1e-9)
                step = y - x
                free &= ~hit
                if not hit.any():
                    break
            tries.append(x + step)
        jobs = [(LOW + v * span, k, levels[k]) for v in tries for k in train]
        f = np.array(pool.map(cost, jobs, chunksize=4)).reshape(len(tries), len(train), -1, 2)
        k = int(np.argmin([rms(v)[0] for v in f]))
        new = measure(LOW + tries[k] * span)
        _, t, v = score(pool, LOW + tries[k] * span, levels=new)
        print(f"{r + 1}: t {t[0]:.3f}  v {v[0]:.3f}  try {k}  {time.time() - began:.0f} s", flush=True)
        if t[0] < best:
            best, x, levels = t[0], tries[k], new
            save(out, LOW + x * span)


def write_wav(path, x, rate):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes((np.clip(x, -1, 1) * 32000).astype("<i2").tobytes())


def main():
    what, refs, lib, *rest = sys.argv[1:]
    setup(refs, lib)
    fast(what in ("fit", "elsewhere", "polish"))
    if len(rest) > 1 and what in ("render", "compare"):
        with mp.get_context("fork").Pool(WORKERS) as pool:  # before the pool that renders: it has a copy of LEVELS
            LEVELS.update(zip(REFS, pool.map(levels_of, [(load(rest[1]), k) for k in REFS])))
    with mp.get_context("fork").Pool(WORKERS) as pool:
        if what == "fit":
            fit(pool, rest[0], int(rest[1]) if len(rest) > 1 else 3, int(rest[2]) if len(rest) > 2 else 1)
        elif what == "polish":
            polish(pool, rest[0], int(rest[1]) if len(rest) > 1 else 2)
        elif what == "elsewhere":
            elsewhere(pool, rest[0], int(rest[1]) if len(rest) > 1 else 1)
        elif what == "score":
            for title, p in [(f, load(f)) for f in rest] + [("child", defaults(2))]:
                for how in ("even", "levels"):
                    lv = dict(zip(REFS, pool.map(levels_of, [(p, k) for k in REFS]))) if how == "levels" else {}
                    _, t, v = score(pool, p, levels=lv)
                    ot, ov = [x[0] for x in score(pool, p, old_cost, lv)[1:]]
                    print(f"{title} {how}: t {t[0]:.2f} v {v[0]:.2f}, by the loud frames t {ot:.2f} v {ov:.2f} dB; v:",
                          " ".join(f"{g}:{x:.1f}" for g, x in zip(JUDGED, v[1:])), flush=True)
        elif what == "compare":
            gap, parts = np.zeros(RATE // 2), []
            level = lambda x: x * 0.09 / np.sqrt(np.mean(x[np.abs(x) > 0.02 * np.max(np.abs(x))] ** 2))
            for k in rest[2:]:
                for x in (REFS[k][1], *(resample_poly(y, 3, 4) for y in (render(defaults(), k, False), render(load(rest[1]), k)))):
                    parts += [level(x), gap]
                parts.append(gap)
            write_wav(rest[0], np.concatenate(parts), RATE)
        else:
            out = pathlib.Path(rest[0])
            out.mkdir(parents=True, exist_ok=True)
            p = load(rest[1]) if len(rest) > 1 else defaults()
            for k, y in zip(REFS, pool.starmap(render, [(p, k) for k in REFS])):
                write_wav(out / f"{k}.wav", y * 0.7 / np.max(np.abs(y)), FS)


if __name__ == "__main__":
    main()
