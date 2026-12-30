"""The apps on top of the basic set: czgit, Bambuddy, the tour, the V3D benchmark, Shader Lab."""
import os
import re
import subprocess
import sys
import time

from czlib import test, check, image_diff, image_stats, wav_analysis
from test_shell import shell_session

ELF = ["bambuddy", "chimera", "v3dbench"]
IDS = ELF + ["czgit", "shaderlab", "tour"]


@test("more-apps", "ui")
def more_apps(ctx):
    """They are listed and open; their shell commands work."""
    g = shell_session(ctx, "more-apps", sd=ctx.sd_image("more-apps", no_music=True))
    try:
        out = g.cmd("app list", timeout=5)
        base = ctx.artifact("more-apps-home.png")
        for i in ELF:
            g.cmd(f"elf allow {i} all")
        g.cmd("app home")
        time.sleep(1.0)
        g.shot(base)
        for i in IDS:
            check(f" {i} " in out, f"{i} not in `app list`: {out!r}")
            m0 = g.mark()
            g.serial(f"app {i}\n")
            g.wait(rf"app {i} started", 5, start=m0)
            time.sleep(1.5)
            p = ctx.artifact(f"app-{i}.png")
            g.shot(p)
            colours, _ = image_stats(p)
            check(colours >= 2 and image_diff(base, p) > 0.02, f"{i}: screen blank or unchanged")
            m0 = g.mark()
            g.key("HOME")
            g.wait(r"app launcher started", 5, start=m0)
        # the benchmark from the shell: without the chip it says so
        g.cmd("mkdir -p /sd/apps/data/v3dbench")
        g.cmd("echo scene 4 40 > /sd/apps/data/v3dbench/run.txt")
        m0 = g.mark()
        g.serial("app v3dbench\n")
        g.wait("app v3dbench started", 5, start=m0)
        time.sleep(1.5)
        out = g.cmd("cat /sd/apps/data/v3dbench/result.txt")
        check("no V3D hardware" in out and "done, 1 failed" in out, f"v3dbench run.txt: {out!r}")
        g.key("HOME")
        time.sleep(1.0)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return ", ".join(IDS)


def voice_quiet(ctx, g, what):
    """Wait until CHIMERA's voice thread sleeps: the sound has died away."""
    def busy():                     # its CPU time (ms)
        m = re.search(r"chimera voic\S*\s+\S+\s+\d+\s+\d+\s+(\d+)", g.cmd("ps"))
        check(m, "no voice thread in `ps`")
        return int(m.group(1))
    for _ in range(40):
        a = busy()
        time.sleep(0.5)
        if busy() == a:
            return
    g.shot(ctx.artifact("chimera-loud.png"))
    check(False, f"{what}: the voice goes on (chimera-loud.png)")


@test("chimera", "ui")
def chimera(ctx):
    """The voice app: a note, a sentence, romaji, a song, a beat and every picture; silent and asleep afterwards."""
    wav = ctx.artifact("chimera.wav")
    g = shell_session(ctx, "chimera", sd=ctx.sd_image("chimera", no_music=True), audio=wav)
    try:
        def shot(name):
            p = ctx.artifact(f"chimera-{name}.png")
            g.shot(p)
            return p

        def quiet(what):
            voice_quiet(ctx, g, what)
        m0 = g.mark()
        g.serial("app chimera\n")
        g.wait("app chimera started", 5, start=m0)
        time.sleep(1.0)
        last = rest = shot("play")
        quiet("at the start")
        g.hold("d", True)
        time.sleep(1.5)
        note = shot("note")
        check(image_diff(rest, note) > 0.02, "a held key changes nothing on the screen")
        for i in range(5):
            g.key("v")
            time.sleep(0.5)
            p = shot(f"view{i}")
            check(image_diff(last, p) > 0.02, f"picture {i} looks like the one before")
            last = p
        g.hold("d", False)
        quiet("after the key")
        g.key("/")
        time.sleep(0.3)
        shot("keys")
        g.key("ESC")
        g.key("TAB")
        g.key("j")
        time.sleep(0.4)
        g.type("konnichiwa, matcha.\n")
        time.sleep(1.5)
        shot("romaji")
        quiet("after the sentence")
        for name in ("sing", "beat"):
            g.key("TAB")
            time.sleep(0.2)
            g.key("ENTER")
            time.sleep(2.0)
            shot(name)
            g.key("ENTER")
            quiet(name)
        m0 = g.mark()
        g.key("ESC")
        g.wait("app launcher started", 5, start=m0)
        time.sleep(0.5)
        check("chimera voic" not in g.cmd("ps"), "the voice's thread is left")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    a = wav_analysis(wav)
    check(a["peak"] > 3000 and a["active_s"] > 2, f"too little sound: {a}")
    return f"{a['active_s']:.1f} s of sound, peak {a['peak']}"


