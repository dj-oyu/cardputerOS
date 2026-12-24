"""User apps on the SD card: list, start, install, replace, remove, bad packages (docs/modules/appmod.md)."""
import os
import struct
import subprocess
import sys
import time
import zlib

import mkimage
from czlib import ROOT, test, check, Fail, image_diff, image_stats
from test_shell import shell_session


def _build(ctx, *dirs):
    """Build test apps next to the artifacts: {id: package bytes}."""
    out = ctx.artifact("apps")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "buildapp.py"), "-B", ctx.build_dir, "-o", out,
                        *dirs], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
    check(r.returncode == 0 and "warning" not in r.stdout, "buildapp: " + r.stdout[-800:])
    return {f[:-4]: open(os.path.join(out, f), "rb").read() for f in os.listdir(out) if f.endswith(".app")}


def _patch(pkg, off, data):
    """The package with bytes replaced and a correct checksum."""
    b = bytearray(pkg)
    b[off:off + len(data)] = data
    b[16:20] = bytes(4)
    struct.pack_into("<I", b, 16, zlib.crc32(b))
    return bytes(b)


ABI, VERSION, IMP_OFF = 8, 88, 128       # header fields, see services/appmod/czapp.h


def _apps(g):
    return g.cmd("app list", timeout=5)


@test("userapps", "ui")
def userapps_start(ctx):
    """The apps of userapps/ are listed and open from the card; their shell commands work."""
    ctx.require_symbols("cz_appmod_rescan", what="user apps")
    ids = sorted(f[:-4] for f in os.listdir(os.path.join(ctx.build_dir, "apps")) if f.endswith(".app"))
    check(ids, "no user apps were built")
    check(not set(ids) & set(ctx.info.apps), "a user app is also built into the kernel")
    g = shell_session(ctx, "userapps", sd=ctx.sd_image("userapps", no_music=True))
    try:
        out = _apps(g)
        base = ctx.artifact("userapps-home.png")
        g.cmd("app home")
        time.sleep(1.0)
        g.shot(base)
        for i in ids:
            check(f"{i} " in out and "(SD card, " in out, f"{i} not in `app list`: {out!r}")
            m0 = g.mark()
            g.serial(f"app {i}\n")
            g.wait(rf"appmod: {i} \S+ loaded at", 5, start=m0)
            time.sleep(1.5)
            p = ctx.artifact(f"userapp-{i}.png")
            g.shot(p)
            colours, _ = image_stats(p)
            check(colours >= 2 and image_diff(base, p) > 0.02, f"{i}: screen blank or unchanged")
            m0 = g.mark()
            g.key("HOME")
            g.wait(r"app launcher started", 5, start=m0)
        if "bambuddy" in ids:
            check("bambuddy: url=" in g.cmd("bambuddy status"), "shell command of a user app")
            check("bambuddy [status" in g.cmd("help bambuddy"), "help for a user app's command")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return ", ".join(ids)


@test("tour", "ui")
def tour(ctx):
    """userapps/tour: the list, a sketch, the Python page and the keys, without zcode and ZClaw."""
    ctx.require_symbols("cz_appmod_rescan", "tgl_preview", what="the tour")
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
        g.wait(r"appmod: tour \S+ loaded at", 5, start=m0)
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


@test("userapps-install", "ui")
def userapps_install(ctx):
    """Install, start, replace and remove an app; damaged and incompatible packages are refused."""
    ctx.require_symbols("cz_appmod_rescan", what="user apps")
    pkgs = _build(ctx, "examples/hello", "tests/integration/apps/probe")
    hello = pkgs["hello"]
    sd = ctx.sd_image("userapps-install", no_music=True)
    imp = struct.unpack_from("<I", hello, IMP_OFF)[0]
    files = {
        "hello.app": hello,
        "hello2.app": _patch(hello, VERSION, b"2.0\0"),
        "damaged.app": hello[:-1] + bytes([hello[-1] ^ 1]),
        "short.app": hello[:-100],
        "newabi.app": _patch(hello, ABI, struct.pack("<I", 999)),
        "nosym.app": _patch(hello, imp, b"\1\2\3\4\5\6\7\1"),
        "text.app": b"this is not an app\n" * 20,
        "probe.app": pkgs["probe"],
    }
    for name, data in files.items():
        mkimage.sd_write(sd, "/" + name, data)
    check(mkimage.sd_list(sd, "/apps"), "mkimage put no apps on the card")
    mkimage.sd_remove(sd, "/apps/hello.elf")                            # the SDK example has the same id
    mkimage.sd_write(sd, "/apps/damaged.app", files["short.app"])      # must not disturb the scan
    g = shell_session(ctx, "userapps-install", sd=sd)
    try:
        for name, why in (("damaged", "checksum"), ("short", "incomplete"), ("newabi", "newer CardputerOS"),
                          ("nosym", r"needs another CardputerOS version (no "), ("text", "not an app package"),
                          ("missing", "cannot read")):
            out = g.cmd(f"app install /sd/{name}.app")
            check(why in out, f"install {name}: expected {why!r}: {out!r}")
        check("hello" not in _apps(g), "a refused app is listed")
        home = ctx.artifact("userapps-before.png")
        g.shot(home)

        check("installed hello 1.0" in g.cmd("app install /sd/hello.app"), "install")
        time.sleep(0.5)
        after = ctx.artifact("userapps-after.png")
        g.shot(after)
        check(image_diff(home, after) > 0.001, "the launcher does not show the new app")
        check("not loaded" in g.cmd("app info hello"), "app info before the start")
        g.serial("app hello\n")
        g.wait("app hello started", 5)
        time.sleep(0.5)
        g.key("UP")
        g.key("UP")
        time.sleep(0.5)
        g.shot(ctx.artifact("userapp-hello.png"))
        check("Hello, Bob! count=2" in g.cmd("hello Bob"), "the command and the app share their data")
        m0 = g.mark()
        g.key("HOME")
        g.wait("app launcher started", 5, start=m0)

        check("installed hello 2.0" in g.cmd("app install /sd/hello2.app"), "replace")
        check("count=0" in g.cmd("hello"), "the new version is loaded afresh")
        check("version: 2.0" in g.cmd("app info hello") and _apps(g).count("hello ") == 1, "one entry, new version")
        check("removed hello" in g.cmd("app remove hello"), "remove")
        check("hello" not in _apps(g) and "not found" in g.cmd("hello"), "gone after remove")
        check("built in" in g.cmd("app remove settings"), "a built-in app cannot be removed")

        g.cmd("app install /sd/probe.app")
        out = g.cmd("probe", timeout=15, expect=r"check=\d+")
        check("check=0" in out, f"loader probe failed: {out!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
        m0 = g.mark()
        g.serial("probe crash\n")
        g.wait(r"PC is in user app probe at offset 0x[0-9a-f]+", 8, start=m0)
    finally:
        g.stop()
    check(mkimage.sd_read(sd, "/apps/hello.app") is None, "hello.app still on the card")
    check(mkimage.sd_read(sd, "/apps/probe.app") == pkgs["probe"], "installed file differs")
    return "6 bad packages refused; install, replace, remove, crash report ok"


@test("shaderlab", "ui")
def shaderlab(ctx):
    """Shader Lab: each shader draws its own picture, equal on 1 and 4 cores; pause stops the drawing."""
    ctx.require_symbols("cz_appmod_rescan", "cz_parallel_for", what="user apps")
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
