"""lib/nn in the kernel: the reading model through the `yomi` command, on four cores and on one."""
import os
import re
import subprocess
import sys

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
