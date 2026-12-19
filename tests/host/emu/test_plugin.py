#!/usr/bin/env python3
"""GUI smoke test of the emulator plugin (opens a window for ~15 s).

Launches tools/cache/emulator/build/cardputer-emu with emu/build/libczbridge.dylib,
drives it with CZ_SCRIPT (physical-keyboard SDL events + clicks on the skin),
and checks from the logs that QEMU started, guest frames arrived and were rendered
by LVGL, and that injected keys reached the guest (input ring consumed, LCD
changed).  Also tries to capture the emulator window with `screencapture -l`.

usage: test_plugin.py [-k kernel8.img] [--out DIR]
Only the processes started here are terminated.
"""
import argparse
import os
import re
import signal
import subprocess
import sys
import time

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
EMU = os.path.join(REPO, "tools", "cache", "emulator", "build", "cardputer-emu")
PLUGIN = os.path.join(REPO, "emu", "build", "libczbridge.dylib")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--kernel", default=os.environ.get("CZ_KERNEL", os.path.join(REPO, "build", "default", "kernel8.img")))
    ap.add_argument("--out", default=os.path.join(REPO, "build", "emu", "plugin-test"))
    ap.add_argument("--seconds", type=float, default=15)
    ap.add_argument("--emulator", default=EMU, help="cardputer-emu executable or .app bundle")
    a = ap.parse_args()
    emu = a.emulator[:-1] if a.emulator.endswith("/") else a.emulator
    if emu.endswith(".app"):
        emu = os.path.join(emu, "Contents", "MacOS", "cardputer-emu")
    os.makedirs(a.out, exist_ok=True)
    for f in (emu, PLUGIN, a.kernel):
        if not os.path.exists(f):
            print(f"missing {f} (run emu/build.sh / build the kernel)")
            return 1
    shots = [os.path.join(a.out, n) for n in ("lcd_boot.png", "lcd_keys.png", "lcd_skin.png")]
    script = "; ".join([
        "sleep 5", "stats", f"lcdshot {shots[0]}",
        "key Right", "key Right", "sleep 1", f"lcdshot {shots[1]}",   # physical keyboard path
        "skinkey fn", "skinkey z", "skinkey fn", "sleep 1",          # skin click path (Fn+Z = Left)
        f"lcdshot {shots[2]}", "stats", f"sleep {max(1, a.seconds - 8)}", "quit"])
    env = dict(os.environ, CZ_KERNEL=os.path.abspath(a.kernel), CZ_SD=os.environ.get("CZ_SD", "none"),
               CZ_SCRIPT=script, CZ_SERIAL_ECHO="1", CZ_KEY_TRACE="1", CZ_SSH_PORT="0",
               CZ_SERIAL_LOG=os.path.join(a.out, "serial.log"))
    log_path = os.path.join(a.out, "emulator.log")
    for s in shots:
        if os.path.exists(s):
            os.remove(s)
    with open(log_path, "w") as log:
        p = subprocess.Popen([emu, PLUGIN], stdout=log, stderr=subprocess.STDOUT, env=env, stdin=subprocess.DEVNULL)
    win_png = os.path.join(a.out, "window.png")
    captured = "not attempted"
    time.sleep(7)
    winid = os.path.join(REPO, "build", "emu", "winid")
    src = os.path.join(REPO, "tests", "host", "emu", "winid.swift")
    if not os.path.exists(winid) and subprocess.run(["swiftc", "-O", src, "-o", winid],
                                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        winid = None
    if winid:
        wid = ""
        for owner in ("cardputer-emu", "M5CardputerZero"):   # plain binary / .app bundle
            wid = wid or subprocess.run([winid, owner], stdout=subprocess.PIPE, text=True).stdout.strip()
        if wid:
            r = subprocess.run(["screencapture", "-x", "-o", f"-l{wid}", win_png], stderr=subprocess.PIPE, text=True)
            captured = win_png if r.returncode == 0 and os.path.exists(win_png) else f"failed: {r.stderr.strip()}"
        else:
            captured = "window not found"
    try:
        p.wait(a.seconds + 20)
    except subprocess.TimeoutExpired:
        p.send_signal(signal.SIGTERM)
        p.wait(5)
    time.sleep(1.5)   # the QEMU watchdog reaps orphans within ~1 s
    text = open(log_path, errors="replace").read()

    fails = []

    def check(cond, what):
        print(("PASS " if cond else "FAIL ") + what)
        if not cond:
            fails.append(what)

    check("[EMU] Loaded:" in text and "App keyboard driver loaded" in text, "emulator loaded the plugin")
    check(re.search(r"QEMU started \(pid \d+", text) is not None, "QEMU started")
    check("first frame from guest" in text, "guest frames arrived")
    stats = re.findall(r"stats: guest frame_seq (\d+), frames received (\d+), canvas updates (\d+), "
                       r"lvgl refreshes (\d+), keys sent (\d+), input ring head (\d+) tail (\d+)", text)
    check(len(stats) == 2, "stats reported")
    if len(stats) == 2:
        s = [int(x) for x in stats[1]]
        check(s[2] > 0 and s[3] > 0, f"frames rendered (canvas updates {s[2]}, LVGL refreshes {s[3]})")
        check(s[4] >= 6 and s[5] >= 6 and s[5] == s[6], f"keys injected and consumed by the guest "
              f"(sent {s[4]}, ring head {s[5]} tail {s[6]})")
    check("skin matrix (3,2) down" in text and "skin modifier fn on" in text, "skin clicks -> matrix events")
    check("key down code 106" in text, "physical Right -> CZ_KEY_RIGHT")
    exist = [os.path.exists(x) for x in shots]
    check(all(exist), "LCD screenshots written")
    if all(exist):
        b = [open(x, "rb").read() for x in shots]
        check(b[0] != b[1], "LCD changed after physical keys")
        check(b[1] != b[2], "LCD changed after skin keys")
    check("shutting down" in text, "plugin cleaned up on quit")
    check(p.returncode == 0, f"emulator exit code {p.returncode}")
    left = subprocess.run(["pgrep", "-f", "qemu-system-aarch64.*czemu-"], stdout=subprocess.PIPE, text=True).stdout
    mine = [l for l in left.split() if l]
    qpid = re.findall(r"QEMU started \(pid (\d+)", text)
    check(not (set(qpid) & set(mine)), "QEMU terminated with the emulator")
    print(f"window capture: {captured}")
    print(f"logs: {log_path}; LCD shots: {', '.join(shots)}")
    print(f"{len(fails)} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
