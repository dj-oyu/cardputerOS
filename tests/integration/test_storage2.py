"""The SD card as a removable disk (GPT, pulling and exchanging it) and large files in the Files app."""
import os
import re
import shutil
import sys
import time

from czlib import test, check, image_diff, image_stats, read_png, ROOT
import mkimage
from test_shell import shell_session

sys.path.insert(0, os.path.join(ROOT, "tests", "host", "storage"))
import mkgpt  # noqa: E402

GONE = r"SD card removed"


def _tree(ctx, name, files):
    d = os.path.join(ctx.art, "sd", name)
    shutil.rmtree(d, ignore_errors=True)
    for path, text in files.items():
        os.makedirs(os.path.dirname(os.path.join(d, path)), exist_ok=True)
        with open(os.path.join(d, path), "w") as f:
            f.write(text)
    return d


def _gpt(ctx, name, mib, specs):
    out = os.path.join(ctx.art, "sd", name + ".img")
    return out, mkgpt.make(out, mib, specs)


def _pull(g):
    g.emu.sdcard("eject")


def _put(g, image=None):
    g.emu.sdcard("insert" + (f" '{image}'" if image else ""))


@test("gpt", "sd")
def sd_gpt(ctx):
    """GPT cards: the partition with CardputerOS on it becomes /sd, not the EFI one before it; a damaged primary
    table is read from the backup; writes go to the right place."""
    ctx.require_symbols("sd_part_scan", what="GPT")
    sysd = _tree(ctx, "gpt-sys", {"system/settings.ini": "audio.volume=41\n", "hello.txt": "on the data partition\n"})
    efi = _tree(ctx, "gpt-efi", {"EFI/BOOT/readme.txt": "esp\n"})
    sd, parts = _gpt(ctx, "gpt", 256, [f"esp:64:{efi}", "linux:16", f"data:0:{sysd}"])
    with open(sd, "rb") as f:
        esp = f.read((parts[0][2] + 1) * 512)
    g = shell_session(ctx, "gpt-1", sd=sd)
    try:
        out = g.cmd("sd")
        check("partition table: GPT\n" in out.replace("\r", "") and re.search(r"sd0p3 .*/sd", out), f"`sd`: {out!r}")
        check("on the data partition" in g.cmd("cat /sd/hello.txt"), "wrong partition mounted")
        check("41" in g.cmd("cfg get audio.volume")[20:], "settings.ini of the data partition not read")
        g.cmd("mkdir /sd/made; cp /sd/hello.txt /sd/made/copy.txt; sync")
        check("EFI" in g.cmd("sd eject; sd mount sd0p1; ls /sd"), "`sd mount sd0p1` does not show the ESP")
        g.cmd("sd eject")
    finally:
        g.stop()
    with open(sd, "rb") as f:
        check(f.read(1 << 20) == esp[:1 << 20], "the partition table changed")
    with open(sd, "r+b") as f:                 # one bit in the primary header
        f.seek(512 + 40)
        b = f.read(1)
        f.seek(512 + 40)
        f.write(bytes([b[0] ^ 1]))
    g = shell_session(ctx, "gpt-2", sd=sd)
    try:
        out = g.cmd("sd")
        check("GPT (backup copy)" in out and re.search(r"sd0p3 .*/sd", out), f"`sd` with a bad primary: {out!r}")
        check("on the data partition" in g.cmd("cat /sd/made/copy.txt"), "file written before is missing")
    finally:
        g.stop()
    return "ESP + Linux + data: data mounted; backup table used when the primary is damaged"


