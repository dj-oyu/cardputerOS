"""lib/nn in the kernel: the reading model through the `yomi` command, on four cores and on one."""
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import fetch_firmware  # noqa: E402
from czlib import Skip, test, check
from test_shell import shell_session

CHECK = "78ec7c25"      # of the first sentence: the same value tests/host/nn expects on the host


def heap_free(g):
    """KiB free in all heap pools together (`free`: name total used free largest peak)."""
    rows = re.findall(r"^\S+ +\d+ +\d+ +(\d+) +\d+ +\d+", g.cmd("free", timeout=5), re.M)
    check(rows, "`free` prints no pools")
    return sum(int(r) for r in rows)


@test("yomi", "nn")
def yomi(ctx):
    """A small model on the card reads a sentence: the same sums as on the host with 4 cores, 1 core and 16 bits; no model: a message."""
    model, text = ctx.artifact("yomi.gguf"), ctx.artifact("yomi.txt")
    fake = os.path.join(os.path.dirname(__file__), "..", "host", "chimera", "fake_yomi.py")
    subprocess.run([sys.executable, "-I", fake, model], check=True)
    with open(text, "w", encoding="utf8", newline="\n") as h:
        h.write("声が聞こえます。ア？\n" + "声が" * 30 + "\n")
    sd = ctx.sd_image("yomi", no_music=True, extra=[(model, "system/models/chibi-yomi-int4.gguf"), (text, "yomi.txt")])
    g = shell_session(ctx, "yomi", sd=sd)
    try:
        free = [heap_free(g)]
        seen = []
        for opts in ("-b", "-1 -b", "-f -b"):
            out = g.cmd(f"yomi {opts} -i /sd/yomi.txt", timeout=120, expect=r"selftest -?\d+")
            check("コエ'ガ/キコエ'マ_ス" in out and "selftest 0" in out, f"yomi {opts}: {out!r}")
            check("<bos> k1 o1 e3 g1 a1 <sp> k1 i1 k2 o2 e3 m1 a1 s1 u1 _ <eos>" in out, f"yomi {opts}: phonemes: {out!r}")
            sums = re.findall(r"(\d+) cores, check ([0-9a-f]{8})", out)
            check(len(sums) == 3, f"yomi {opts}: {len(sums)} sentences: {out!r}")
            if "-f" not in opts:
                check(sums[0][1] == CHECK, f"yomi {opts}: check {sums[0][1]}, on the host {CHECK}")
                seen.append([c for _, c in sums])
            check(sums[0][0] == ("1" if "-1" in opts else "4"), f"yomi {opts}: {sums[0][0]} cores")
        check(seen[0] == seen[1], f"4 cores and 1 differ: {seen}")
        free.append(heap_free(g))
        check(free[0] - free[1] < 64, f"memory kept: {free} KiB free")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    g = shell_session(ctx, "yomi-none", sd=ctx.sd_image("yomi-none", no_music=True, no_apps=True))
    try:
        out = g.cmd("yomi abc", timeout=10)
        check("no model" in out, f"without a model: {out!r}")
    finally:
        g.stop()
    return f"check {CHECK} on 4 cores and 1"