@test("chimera-own", "ui")
def chimera_own(ctx):
    """A voice and sentences with given times and pitches from the card; a broken line and a broken voice are left out."""
    # numbers made up for this test
    voice = ("name test\npitch 300\nbase child\nbody 0.65 1 2 4 0.2 0.1\nsource 8 0.1 0.6 0.02 0.4\n"
             "a 2 5.8 1.8 1.8 0.1 0.8 -0.2 0\ni 3.8 7.8 0.8 1.2 0 0.8 0.5 0\nu 2.6 7 0.8 0.5 0.4 0.2 0.3 0\n"
             "e 3.3 7 1.2 1.5 0 0.7 0.1 0\no 1.8 6.6 1.2 0.6 0.8 0.1 0 0\n"
             "open 0.5 0.1 0.31 0.4 0.3 0.35 0.2 0.03 0.7 0.5\nair 0.5 1 -0.5 0.2 0.1 -1 0.3 -1 0.1\nsound n,t ttX 6.3 ttY 9.7\n")
    said = ("日本の声\t300 ɲ,100,160,300,-1,- i,160,260,300,-1,n h,260,320,360,-1,- o,320,420,360,-1,n,0.9 n,420,500,350,-1,n "
            "n,500,560,320,-1,- o,560,680,320,-1,n | k,900,960,330,60,- o,960,1100,330,-1,n e,1100,1400,270,-1,n\n"
            "壊れた行\t300 k,1,2\n")
    files = {"voice.txt": voice, "readings.txt": said}

    def card(name, files):
        extra = []
        for f, text in files.items():
            p = ctx.artifact(f"{name}-{f}")
            with open(p, "w", encoding="utf8", newline="\n") as h:
                h.write(text)
            extra.append((p, f"apps/data/chimera/{f}"))
        return ctx.sd_image(name, settings=["app.chimera/voice=3"], no_music=True, extra=extra)
    wav = ctx.artifact("chimera-own.wav")
    g = shell_session(ctx, "chimera-own", sd=card("chimera-own", files), audio=wav)
    try:
        g.serial("app chimera\n")
        g.wait("readings.txt: not a reading: 壊れた行", 5)
        g.wait("app chimera started", 5, start=0)
        time.sleep(0.5)
        g.key("TAB")
        time.sleep(0.5)
        rest = ctx.artifact("chimera-own-rest.png")
        g.shot(rest)
        g.key("ENTER")
        time.sleep(0.8)
        said = ctx.artifact("chimera-own-said.png")
        g.shot(said)
        check(image_diff(rest, said) > 0.02, "nothing is said")
        voice_quiet(ctx, g, "after the sentence")
        for _ in range(4):          # the other three voices, and this one again
            g.key("n")
            time.sleep(0.4)
        again = ctx.artifact("chimera-own-again.png")
        g.shot(again)
        check("cannot be spoken" not in g.log, "a good line was refused")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    a = wav_analysis(wav)
    check(a["peak"] > 1000 and a["active_s"] > 0.7, f"too little sound: {a}")
    bad = {"voice.txt": voice.replace("0.65", "65")}
    g = shell_session(ctx, "chimera-bad", sd=card("chimera-bad", bad))
    try:
        g.serial("app chimera\n")
        g.wait("voice.txt: a line is missing or a number out of range", 5)
        time.sleep(1.0)
        g.shot(ctx.artifact("chimera-bad.png"))
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return f"{a['active_s']:.1f} s of sound, peak {a['peak']}"


@test("chimera-ja", "ui")
def chimera_ja(ctx):
    """Kanji are read with the model or the dictionary on the card (here small ones); without them, or with a broken one, kana are."""
    dic, lines = ctx.artifact("ja.dic"), ctx.artifact("chimera-ja-phrases.txt")
    fake = os.path.join(os.path.dirname(__file__), "..", "host", "chimera", "fake_dic.py")
    subprocess.run([sys.executable, "-I", fake, dic], check=True)
    with open(lines, "w", encoding="utf8", newline="\n") as h:
        h.write("コ'エガ/キコエマ'ス。\n私の声が三百三本聞こえます。\n")
    broken = ctx.artifact("ja-broken.dic")
    with open(broken, "wb") as h:
        h.write(b"CJD1" + b"\xff" * 400)
    model = ctx.artifact("yomi.gguf")
    subprocess.run([sys.executable, "-I", os.path.join(os.path.dirname(fake), "fake_yomi.py"), model], check=True)
    seen = []
    for name, d, to in (("chimera-ja", dic, "ja.dic"), ("chimera-ja-broken", broken, "ja.dic"),
                        ("chimera-ja-model", model, "chibi-yomi-int4.gguf"), ("chimera-ja-model-broken", broken, "chibi-yomi-int4.gguf")):
        extra = [(lines, "apps/data/chimera/phrases.txt"), (d, "apps/data/chimera/" + to)]
        wav = ctx.artifact(f"{name}.wav")
        g = shell_session(ctx, name, sd=ctx.sd_image(name, no_music=True, extra=extra), audio=wav)
        try:
            g.serial("app chimera\n")
            g.wait("app chimera started", 5, start=0)
            time.sleep(0.5)
            g.key("TAB")
            g.key("UP")         # the last line: kanji
            time.sleep(0.5)
            g.key("ENTER")
            time.sleep(1.0)
            g.shot(ctx.artifact(f"{name}-said.png"))
            voice_quiet(ctx, g, "after the kanji")
            if d is broken:
                g.wait(to + ": cannot be used", 5, start=0)
            else:
                check(to + ": cannot be used" not in g.log, f"{to} was refused")
                check(d is not model or "コエ'ガ/キコエ'マ_ス。" in g.log, "not read by the model")
                g.key("UP")     # kana with accents
                g.key("ENTER")
                time.sleep(0.5)
                voice_quiet(ctx, g, "after the kana")
            check(not g.faulted(), f"fault: {g.faulted()}")
        finally:
            g.stop()
        seen.append(wav_analysis(wav)["active_s"])
    check(seen[0] > 2.5, f"too little sound: {seen}")
    check(seen[2] > 0.8, f"too little sound with the model: {seen}")
    return "s of sound: dictionary {:.1f}, broken {:.1f}, model {:.1f}, broken {:.1f}".format(*seen)


