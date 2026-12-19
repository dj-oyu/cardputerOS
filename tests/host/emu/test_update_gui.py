#!/usr/bin/env python3
"""GUI end-to-end test: an OS update over (emulated) USB in the CardputerZero emulator.

  1. SD image with kernel A (-k) in slot A; update package with kernel B (a second
     link of the same tree = another build id; built here unless --kernel-b).
  2. Emulator + plugin in firmware mode (CZ_FIRMWARE=1): the kernel comes from the card.
  3. Keys like a user: launcher `u` -> USB app, Down -> "Connect to PC", Enter, Enter (Yes).
  4. The PC: `tools/emu/usbhost.py --shm auto copy B.czu /update.czu` (connect, enumerate,
     copy, sync, eject, unplug).
  5. The USB app asks "Update CardputerOS ...?" -> Enter (Yes) -> install -> tryboot reboot.
  6. The emulator relaunches QEMU with tryboot.txt -> kernel8b.img, B commits, `version`
     prints "build: <B>, slot B"; afterwards os.txt on the card selects kernel8b.img.
LCD shots + window captures of the prompt and the final launcher in --out.

usage: test_update_gui.py [-k kernel8.img] [--kernel-b kernel8.img] [--out DIR]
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
sys.path.insert(0, os.path.join(REPO, "tools"))
sys.path.insert(0, os.path.join(REPO, "tools", "emu"))
import mkimage   # noqa: E402
import mkupdate  # noqa: E402
import usbhost   # noqa: E402

EMU = os.path.join(REPO, "tools", "cache", "emulator", "build", "cardputer-emu")
PLUGIN = os.path.join(REPO, "emu", "build", "libczbridge.dylib")


def window_capture(png):
    winid = os.path.join(REPO, "build", "emu", "winid")
    src = os.path.join(REPO, "tests", "host", "emu", "winid.swift")
    if not os.path.exists(winid) and subprocess.run(["swiftc", "-O", src, "-o", winid], stdout=subprocess.DEVNULL,
                                                    stderr=subprocess.DEVNULL).returncode:
        return "no swiftc"
    wid = ""
    for owner in ("cardputer-emu", "M5CardputerZero"):
        wid = wid or subprocess.run([winid, owner], stdout=subprocess.PIPE, text=True).stdout.strip()
    if not wid:
        return "window not found"
    r = subprocess.run(["screencapture", "-x", "-o", f"-l{wid.split()[0]}", png], stderr=subprocess.PIPE, text=True)
    return png if r.returncode == 0 and os.path.exists(png) else f"failed: {r.stderr.strip()}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--kernel", default=os.path.join(REPO, "build", "default", "kernel8.img"),
                    help="kernel A (slot A on the card)")
    ap.add_argument("--kernel-b", help="kernel B for the package (default: link the tree again into "
                                       "build/emu/update-kernel-b)")
    ap.add_argument("--out", default=os.path.join(REPO, "build", "emu", "update-test"))
    ap.add_argument("--emulator", default=EMU, help="cardputer-emu executable or .app bundle")
    ap.add_argument("--timeout", type=float, default=300)
    a = ap.parse_args()
    emu = a.emulator.rstrip("/")
    if emu.endswith(".app"):
        emu = os.path.join(emu, "Contents", "MacOS", "cardputer-emu")
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    for f in (emu, PLUGIN, a.kernel):
        if not os.path.exists(f):
            print(f"missing {f} (run emu/build.sh / build the kernel)")
            return 1
    kernel_a = os.path.abspath(a.kernel)
    if a.kernel_b:
        kernel_b = os.path.abspath(a.kernel_b)
    else:
        bdir = os.path.join(REPO, "build", "emu", "update-kernel-b")
        print(f"== building kernel B ({bdir}: same tree, new build id)")
        r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "build.py"), "-B", bdir, "-j8"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=REPO)
        if r.returncode:
            print(r.stdout[-1500:])
            return 1
        kernel_b = os.path.join(bdir, "kernel8.img")
    id_a = mkupdate.image_info(open(kernel_a, "rb").read())["build"]
    id_b = mkupdate.image_info(open(kernel_b, "rb").read())["build"]
    if id_a == id_b:
        print(f"kernel A and B have the same build id {id_a}")
        return 1
    img = os.path.join(out, "sd.img")
    pkg = os.path.join(out, "update-B.czu")
    r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "mkimage.py"), "--emu", "-B", out, "-k", kernel_a,
                        "-o", img, "--size", "64M", "--no-music", "--set", "update.commit_s=3"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=REPO)
    if r.returncode or not os.path.exists(img):
        print(r.stdout[-1500:])
        return 1
    mkupdate.make_package(kernel_b, pkg)
    print(f"kernel A {id_a} (slot A on {img}), package {pkg}: kernel B {id_b}")

    shots = {k: os.path.join(out, f"{k}.png") for k in
             ("1-launcher", "2-usb-app", "3-connect", "4-waiting-for-pc", "5-update-prompt", "6-final-launcher")}
    for p in list(shots.values()) + [os.path.join(out, x) for x in ("window-prompt.png", "window-final.png")]:
        if os.path.exists(p):
            os.remove(p)
    script = "; ".join([
        f"wait update: build {id_a}", "wait boot complete", "sleep 2", f"lcdshot {shots['1-launcher']}",
        "type u", "sleep 0.7", "key Return", "sleep 2", f"lcdshot {shots['2-usb-app']}",
        "key Down", "sleep 0.5", "key Return", "sleep 1", f"lcdshot {shots['3-connect']}",
        "key Return", "wait SD card exported", "sleep 1", f"lcdshot {shots['4-waiting-for-pc']}",
        "wait session ended", "sleep 2.5", f"lcdshot {shots['5-update-prompt']}", "sleep 2",
        "key Return",
        f"wait installed build {id_b}",
        r"wait \[czfw\] boot 2: tryboot\.txt -> kernel8b\.img \(tryboot\)",
        f"wait trial boot of build {id_b}", f"wait committed build {id_b}", "sleep 2",
        r"serial version\n", f"wait build: {id_b}, slot B", "sleep 1.5",
        f"lcdshot {shots['6-final-launcher']}", "sleep 2", "stats", "quit"])
    serial_log = os.path.join(out, "serial.log")
    if os.path.exists(serial_log):
        os.remove(serial_log)
    env = dict(os.environ, CZ_FIRMWARE="1", CZ_SD=img, CZ_KERNEL=kernel_a, CZ_SCRIPT=script,
               CZ_SCRIPT_TIMEOUT="120", CZ_SERIAL_ECHO="1", CZ_SSH_PORT="0", CZ_NET="0", CZ_AUDIO="0",
               CZ_SERIAL_LOG=serial_log, CZ_SERIAL_STDIN="0")
    log_path = os.path.join(out, "emulator.log")
    with open(log_path, "w") as log:
        p = subprocess.Popen([emu, PLUGIN], stdout=log, stderr=subprocess.STDOUT, env=env, stdin=subprocess.DEVNULL)
    print(f"== emulator pid {p.pid} (firmware mode), log {log_path}")

    def serial():
        try:
            return open(serial_log, errors="replace").read()
        except OSError:
            return ""

    fails, notes = [], []

    def check(cond, what):
        print(("PASS " if cond else "FAIL ") + what, flush=True)
        if not cond:
            fails.append(what)

    t_end = time.time() + a.timeout
    copied = None
    caps = {}
    try:
        # the PC side: once the device exports its card (and its "Waiting for the PC"
        # screen is captured), copy the package like a PC
        while time.time() < t_end and p.poll() is None and not os.path.exists(shots["4-waiting-for-pc"]):
            time.sleep(0.2)
        if "SD card exported" in serial():
            r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "emu", "usbhost.py"), "--shm", "auto",
                                "info"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            target = ["--shm", "auto"]
            if f"emulator: pid {p.pid}," not in r.stdout:      # another emulator is newer: address ours
                notes.append("--shm auto picked another emulator; used --pid")
                target = ["--pid", str(p.pid)]
            print(r.stdout.strip())
            cmd = [sys.executable, os.path.join(REPO, "tools", "emu", "usbhost.py")] + target + \
                ["copy", pkg, "/update.czu"]
            print("== PC: " + " ".join(os.path.relpath(x, REPO) if x.startswith(REPO) else x for x in cmd))
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
            print(r.stdout.strip())
            copied = r.returncode == 0 and "ejected and unplugged" in r.stdout
        for key, shot in (("prompt", shots["5-update-prompt"]), ("final", shots["6-final-launcher"])):
            while time.time() < t_end and p.poll() is None and not os.path.exists(shot):
                time.sleep(0.2)
            if p.poll() is None and os.path.exists(shot):
                caps[key] = window_capture(os.path.join(out, f"window-{key}.png"))
        p.wait(max(5, t_end - time.time()))
    except subprocess.TimeoutExpired:
        notes.append("timeout: emulator terminated")
        p.send_signal(signal.SIGTERM)
        p.wait(10)
    time.sleep(1.5)                     # the QEMU watchdog reaps orphans within ~1 s
    text = open(log_path, errors="replace").read()
    ser = serial()

    check("[EMU] Loaded:" in text and re.search(r"boot firmware emulation on", text), "plugin loaded, firmware mode on")
    check("[czfw] boot 1: config.txt + os.txt -> kernel8.img" in ser and f"update: build {id_a}" in ser,
          f"boot 1: config.txt + os.txt -> kernel8.img = kernel A {id_a}")
    check("usbdrive: SD card exported" in ser, "USB app -> Connect to PC exported the card (keys in the GUI)")
    check(bool(copied), "PC copy over the emulated USB port (usbhost.py --shm auto copy)")
    check("session ended (ejected by the PC)" in ser, "the guest saw the eject")
    check("installing /sd/update.czu (CardputerOS" in ser and f"installed build {id_b}" in ser,
          "update prompt accepted with Enter -> package installed into slot B")
    check("[czfw] reset (guest reboot)" in ser and "[czfw] boot 2: tryboot.txt -> kernel8b.img (tryboot)" in ser,
          "emulator relaunched QEMU: tryboot.txt -> kernel8b.img")
    check(f"trial boot of build {id_b}" in ser and f"committed build {id_b}" in ser, "trial boot of B committed")
    check(f"build: {id_b}, slot B" in ser, f"`version` on the console: build: {id_b}, slot B")
    check(re.search(r"QEMU started \(pid \d+, boot #2, firmware: kernel8b\.img from the SD card, tryboot", text)
          is not None, "core log: boot #2 = kernel8b.img, tryboot")
    os_txt = mkimage.sd_read(img, "/os.txt") or b""
    check(os_txt == mkimage.os_txt("B"), f"os.txt on the card selects kernel8b.img ({os_txt[:20]!r})")
    st = (mkimage.sd_read(img, "/system/update/state.ini") or b"").decode(errors="replace")
    check("state=committed" in st and f"build={id_b}" in st, "state.ini: state=committed, build B")
    exist = {k: os.path.exists(v) for k, v in shots.items()}
    check(all(exist.values()), f"LCD screenshots written ({', '.join(k for k, v in exist.items() if not v) or 'all'})")
    if exist["1-launcher"] and exist["5-update-prompt"]:
        b = [open(shots[k], "rb").read() for k in ("1-launcher", "2-usb-app", "5-update-prompt")]
        check(b[0] != b[1] and b[1] != b[2], "LCD changed: launcher -> USB app -> update prompt")
    check("script: done (ok)" in text, "plugin script finished without timeouts")
    check(p.returncode == 0, f"emulator exit code {p.returncode}")
    qpid = set(re.findall(r"QEMU started \(pid (\d+)", text))
    left = set(subprocess.run(["pgrep", "-f", "qemu-system-aarch64"], stdout=subprocess.PIPE, text=True).stdout.split())
    check(not (qpid & left), "QEMU terminated with the emulator")
    check(not [d for d in usbhost.list_instances() if d["pid"] == p.pid], "registry entry removed")
    for k, v in caps.items():
        print(f"window capture ({k}): {v}")
    for n in notes:
        print("note: " + n)
    print(f"logs: {log_path}, {serial_log}; LCD shots: {out}/*.png")
    print(f"{len(fails)} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