@test("yomi-card", "nn")
def yomi_card(ctx):
    """The model that tools/mkimage.py puts on a card reads kanji and English words. Skipped when it has not been downloaded."""
    for e in fetch_firmware.selected("models"):
        if not fetch_firmware.file_ok(os.path.join(fetch_firmware.DEFAULT_DEST, e[1]), e[3], e[4]):
            raise Skip(f"{e[1]} not downloaded (python3 tools/fetch_firmware.py --only models)")
    text = ctx.artifact("yomi-card.txt")
    with open(text, "w", encoding="utf8", newline="\n") as h:
        h.write("今日はいい天気ですね。\n変更をpushしました。\n")
    sd = ctx.sd_image("yomi-card", no_music=True, models=True, extra=[(text, "yomi.txt")])
    g = shell_session(ctx, "yomi-card", sd=sd)
    try:
        g.cmd("ls /sd/apps/data/chimera", timeout=5, expect="LICENSE-chibi-yomi.txt")
        out = g.cmd("yomi -b -i /sd/yomi.txt", timeout=120, expect=r"selftest -?\d+")
        kana = out.replace("'", "").replace("/", "").replace("_", "")
        check("キョーワ" in kana or "キョウワ" in kana, f"the first sentence: {out!r}")
        check("プッシュ" in kana, f"words.tsv is not used: {out!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "read with the real model"


TTS_CHECK = "b6099690"  # of the first sentence with the random voice model, as tests/host/nn prints it


@test("say", "nn")
def say(ctx):
    """A random voice model on the card: the same sound with 4 cores, 1 core and in a file; it plays; refusals; no memory kept."""
    here = os.path.join(os.path.dirname(__file__), "..", "host")
    yomi_model, model = ctx.artifact("say-yomi.gguf"), ctx.artifact("say-tts.gguf")
    subprocess.run([sys.executable, "-I", os.path.join(here, "chimera", "fake_yomi.py"), yomi_model], check=True)
    subprocess.run([sys.executable, "-I", os.path.join(here, "nn", "fake_tts.py"), model], check=True)
    text = ctx.artifact("say.txt")
    with open(text, "w", encoding="utf8", newline="\n") as h:
        h.write("声が聞こえます。ア？\n")
    sd = ctx.sd_image("say", no_music=True, extra=[(yomi_model, "system/models/chibi-yomi-int4.gguf"),
                                                   (model, "system/models/chibi-tts-int4.gguf"), (text, "say.txt")])
    g = shell_session(ctx, "say", sd=sd)
    try:
        free, seen = [heap_free(g)], []
        for opts in ("-b -n", "-1 -b -n", "-b -o /sd/say.wav", "-b"):
            out = g.cmd(f"say {opts} -i /sd/say.txt", timeout=120, expect=r"first sound after \d+ ms.*cores")
            sums = re.findall(r"(\d+) ms of sound: .*check ([0-9a-f]{8}), sound ([0-9a-f]{8})", out)
            check(len(sums) == 2, f"say {opts}: {out!r}")
            seen.append(sums)
        check(all(s == seen[0] for s in seen), f"not the same each time: {seen}")
        check(seen[0][0][1] == TTS_CHECK, f"check {seen[0][0][1]}, on the host {TTS_CHECK}")
        size = 44 + sum(int(ms) for ms, _, _ in seen[0]) * 48
        listed = g.cmd("ls -l /sd/say.wav", timeout=5)
        sizes = [int(v) for v in re.findall(r"\b\d{5,}\b", listed)]
        check(any(size <= v < size + 200 for v in sizes), f"the file has not {size} bytes: {listed!r}")
        check("voices are one two" in g.cmd("say -v three -n -i /sd/say.txt", timeout=20, expect="voices are.*"), "an unknown voice")
        check("nothing to read" in g.cmd("say -n ...", timeout=20, expect="nothing to read|usage"), "nothing to read")
        g.cmd("say -v one -o /sd/say.wav -i /sd/say.txt", timeout=30)
        g.serial("say -s 25 " + "ア。" * 60 + "\r")            # tens of seconds of sound
        time.sleep(2.5)
        g.serial("\x03")
        check("usage" in g.cmd("say -s 5 abc", timeout=5, expect="check values"), "a speed out of range")
        free.append(heap_free(g))
        check(free[0] - free[1] < 128, f"memory kept: {free} KiB free")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return f"check {TTS_CHECK} on 4 cores and 1, played and in a file"


@test("say-card", "nn")
def say_card(ctx):
    """The models that tools/mkimage.py puts on a card speak as on the device. Skipped when they have not been downloaded."""
    for e in fetch_firmware.selected("models"):
        if not fetch_firmware.file_ok(os.path.join(fetch_firmware.DEFAULT_DEST, e[1]), e[3], e[4]):
            raise Skip(f"{e[1]} not downloaded (python3 tools/fetch_firmware.py --only models)")
    text = ctx.artifact("say-card.txt")
    with open(text, "w", encoding="utf8", newline="\n") as h:
        h.write("こんにちは。\n")
    g = shell_session(ctx, "say-card", sd=ctx.sd_image("say-card", no_music=True, models=True, extra=[(text, "say.txt")]))
    try:
        g.cmd("ls /sd/system/models", timeout=5, expect="LICENSE-chibi-tts.txt")
        out = g.cmd("say -b -n -i /sd/say.txt", timeout=120, expect=r"first sound after \d+ ms.*cores")
        check("1152 ms of sound" in out and "check 75e4d1c0" in out, f"not the device's: {out!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "the device's check value"