@test("tour", "ui")
def tour(ctx):
    """apps/tour: the list, a sketch, the Python page and the keys, with or without the items for zcode and ZClaw."""
    ctx.require_symbols("tgl_preview", what="the tour")
    g = shell_session(ctx, "tour", sd=ctx.sd_image("tour", no_music=True))
    try:
        def shot(name):
            p = ctx.artifact(f"tour-{name}.png")
            g.shot(p)
            return p
        def differ(a, b, least):
            d = image_diff(a, b)
            check(d > least, f"{os.path.basename(b)}: {d:.3f} of the screen changed")
        m0 = g.mark()
        g.serial("app tour\n")
        g.wait("app tour started", 5, start=m0)
        time.sleep(1.0)
        home = shot("list")
        m0 = g.mark()
        g.key("ENTER")
        g.wait(r"tgl: running fire.c", 10, start=m0)
        for _ in range(10):                     # the CPU draws it here: a busy host takes seconds a frame
            time.sleep(1.0)
            if image_diff(home, shot("fire")) > 0.4:
                break
        differ(home, shot("fire"), 0.4)
        g.key("ESC")
        time.sleep(0.7)
        back = image_diff(home, shot("back"))
        check(back < 0.02, f"Esc: {back:.3f} of the list differs")
        g.key("UP")                             # the last item
        g.key("ENTER")
        time.sleep(0.5)
        keys = shot("keys")
        differ(home, keys, 0.05)
        g.key("ESC")
        # Python, sound, state, (the keys of ZClaw,) keys
        for k in ["UP"] * (4 if "zclaw" in ctx.info.apps else 3) + ["ENTER"]:
            g.key(k)
            time.sleep(0.2)
        time.sleep(2.0)
        differ(keys, shot("python"), 0.05)
        check("550 points" in g.cmd("python /tmp/mandel.py"), "the program of the Python page")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()


@test("shaderlab", "ui")
def shaderlab(ctx):
    """Shader Lab: each shader draws its own picture, equal on 1 and 4 cores; pause stops the drawing."""
    ctx.require_symbols("cz_parallel_for", what="Shader Lab")
    g = shell_session(ctx, "shaderlab", sd=ctx.sd_image("shaderlab", no_music=True))
    try:
        out = g.cmd("shaderlab bench 3", timeout=40, expect=r"Water .*\n")
        check(out.count("same picture") == 6, f"bench: {out!r}")
        m0 = g.mark()
        g.serial("shaderlab show 1 1\n")
        g.wait("app shaderlab started", 5, start=m0)
        shots = []
        for i in range(6):
            time.sleep(0.6)
            shots.append(ctx.artifact(f"shaderlab-{i + 1}.png"))
            g.shot(shots[-1])
            check(image_stats(shots[-1])[0] > 50, f"shader {i + 1}: too few colours")
            check(not i or image_diff(shots[-2], shots[-1]) > 0.05, f"shader {i + 1} looks like the one before")
            g.key("RIGHT")
        g.key("SPACE")
        time.sleep(0.6)
        a, b = ctx.artifact("shaderlab-pause1.png"), ctx.artifact("shaderlab-pause2.png")
        g.shot(a)
        time.sleep(0.6)
        g.shot(b)
        check(image_diff(a, b) < 0.002, "the picture moves while paused")
        g.key("DOWN")
        time.sleep(0.6)
        g.shot(b)
        check(image_diff(a, b) > 0.02, "keys do not work while paused")
        m0 = g.mark()
        g.key("ESC")
        g.wait("app launcher started", 5, start=m0)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "6 shaders, same pictures on 1 and 4 cores"
