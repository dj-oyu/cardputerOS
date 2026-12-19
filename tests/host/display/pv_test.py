#!/usr/bin/env python3
"""Emulator test of the PV display backend and the boot splash.

Boots a kernel built with -D CZ_SELFTEST_DISPLAY (drivers/display/selftest.c)
under tools/emu/czrun.py's Emu and, after every "dispst: step N" line of the
guest, checks the PV display block (frame_seq, dirty rect, backlight, power)
and the PV frame buffer from the host side.

  python3 tests/host/display/pv_test.py -k build/display/selftest/kernel8.img -o build/display
"""
import argparse
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import czrun  # noqa: E402

W, H = czrun.LCD_W, czrun.LCD_H
D = czrun.OFF_DISPLAY
FAILS = []


def check(cond, what):
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        FAILS.append(what)


def disp(emu):
    v = struct.unpack_from("<11I", emu.mm, D)
    keys = ("width", "height", "format", "fb_offset", "frame_seq", "backlight", "power",
            "x0", "y0", "x1", "y1")
    return dict(zip(keys, v))


def fb(emu):
    return list(struct.unpack_from("<%dH" % (W * H), emu.mm, czrun.OFF_FB))


def bbox(a, b):
    xs = [i % W for i in range(W * H) if a[i] != b[i]]
    ys = [i // W for i in range(W * H) if a[i] != b[i]]
    return (min(xs), min(ys), max(xs) + 1, max(ys) + 1) if xs else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--kernel", required=True)
    ap.add_argument("-o", "--outdir", default="build/display")
    ap.add_argument("--timeout", type=float, default=30)
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    a = ap.parse_args()
    class Args(argparse.Namespace):
        def __getattr__(self, name):   # options czrun may grow later: off / None
            return None
    args = Args(kernel=a.kernel, sd=None, no_pv=False, battery=80, qemu=a.qemu,
                gdb=False, qemu_arg=[], quiet=True, audio=None, scale=2)
    emu = czrun.Emu(args)
    emu.start()

    def step(n, name):
        ok = emu.wait(r"dispst: step %d %s" % (n, name), a.timeout)
        if not ok:
            print(emu.log[-3000:])
            raise SystemExit("timeout waiting for step %d (%s)" % (n, name))
        print("step %d %s" % (n, name))
        return disp(emu), fb(emu)

    try:
        d, f = step(1, "splash")
        hdr_features = struct.unpack_from("<I", emu.mm, czrun.OFF_HEADER + 16)[0]
        check(hdr_features & 1, "guest announced CZPV_F_DISPLAY")
        check((d["width"], d["height"], d["format"], d["fb_offset"]) == (320, 170, 0, czrun.OFF_FB),
              "display geometry/format fields")
        check(d["power"] == 1 and d["backlight"] == 60, "power on, HAL default backlight 60 (%d, %d)"
              % (d["power"], d["backlight"]))
        check(d["frame_seq"] >= 1, "splash flushed (frame_seq %d)" % d["frame_seq"])
        check(len(set(f)) > 8 and f[0] != 0, "splash has content")
        emu.screenshot(os.path.join(a.outdir, "pv_splash.png"))
        prev, seq = f, d["frame_seq"]

        d, f = step(2, "full")
        exp = [((i * 2654435761) & 0xFFFFFFFF) >> 16 for i in range(W * H)]
        check(f == exp, "full frame copied exactly")
        check((d["x0"], d["y0"], d["x1"], d["y1"]) == bbox(prev, f), "dirty = changed bbox %s" % (bbox(prev, f),))
        check(d["frame_seq"] == seq + 1, "frame_seq +1")
        prev, seq = f, d["frame_seq"]

        d, f = step(3, "rect")
        for y in range(50, 70):
            for x in range(100, 140):
                exp[y * W + x] = 0xF800
        check(f == exp, "rect content")
        check((d["x0"], d["y0"], d["x1"], d["y1"]) == (100, 50, 140, 70),
              "full-screen flush reports only the changed rect (%d,%d)-(%d,%d)" % (d["x0"], d["y0"], d["x1"], d["y1"]))
        check(d["frame_seq"] == seq + 1, "frame_seq +1")
        seq = d["frame_seq"]

        d, f = step(4, "same")
        check(d["frame_seq"] == seq, "unchanged flush does not bump frame_seq")

        d, f = step(5, "pixel")
        exp[W * H - 1] ^= 0xFFFF
        check(f == exp and (d["x0"], d["y0"], d["x1"], d["y1"]) == (319, 169, 320, 170), "single pixel, 1x1 dirty")
        check(d["frame_seq"] == seq + 1, "frame_seq +1")
        seq = d["frame_seq"]

        d, f = step(6, "clip")
        exp[0] ^= 0xFFFF
        check(f == exp and (d["x0"], d["y0"], d["x1"], d["y1"]) == (0, 0, 1, 1), "clipped rect, 1x1 dirty")
        check(d["frame_seq"] == seq + 1, "empty rect ignored (frame_seq +1 only)")
        seq = d["frame_seq"]

        d, f = step(7, "outside")
        check(f == exp and d["frame_seq"] == seq, "pixels outside the flushed rect are not copied")

        d, f = step(8, "bl25")
        check(d["backlight"] == 25, "backlight 25 (%d)" % d["backlight"])
        d, f = step(9, "bl0")
        check(d["backlight"] == 0, "backlight 0 (%d)" % d["backlight"])
        d, f = step(10, "bl150")
        check(d["backlight"] == 100, "backlight clamped to 100 (%d)" % d["backlight"])

        d, f = step(11, "off")
        check(d["power"] == 0, "power off")
        d, f = step(12, "flush-off")
        exp[10 * W + 10] = 0x0F0F
        exp[100 * W + 200] = 0x1234
        check(d["power"] == 0 and f[10 * W + 10] == 0x0F0F, "frame kept up to date while off (no stale frame on wake)")
        check(f == exp, "content after the off-flush")
        d, f = step(13, "on")
        check(d["power"] == 1 and d["backlight"] == 60, "power on, backlight 60")

        d, f = step(14, "done")
        emu.screenshot(os.path.join(a.outdir, "pv_selftest_done.png"))
        check("KERNEL PANIC" not in emu.log and "CPU EXCEPTION" not in emu.log, "no panic/exception")
    finally:
        emu.finish()
    print("%s: %d failure(s)" % ("FAILED" if FAILS else "PASSED", len(FAILS)))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
