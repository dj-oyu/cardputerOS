"""The apps on top of the basic set: czgit, Bambuddy, the tour, the V3D benchmark, Shader Lab."""
import os
import time

from czlib import test, check, image_diff, image_stats
from test_shell import shell_session

ELF = ["bambuddy", "v3dbench"]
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


@test("tour", "ui")
def tour(ctx):
    """apps/tour: the list, a sketch, the Python page and the keys, without zcode and ZClaw."""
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
        for k in ("UP", "UP", "UP", "ENTER"):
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
