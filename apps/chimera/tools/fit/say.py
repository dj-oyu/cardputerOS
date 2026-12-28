#!/usr/bin/env python3
"""Make the files with which the app speaks Japanese sentences like the reference voice.

    say.py <voicevox directory> <lib> <text file> <params.json> <out directory> [--name NAME] [--style ID]

Reads a sentence from every line of the text file (kanji too) and writes voice.txt (the voice fit.py found) and readings.txt
(every sound's time and pitch). Copy both to /sd/apps/data/chimera. VOICEVOX gives the readings, times and pitches, and its
sound how loud every mora is; the sound itself is not kept. Nothing it writes belongs in the repository."""
import argparse
import io
import math
import multiprocessing as mp
import pathlib

import numpy as np

import fit
import refs

LEAD = 0.1  # s before the first sound


def reading(text, s, usual):
    if not len(s):
        raise SystemExit(f"nothing to say: {text}")
    shift, phrase, out = LEAD - s[0].t0, s[0].phrase, []
    for q in s:
        if q.phrase != phrase:
            out.append("|")
            phrase = q.phrase
        flags = "p" * q.palatal + "w" * q.whispered + "n" * q.nucleus
        vot = f"{q.vot * 1000:.1f}" if q.vot >= 0 else "-1"
        breath = f",{q.level:.2f}" if q.nucleus and q.level > 0 else ""
        out.append(f"{q.ipa.decode()},{(q.t0 + shift) * 1000:.1f},{(q.t1 + shift) * 1000:.1f},{q.hz:.1f},{vot},{flags or '-'}{breath}")
    return f"{text}\t{usual:.0f} {' '.join(out)}\n"


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("voicevox", type=pathlib.Path)
    a.add_argument("lib", help="the engine, as for fit.py")
    a.add_argument("text", type=pathlib.Path)
    a.add_argument("params", type=pathlib.Path)
    a.add_argument("out", type=pathlib.Path)
    a.add_argument("--name", default="own", help="shown by the app, up to 11 letters")
    a.add_argument("--style", type=int, default=3)
    a = a.parse_args()
    fit.setup(None, a.lib)
    p = fit.load(a.params)
    value = dict(zip(fit.NAMES, p))
    synth = refs.synthesizer(a.voicevox)
    texts = []
    for x in a.text.read_text(encoding="utf-8-sig").splitlines():
        x = x.strip().replace("\t", " ")
        if x and x[0] != "#":
            q = synth.create_audio_query(x, a.style)
            fit.refer(len(texts), refs.segments(q), io.BytesIO(synth.synthesis(q, a.style)))
            texts.append(x)
    with mp.get_context("fork").Pool(fit.WORKERS) as pool:  # how loud every mora is: heard in the reference
        levels = pool.map(fit.levels_of, [(p, i) for i in range(len(texts))])
    said = [fit.sounds(fit.REFS[i][0], fit.timing(p), x) for i, x in enumerate(levels)]
    usual = round(math.exp(np.mean([math.log(q.hz) for s in said for q in s if q.nucleus and q.hz > 0])))
    a.out.mkdir(parents=True, exist_ok=True)
    row = lambda names: " ".join(f"{value[n]:.4g}" for n in names)
    voice = [f"name {a.name[:11]}", "base child", f"pitch {usual}", f"body {row(fit.NAMES[:6])}",
             f"source {row(fit.NAMES[6:11])}"] + [f"{v} {row(f'{v}.{k}' for k in fit.VOWEL)}" for v in "aiueo"]
    voice += [f"open {row(fit.OPEN)}", f"air {row(fit.AIR)}"]
    for g, (ipas, _, keys) in fit.GROUPS.items():
        if keys:
            voice.append(f"sound {','.join(ipas)} " + " ".join(f"{fit.KEYS[k][0]} {value[f'{g}.{fit.KEYS[k][0]}']:.4g}" for k in keys))
    (a.out / "voice.txt").write_text("\n".join(voice) + "\n", encoding="utf8", newline="\n")
    (a.out / "readings.txt").write_text("".join(reading(x, s, usual) for x, s in zip(texts, said)), encoding="utf8", newline="\n")
    print(f"{len(said)} sentences, usual pitch {usual} Hz -> {a.out}")


if __name__ == "__main__":
    main()
