#!/usr/bin/env python3
"""Adjust the rules by which the app speaks kana (ch_ja.c) to the reference voice, and put them into a voice.txt.

    rules.py <voicevox directory> <sentences.txt> <params.json> <voice.txt> [style id]

Adjusts by the sentences t* and prints how far the sentences v* are off. Nothing it writes belongs in the repository."""
import json
import math
import pathlib
import sys
import types

import numpy as np

import refs

CONS = ["k", "g", "s", "sh", "z", "j", "t", "ch", "ts", "d", "n", "h", "f", "b", "p", "m", "y", "r", "w"]
RHYTHM = ["a", "i", "u", "e", "o", "N", "dev", "cl", "last", "before_last", "first", "before_tsu", "before_n", "alone"]
MELODY = ["top", "low", "second", "low_accent", "accent", "after1", "after2", "after3", "phrase", "fall", "end"]


def query(synth, text, style):
    """[breath groups of [accent phrases of (accent, moras)]]"""
    groups = [[]]
    for p in synth.create_audio_query(text, style).accent_phrases:
        groups[-1].append((p.accent, p.moras))
        if p.pause_mora:
            groups.append([])
    return [g for g in groups if g]


def rhythm(groups):
    for g in groups:
        m = [x for _, p in g for x in p]
        for i, x in enumerate(m):
            nxt = m[i + 1].vowel if i + 1 < len(m) else None
            f = dict.fromkeys(RHYTHM, 0.0)
            hush = x.vowel in "IU"
            f["dev" if hush else x.vowel] = 1
            f["last"] = (0.5 if hush else 1) * (nxt is None)
            if x.vowel in "aiueo":
                f.update(alone=not x.consonant, first=i == 0, before_last=i == len(m) - 2, before_tsu=nxt == "cl", before_n=nxt == "N")
            yield [float(v) for v in f.values()], x.vowel_length * 1000


def melody(groups, usual):
    for g in groups:
        falls = 0
        for i, (accent, p) in enumerate(g):
            for j, x in enumerate(p):
                f = dict.fromkeys(MELODY, 0.0)
                d = j + 1 - accent
                f.update(top=1, fall=falls, phrase=i, end=i == len(g) - 1 and j == len(p) - 1)
                if not j:
                    f["low" if d else "low_accent"] = 1
                elif j == 1 and accent != 1:
                    f["second"] = 1
                if j and not d:
                    f["accent"] = 1
                if d > 0:
                    f[f"after{min(d, 3)}"] = 1
                if x.pitch > 0:
                    yield [float(v) for v in f.values()], 12 * math.log2(math.exp(x.pitch) / usual)
            falls += accent < len(p)


def main():
    base, sentences, params, voice = map(pathlib.Path, sys.argv[1:5])
    synth = refs.synthesizer(base)
    style = int(sys.argv[5]) if len(sys.argv) > 5 else 3
    said = {}
    for line in sentences.read_text(encoding="utf8").splitlines():
        if line.strip() and line[0] != "#":
            name, text = line.split(maxsplit=1)
            said[name] = query(synth, text, style)
    old = voice.read_text(encoding="utf8").splitlines()
    usual = float(next(x for x in old if x.startswith("pitch ")).split()[1])
    out = []
    for title, rows in (("rhythm", rhythm), ("melody", lambda q: melody(q, usual))):
        X, y = map(np.array, zip(*[r for n, q in said.items() if n[0] == "t" for r in rows(q)]))
        w = np.linalg.lstsq(X, y, rcond=None)[0]
        Xv, yv = map(np.array, zip(*[r for n, q in said.items() if n[0] == "v" for r in rows(q)]))
        print(f"{title}: off by {np.sqrt(np.mean((X @ w - y) ** 2)):.1f}, v {np.sqrt(np.mean((Xv @ w - yv) ** 2)):.1f} of {yv.std():.1f}")
        out.append(f"{title} " + " ".join(f"{v:.3g}" for v in w))
    length = {}
    for q in said.values():
        for x in (x for g in q for _, p in g for x in p if x.consonant):
            length.setdefault(x.consonant, []).append(x.consonant_length * 1000)
    mean = {c: float(np.mean(v)) for c, v in length.items()}
    glide = np.mean([v - mean[c[:-1]] for c in length if len(c) == 2 and c[-1] == "y" for v in length[c]])
    out.append("hold " + " ".join(f"{mean.get(c, 70):.3g}" for c in CONS) + f" {glide:.3g}")
    p = json.loads(params.read_text())
    out.append("timing " + " ".join(f"{p[k] * 1000:.3g}" for k in ("burst_k", "burst_t")) +
               f" {p['vot'] * 1000:.3g} {p['end'] * 1000:.3g} {p['glide'] * 1000:.3g} {p['hiss']:.3g}")
    names = {x.split()[0] for x in out}
    keep = [x for x in old if x.split()[0] not in names]
    voice.write_text("\n".join(keep + out) + "\n", encoding="utf8", newline="\n")


if __name__ == "__main__":
    main()
