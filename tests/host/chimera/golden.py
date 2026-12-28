#!/usr/bin/env python3
"""Turn the golden data of chimera-vocal-synth into the plain text that test_chimera.c reads.

  python3 -I tests/host/chimera/golden.py <chimera-vocal-synth checkout> <out dir>

It only reads the project's JSON and .f32 files; nothing of the project is run. The data was made by upstream's own
engine (crates/chimera/tests/golden/README.md). The port was checked against all of it; run.sh without this data runs
the tests that need none.
"""
import gzip
import json
import shutil
import sys
from pathlib import Path

ARTIC = ["jaw", "tbX", "tbY", "ttX", "ttY", "ttCurl", "root", "lipAp", "lipProt", "lipWidth", "labiodental", "velum",
         "larynx", "epilarynx", "ventricular", "lateral", "dorsum"]
KEYS = ARTIC + ["abduction", "closure", "breath", "f0", "vibrato"]
BODIES = ["male", "female", "child"]
SOURCE = ["f0", "glide", "pressure", "breathiness", "tension", "fry", "roughness", "vibratoDepth", "vibratoRate",
          "drift", "brightness", "voiced"]


def num(x):
    return repr(float(x))


def targets(t):
    return f"{len(t)} " + " ".join(f"{KEYS.index(k)} {num(v)}" for k, v in t.items())


def gesture(g):
    return " ".join([num(g[k]) for k in ("t0", "t1", "rampIn", "rampOut", "strength")] +
                    [num(g.get("speed") or 0), num(g.get("releaseHold") or 0), str(int(g.get("tag") or 0)),
                     (g.get("label") or "-").replace(" ", "_"), targets(g["targets"])])


def geometry(src, out):
    with open(out / "geometry.txt", "w", encoding="utf-8", newline="\n") as f:
        for c in json.load(open(src / "geometry.json", encoding="utf-8")):
            f.write(f"{BODIES.index(c['body'])} {' '.join(num(c['artic'][k]) for k in ARTIC)}\n")
            f.write(f"{len(c['grid'])} {' '.join(num(x) for row in c['grid'] for x in row)}\n")
            f.write(" ".join(num(x) for x in c["scalars"]) + "\n")
            for key in ("outer", "inner", "tongue", "velum", "upperLip", "lowerLip"):
                pts = c.get(key) or []
                f.write(f"{len(pts)} {' '.join(num(x) for x in pts)}\n")
            r = c["resample"]
            f.write(" ".join(num(x) for x in [r["phLen"], r["orLen"]] + r["ph"] + r["or"] + r["phMin"] + r["orMin"]))
            f.write("\n")


def voice(src, out):
    with open(out / "voice.txt", "w", encoding="utf-8", newline="\n") as f:
        for s in json.load(open(src / "voice.json", encoding="utf-8")):
            shutil.copyfile(src / f"voice-{s['name']}.f32", out / f"voice-{s['name']}.f32")
            f.write(f"{s['name']} {BODIES.index(s['body'])} {int(s['fsOut'])} {s['samples']} {len(s['ops'])}\n")
            for o in sorted(s["ops"], key=lambda o: o["at"]):
                op, at = o["op"], o["at"]
                if op == "gate":
                    f.write(f"{at} gate {num(o['level'])}\n")
                elif op == "source":
                    v = o["values"]
                    f.write(f"{at} source {len(v)} {' '.join(f'{SOURCE.index(k)} {num(x)}' for k, x in v.items())}\n")
                elif op == "artic":
                    f.write(f"{at} artic {int(o.get('tipFree', -1))} {targets(o['values'])}\n")
                elif op == "schedule":
                    f.write(f"{at} schedule {num(o['offset'])} {len(o['gestures'])}\n")
                    for g in o["gestures"]:
                        f.write(gesture(g) + "\n")
                elif op == "release":
                    f.write(f"{at} release {int(o['tag'])}\n")
                else:
                    f.write(f"{at} cancel\n")


SEG = {"ipa", "dur", "stress", "f0", "wordEnd", "componentStart"}  # the marks this port knows


def seg(s):
    return " ".join([s["ipa"], num(s.get("dur") or 0), num(s.get("f0") or 0), str(s.get("stress") or 0),
                     str(int(s.get("wordEnd") or 0)), str(int(s.get("componentStart") or 0))])


def segs(l):
    return f"{len(l)} " + " ".join(seg(s) for s in l)


def gestures(l):
    l = [g for g in l if g["strength"] > 1e-9]  # one rounding away from being dropped
    return f"{len(l)}\n" + "\n".join(gesture(g) for g in l) + "\n"


def syllable(s):
    return (f"{segs(s['onset'])} {segs([s['nucleus']])} {segs(s['coda'])} {int(s.get('melisma') or 0)} "
            f"{int(s.get('phraseEnd') or 0)}")


def planning(src, out):
    p = json.load(open(src / "planning.json", encoding="utf-8"))
    mood = {"statement": 0, "question": 1, "flat": 2, None: 0}
    with open(out / "planning.txt", "w", encoding="utf-8", newline="\n") as f:
        for u in p["utterances"]:
            o = u["opts"]
            if any(set(s) - SEG for s in u["segments"]):
                continue
            f.write(f"utterance {u['name'].replace(' ', '_')} {BODIES.index(o['body'])} {num(o['t0'])} "
                    f"{num(o.get('rate') or 1)} {num(o.get('f0') or 110)} {num(o.get('accent', 0.14))} "
                    f"{mood[o.get('intonation')]} {int(o.get('openEnd') or 0)} {segs(u['segments'])} "
                    f"{num(u['plan']['end'])} {gestures(u['plan']['gestures'])}")
        for s in p["songs"]:
            o = s["opts"]
            f.write(f"song {s['name'].replace(' ', '_')} {BODIES.index(o['body'])} {num(o['bpm'])} {num(o['t0'])} "
                    f"{num(o['vibrato'])} {len(s['notes'])}\n")
            for n in s["notes"]:
                f.write(f"{num(n['midi'])} {num(n['beats'])} {syllable(n['syl'])}\n")
            f.write(f"{num(s['plan']['end'])} {gestures(s['plan']['gestures'])}")
        for i, s in enumerate(p["sounds"]):
            for b in s["builds"]:
                o = b["o"]
                f.write(f"sound {s['id']} {BODIES.index(b['body'])} {num(o['f0'])} {num(o['len'])} {num(o['accent'])} "
                        f"{gestures(b['gestures'])}")


def text(src, out, up):
    with gzip.open(up / "public/data/cmudict.txt.gz", "rb") as d:
        (out / "cmudict.txt").write_bytes(d.read())
    with open(out / "text.txt", "w", encoding="utf-8", newline="\n") as f:
        for w in json.load(open(src / "phonetics-g2p.json", encoding="utf-8"))["words"]:
            for form in ("reduce", "full"):
                f.write(f"word\n{w['w']}\n{int(form == 'reduce')} {segs(w['dict'][form])}\n")
        for t in json.load(open(src / "phonetics-syllables.json", encoding="utf-8"))["lyrics"]:
            if "\n" not in t["text"]:
                f.write(f"lyrics\n{t['text']}\n{len(t['dict'])}\n")
                for s in t["dict"]:
                    f.write(f"{syllable(s)} {s['text'].replace(' ', '_') or '-'}\n")


def main():
    src = Path(sys.argv[1]) / "crates/chimera/tests/golden"
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    geometry(src, out)
    voice(src, out)
    planning(src, out)
    text(src, out, Path(sys.argv[1]))


main()
