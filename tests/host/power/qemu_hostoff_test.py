#!/usr/bin/env python3
"""Emulator window close -> clean guest power off.

The host writes czpv_header.host_request = CZPV_REQ_SHUTDOWN; the guest must clear
it within 1.5 s and reach guest_state POWEROFF within 1 s more (the emulator kills
QEMU after that), having saved settings and unmounted /sd.

    python3 tools/build.py -B build/power -j4
    python3 tests/host/power/qemu_hostoff_test.py [-k build/power/kernel8.img]
"""
import argparse
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import czrun    # noqa: E402
import mkimage  # noqa: E402

HDR_GUEST_STATE, HDR_HOST_REQUEST = 32, 36
REQ_SHUTDOWN, STATE_POWEROFF = 1, 4
fails = 0


def check(ok, what):
    global fails
    print(("ok    " if ok else "FAIL  ") + what)
    if not ok:
        fails += 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--kernel", default=os.path.join(ROOT, "build/power/kernel8.img"))
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    bdir = os.path.dirname(a.kernel)
    sd = os.path.join(bdir, "hostoff-sd.img")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools/mkimage.py"), "--emu", "-B", bdir, "-k", a.kernel,
                    "--no-music", "--size", "64M", "-o", sd], check=True, stdout=subprocess.DEVNULL)

    class EmuArgs(argparse.Namespace):
        def __getattr__(self, name):      # options czrun may add later: off / empty
            return None

    args = EmuArgs(kernel=a.kernel, sd=sd, gdb=False, qemu_arg=[], no_pv=False, battery=80,
                   qemu=a.qemu, quiet=not a.verbose, scale=2, audio=None)
    emu = czrun.Emu(args)
    emu.start()
    try:
        if not emu.wait(r"boot complete", 20):
            print("FAIL: no boot")
            return 1
        time.sleep(1.5)
        emu.pvcon_write(b"power policy powersave\n")          # a setting to be saved at power off
        check(emu.wait(r"cpu policy powersave", 5), "policy changed through the shell")
        emu.pvcon_write(b"power sleep\n")                     # also works with the display asleep
        check(emu.wait(r"display \w+ -> sleep", 5), "display asleep")
        time.sleep(0.5)

        t0 = time.time()
        emu.u32(czrun.OFF_HEADER + HDR_HOST_REQUEST, REQ_SHUTDOWN)
        ack = off = None
        while time.time() - t0 < 2.5:
            if ack is None and emu.u32(czrun.OFF_HEADER + HDR_HOST_REQUEST) == 0:
                ack = time.time() - t0
            if emu.guest_state() == STATE_POWEROFF:
                off = time.time() - t0
                break
            time.sleep(0.005)
        check(ack is not None and ack < 1.5, f"host_request acknowledged after {ack if ack is None else round(ack * 1000)} ms")
        check(off is not None and off < 2.5, f"guest_state POWEROFF after {off if off is None else round(off * 1000)} ms")
        check(emu.wait(r"System halted", 3), "System halted.")
        check("emulator closed: powering off" in emu.log, "power manager logged the host request")
        check("vfs: unmounted /sd" in emu.log, "/sd unmounted cleanly")
    finally:
        emu.finish()
        if a.verbose or fails:
            print("\n".join(l for l in emu.log.splitlines() if "power" in l or "vfs" in l or "halted" in l))
    ini = mkimage.sd_read(sd, "/system/settings.ini").decode()
    check("power.cpu_policy=0" in ini, "settings.ini saved on the SD card (power.cpu_policy=0)")
    print("qemu_hostoff_test: " + ("OK" if not fails else f"{fails} FAILED"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
