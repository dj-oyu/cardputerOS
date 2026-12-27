#!/usr/bin/env python3
"""Speak the sentences of a list with VOICEVOX and keep, for each, the sound and what was said when.

    refs.py <voicevox directory> <sentences.txt> <out directory> [style id, default 3: Zundamon, normal]

The directory holds dic/ (Open JTalk's dictionary), ort/lib/libvoicevox_onnxruntime.so and dl/0.vvm; run it with a Python
that has voicevox_core. A line of the list is "<name> <text>". Sound made with this voice needs the credit
"VOICEVOX:ずんだもん" wherever it is used. Nothing it writes belongs in the repository."""
import json
import math
import pathlib
import sys
import types

from voicevox_core.blocking import Onnxruntime, OpenJtalk, Synthesizer, VoiceModelFile

FRAME = 256 / 24000  # VOICEVOX rounds every sound to whole frames


def synthesizer(base):
    ort = Onnxruntime.load_once(filename=str(base / "ort/lib/libvoicevox_onnxruntime.so"))
    synth = Synthesizer(ort, OpenJtalk(str(base / "dic")), acceleration_mode="CPU", cpu_num_threads=8)
    with VoiceModelFile.open(str(base / "dl/0.vvm")) as model:
        synth.load_voice_model(model)
    return synth


def segments(q):
    """What a query says: [sound, start, end, pitch in Hz (0: none)]."""
    segs, t = [], 0.0

    def push(sound, seconds, hz):
        nonlocal t
        d = round(seconds / FRAME) * FRAME
        segs.append([sound, round(t, 5), round(t + d, 5), round(hz, 2)])
        t += d

    push("pau", q.pre_phoneme_length, 0)
    for phrase in q.accent_phrases:
        pause = phrase.pause_mora
        if isinstance(pause, dict):  # voicevox_core 0.17 leaves this one unconverted
            pause = types.SimpleNamespace(**pause)
        for m in list(phrase.moras) + ([pause] if pause else []):
            hz = math.exp(m.pitch) if m.pitch > 0 else 0
            if m.consonant:
                push(m.consonant, m.consonant_length, hz)
            push(m.vowel, m.vowel_length, hz)
    push("pau", q.post_phoneme_length, 0)
    return segs


def main():
    base, sentences, out = map(pathlib.Path, sys.argv[1:4])
    style = int(sys.argv[4]) if len(sys.argv) > 4 else 3
    out.mkdir(parents=True, exist_ok=True)
    synth = synthesizer(base)
    for line in sentences.read_text(encoding="utf8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, text = line.split(maxsplit=1)
        q = synth.create_audio_query(text, style)
        (out / f"{name}.wav").write_bytes(synth.synthesis(q, style))
        segs = segments(q)
        (out / f"{name}.json").write_text(json.dumps({"text": text, "segs": segs}, ensure_ascii=False), encoding="utf8")
        print(name, f"{segs[-1][2]:.2f} s", " ".join(s[0] for s in segs))


if __name__ == "__main__":
    main()