@test("hotplug", "sd")
def sd_hotplug(ctx):
    """The card is pulled, put back, ejected and exchanged for another one (QMP): commands fail cleanly and soon,
    the user is told, /sd comes back by itself, and the settings do not land on the other card."""
    ctx.require_symbols("cz_sd_eject", what="removable SD card")
    a = ctx.sd_image("hot-a", settings=["hot.a=1"])
    theirs = "their.own=77\naudio.volume=12\n"
    other = _tree(ctx, "hot-other", {"system/settings.ini": theirs, "other.txt": "the other card\n"})
    b, _ = _gpt(ctx, "hot-b", 128, [f"data:0:{other}"])
    g = shell_session(ctx, "hotplug", sd=a)
    try:
        g.wait_quiet(2, 15)
        check("mounted" in g.cmd("sd"), "not mounted at boot")
        m = g.mark()
        _pull(g)
        time.sleep(1.5)
        t0 = time.time()
        out = g.cmd("ls /sd/music", timeout=10, expect=r"(?i)no such|no card|error|removed")
        took = time.time() - t0
        check(took < 3, f"`ls` on a missing card took {took:.1f} s")
        check(g.wait(GONE, 5, start=m), "no notification of the removal")
        check("no card" in g.cmd("sd"), "`sd` still sees a card")
        g.cmd("cfg set hot.b 2")
        g.wait_quiet(1, 6)
        m = g.mark()
        _put(g)
        time.sleep(2.2)
        out = g.cmd("ls /sd/system")
        check("settings.ini" in out, f"not mounted again by an access: {out!r}")
        check(g.wait(r"SD card mounted", 5, start=m), "no notification of the insertion")
        out = g.cmd("cat /sd/system/settings.ini", timeout=8)
        check("hot.a=1" in out and "hot.b=2" in out, f"setting changed without a card not saved: {out[-300:]!r}")
        check("ejected" in g.cmd("sd eject", expect=r"ejected: the card can"), "eject failed")
        check("system" not in g.cmd("ls /sd")[8:], "/sd is still there after eject")
        _pull(g)
        _put(g, b)
        out = g.cmd("sd mount", expect=r"mounted")
        check(g.wait(r"Another card", 5), "not told that it is another card")
        check("the other card" in g.cmd("cat /sd/other.txt"), "other card not readable")
        g.cmd("cfg set hot.c 3")
        time.sleep(6)
        g.cmd("cfg save")
        out = g.cmd("cat /sd/system/settings.ini")
        check("their.own=77" in out and "hot." not in out, f"settings written to another card: {out!r}")
        g.cmd("sd eject", expect=r"ejected: the card can")
        _pull(g)
        text = (mkimage_read(b, "/system/settings.ini") or b"").decode()
        check(text == theirs, f"settings.ini of the other card changed: {text!r}")
        _put(g, a)
        g.cmd("sd mount", expect=r"/sd (is )?mounted")
        time.sleep(1.5)
        out = g.cmd("cat /sd/system/settings.ini")
        check("hot.c=3" in out, f"setting not saved when its card came back: {out[-300:]!r}")
        check("sdmedia" in g.cmd("ps"), "no sdmedia thread")
        check(g.alive() and not g.faulted(), "guest died")
    finally:
        g.stop()
    return f"pulled: error after {took:.1f} s; put back, ejected, exchanged; the other card's settings untouched"


def mkimage_read(img, path):
    """A file from the first partition of a GPT image."""
    import subprocess
    r = subprocess.run(["mtype", "-i", f"{img}@@{2048 * 512}", "::" + path], stdout=subprocess.PIPE,
                       env=dict(os.environ, MTOOLS_SKIP_CHECK="1"))
    return r.stdout if r.returncode == 0 else None


@test("pull_busy", "sd")
def sd_pull_busy(ctx):
    """The card is pulled while music plays from it and while a file is copied onto it."""
    ctx.require_symbols("cz_sd_eject", "cz_player_play_file", what="removable SD card, player")
    big = os.path.join(ctx.art, "sd", "big.bin")
    with open(big, "wb") as f:
        f.write(os.urandom(1 << 20) * 24)
    sd = ctx.sd_image("busy", extra=[(big, "/big.bin")])
    g = shell_session(ctx, "pull-busy", sd=sd, audio=ctx.artifact("pull-busy.wav"))
    try:
        g.wait_quiet(2, 15)
        g.cmd("play /sd/music/02-chords.flac")
        time.sleep(1.5)
        m = g.mark()
        _pull(g)
        check(g.wait(GONE, 15, start=m), "the player did not run into the missing card")
        time.sleep(1)
        check("playing" not in g.cmd("np").lower().replace("not playing", ""), "still playing without a card")
        _put(g)
        g.cmd("sd mount", expect=r"/sd (is )?mounted")
        time.sleep(1.5)
        m = g.mark()
        g.serial("cp /sd/big.bin /sd/copy.bin\n")
        time.sleep(0.4)
        busy = "$ " not in g.since(m).split("copy.bin", 1)[-1]
        _pull(g)
        check(g.wait(GONE, 15, start=m), "the copy did not run into the missing card")
        g.wait_quiet(1, 5)
        check(re.search(r"(?i)cp:|error|no such device", g.since(m)), f"cp said nothing: {g.since(m)[-300:]!r}")
        _put(g)
        g.cmd("sd mount", expect=r"/sd (is )?mounted")
        out = g.cmd("ls -l /sd", timeout=8)
        check("big.bin" in out, f"card not usable afterwards: {out[-300:]!r}")
        g.cmd("rm /sd/copy.bin; cp /sd/system/version.txt /sd/after.txt; sync")
        check("CardputerOS" in g.cmd("cat /sd/after.txt"), "writing after it came back failed")
        g.cmd("sd eject", expect=r"ejected: the card can")
    finally:
        g.stop()
    check(b"CardputerOS" in (mkimage.sd_read(sd, "/after.txt") or b""), "file not on the image")
    return "playback stops, the copy fails" + ("" if busy else " (it had finished)") + ", the card works again"


@test("no_card_idle", "sd")
def sd_no_card_idle(ctx):
    """Without a card (never one, and after eject) nothing looks for one while idle; waking the display does."""
    ctx.require_symbols("cz_sd_eject", what="removable SD card")
    a = ctx.sd_image("idle", settings=["power.dim_s=0", "power.sleep_s=0"])
    g = shell_session(ctx, "no-card-idle", sd=a)
    try:
        g.wait_quiet(2, 15)
        def timers():                          # timer interrupts in 8 s
            n = [int(re.search(r"(\d+) timer IRQs", g.cmd("power")).group(1)) for _ in (0, time.sleep(8))]
            return n[1] - n[0]

        g.cmd("app files")
        time.sleep(1)
        with_card = timers()
        _pull(g)
        g.cmd("ls /sd/music", expect=GONE)
        time.sleep(3)
        without = timers()
        # put back while the display sleeps: waking it mounts the card
        g.power_button()
        time.sleep(2)
        _put(g)
        m = g.mark()
        time.sleep(1)
        g.power_button()
        check(g.wait(r"SD card mounted", 8, start=m), "waking the display did not find the card")
        # and pulled while it sleeps
        g.power_button()
        time.sleep(2)
        _pull(g)
        m = g.mark()
        g.power_button()
        check(g.wait(GONE, 8, start=m), "waking the display did not notice the missing card")
    finally:
        g.stop()
    check(without <= with_card * 1.1 + 5, f"timer interrupts in 8 s: {with_card} with a card, {without} without")
    return f"timer interrupts in 8 s: {with_card} with a card, {without} without; found and missed on wake-up"


@test("files-eject", "ui")
def ui_files_eject(ctx):
    """Files: Eject in the action menu, the card pulled while a folder is open, and put back."""
    ctx.require_symbols("cz_sd_eject", "fv_view", what="removable SD card, Files")
    sd = ctx.sd_image("files-eject")
    g = shell_session(ctx, "files-eject", sd=sd)
    shot = lambda n: g.shot(ctx.artifact(f"files-{n}.png"))  # noqa: E731
    try:
        g.wait_quiet(2, 15)
        g.cmd("app files")
        time.sleep(1)
        shot("list")
        g.key("TAB")
        time.sleep(0.5)
        g.key("UP")                             # the last entry
        time.sleep(0.4)
        shot("menu")
        g.key("ENTER")
        check(g.wait(r"ejected: the card can be pulled", 8), "Eject in the menu did nothing")
        time.sleep(1)
        shot("ejected")
        g.key("ENTER")
        time.sleep(1.5)
        shot("again")
        check(image_diff(ctx.artifact("files-list.png"), ctx.artifact("files-again.png")) < 0.05,
              "the list did not come back after Enter")
        m = g.mark()
        _pull(g)
        time.sleep(1.5)
        g.key("m")
        g.key("DOWN")
        g.key("ENTER")
        g.key("ENTER")
        check(g.wait(GONE, 8, start=m), "opening a folder did not notice the missing card")
        time.sleep(0.5)
        shot("removed")
        time.sleep(4)
        g.key("ESC")
        time.sleep(0.5)
        g.cmd("app files")
        time.sleep(1)
        shot("nocard")
        _put(g)
        time.sleep(2.5)
        g.key("ENTER")
        time.sleep(5)
        shot("back")
        check(image_diff(ctx.artifact("files-list.png"), ctx.artifact("files-back.png")) < 0.05,
              "the list did not come back with the card")
    finally:
        g.stop()
    return "ejected from the menu, mounted with Enter, pulled and put back"


@test("files-viewer", "ui")
def ui_files_viewer(ctx):
    """Files viewer: a 120 MB text (end, line, percent), a changed and a deleted file, hex, wide characters."""
    ctx.require_symbols("fv_view", "pg_scan", what="Files viewer")
    big = os.path.join(ctx.art, "sd", "lines.txt")
    n = 3000000
    with open(big, "w") as f:
        for i in range(0, n, 10000):
            f.write("".join(f"{k:07d} the quick brown fox jumps over it\n" for k in range(i + 1, i + 10001)))
    wide = os.path.join(ctx.art, "sd", "wide.txt")
    with open(wide, "w") as f:
        f.write("日本語の長い行です。折り返しても文字が欠けないことを確かめます。" * 6 + "\n")
        f.write("Mixed 日本語 and English words in one long line that has to wrap. " * 6 + "\n")
    folder = "/0"                              # sorted first
    sd = ctx.sd_image("viewer", size="512M", no_music=True,
                      extra=[(big, folder + "/1lines.txt"), (wide, folder + "/2wide.txt")])
    g = shell_session(ctx, "viewer", sd=sd)
    p = lambda name: ctx.artifact(f"viewer-{name}.png")  # noqa: E731

    def go(to):
        g.key("g")
        time.sleep(0.5)
        if to:
            g.type(to)
            time.sleep(0.3)
        return to

    def shot(name, wait=1.0):
        time.sleep(wait)
        g.shot(p(name))
        colours, ink = image_stats(p(name))
        check(ink > 0.02, f"{name}: nothing drawn")

    def same(a, b):                            # the text; the header may know more line numbers
        return read_png(p(a))[2][50:] == read_png(p(b))[2][50:]

    def settled(name):                         # counting is over: the same picture for 3 s
        last, t0 = None, time.time()
        while time.time() - t0 < 90:
            shot(name, 3)
            now = read_png(p(name))[2][50:]
            if now == last:
                return
            last = now
        check(False, f"{name}: still busy after 90 s")

    try:
        g.wait_quiet(2, 15)
        g.cmd("app files")
        time.sleep(1)
        g.key("ENTER")
        time.sleep(1)
        g.key("ENTER")
        shot("start")
        g.key("END")
        shot("end")
        check(image_diff(p("start"), p("end")) > 0.002, "End did not move")
        check("0 open" in g.cmd("sd"), "the viewer keeps the file open while it waits")
        go("50%")
        shot("ask", 0.2)
        g.key("ENTER")
        shot("half")
        go("2000000")
        g.key("ENTER")
        shot("counting", 0.6)
        settled("line")
        go("99999999")
        g.key("ENTER")
        settled("past")
        check(same("past", "end"), "a line past the end does not show the end")
        go("1")
        g.key("ENTER")
        shot("home")
        check(same("home", "start"), "line 1 does not show the start")
        g.key("PAGEDOWN")
        g.key("PAGEUP")
        shot("updown")
        check(same("home", "updown"), "page down + page up does not come back")
        # changed by another program, then deleted
        g.cmd("echo now it is short > /sd/0/1lines.txt", timeout=10)
        g.key("END")
        shot("changed")
        check(not same("changed", "updown"), "the old text is still shown after the file changed")
        g.cmd("rm /sd/0/1lines.txt")
        g.key("h")
        shot("gone")
        g.key("ESC")
        time.sleep(1)
        g.key("DOWN")
        g.key("ENTER")
        shot("wide")
        g.key("s")
        shot("wide-big")
        g.key("h")
        shot("hex")
        g.key("END")
        shot("hex-end")
        go("40")
        g.key("ENTER")
        shot("hex-40")
        check(g.alive() and not g.faulted(), "guest died")
    finally:
        g.stop()
    return f"{os.path.getsize(big) >> 20} MiB, {n} lines: end, 50%, line 2000000; changed and deleted meanwhile"
