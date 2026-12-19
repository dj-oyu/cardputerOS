#!/usr/bin/env python3
"""QEMU test of the keyboard path: CZPV_EV_MATRIX -> cz_keyboard_matrix_event ->
kbd thread -> keyboard core -> cz_input_push, with real timers (tap window,
key repeat).  Uses tools/emu/czrun.py's Emu to hold keys for chosen times.

Needs a kernel built with the input self-test log:
    touch drivers/input/*.c
    python3 tools/build.py -B build/input -j4 -D CZ_SELFTEST_INPUT
    python3 tests/host/input/qemu_kbd_test.py [-k build/input/kernel8.img]
"""
import argparse
import os
import re
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import czrun  # noqa: E402

EV_RX = re.compile(r"kbd: ev code=(\d+) action=(\d+) mods=([0-9a-f]+) ch=(\d+)")
LED_RX = re.compile(r"kbd: leds sym=(\d) caps=(\d) fn=(\d)")   # modes: 0 off 1 blink 2 fast 3 on
MODS = {42, 0x17F, 0x185, 29, 56}          # shift, sym, fn, ctrl, alt
PRESSED, RELEASED, REPEAT = 1, 0, 2
EV_MATRIX, EV_BUTTON = 1, 3

fails = 0
checks = 0


def check(cond, msg):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print(f"FAIL: {msg}")
    else:
        print(f"ok:   {msg}")


class Kbd:
    def __init__(self, emu):
        self.emu = emu
        self.mark = 0

    def down(self, r, c, hold=0.03):
        self.emu.push_event(EV_MATRIX, 1, row=r, col=c)
        time.sleep(hold)

    def up(self, r, c, gap=0.03):
        self.emu.push_event(EV_MATRIX, 0, row=r, col=c)
        time.sleep(gap)

    def tap(self, r, c, hold=0.03, gap=0.03):
        self.down(r, c, hold)
        self.up(r, c, gap)

    def button(self, code):
        self.emu.push_event(EV_BUTTON, 1, code=code)
        time.sleep(0.03)
        self.emu.push_event(EV_BUTTON, 0, code=code)
        time.sleep(0.03)

    def events(self, settle=0.15):
        """Events logged since the previous call: list of (code, action, mods, ch)."""
        time.sleep(settle)
        with self.emu.log_lock:
            log = self.emu.log
        seg, self.mark = log[self.mark:], len(log)
        evs = [(int(a), int(b), int(c, 16), int(d)) for a, b, c, d in EV_RX.findall(seg)]
        leds = [tuple(int(x) for x in m) for m in LED_RX.findall(seg)]
        return evs, leds


def presses(evs, action=PRESSED):
    return [e for e in evs if e[1] == action and e[0] not in MODS]


def chars(evs):
    return "".join(chr(e[3]) for e in presses(evs))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--kernel", default=os.path.join(ROOT, "build/input/kernel8.img"))
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    class EmuArgs(argparse.Namespace):
        def __getattr__(self, name):      # options czrun may add later: off / empty
            return None

    args = EmuArgs(kernel=a.kernel, sd=None, gdb=False, qemu_arg=[], no_pv=False, battery=80,
                   qemu=a.qemu, quiet=not a.verbose, scale=2, audio=None)
    emu = czrun.Emu(args)
    emu.start()
    try:
        if not emu.wait(r"boot complete", 20):
            print("FAIL: no boot")
            return 1
        if not re.search(r"kbd: keyboard ready", emu.log):
            print("FAIL: keyboard service not started")
            return 1
        if "kbd: ev" not in emu.log and "kbd: leds" not in emu.log:
            print("note: kernel not built with -D CZ_SELFTEST_INPUT?")
        k = Kbd(emu)
        k.events(0.3)

        # 1. plain letters / digits / space / enter
        for rc in [(2, 0), (1, 1), (4, 4), (0, 0), (3, 9), (2, 9)]:
            k.tap(*rc)
        evs, _ = k.events()
        check(chars(evs) == "aw12 \r", f"base layer 'aw12 \\r' (got {chars(evs)!r})")
        check(len(presses(evs, RELEASED)) == 6, "every press has a release")

        # 2. Shift tap -> next key shifted only; held shift + digit
        k.tap(4, 1); k.tap(2, 0); k.tap(2, 0)
        k.down(4, 1, 0.05); k.tap(4, 4); k.tap(0, 7); k.up(4, 1)
        evs, leds = k.events()
        check(chars(evs) == "Aa!(", f"shift one-shot + held shift symbols (got {chars(evs)!r})")
        check((0, 3, 0) in leds and leds[-1] == (0, 0, 0), f"caps LED on while shift active, then off ({leds})")

        # 3. one-shot after the 300 ms window
        k.tap(4, 1); time.sleep(0.5); k.tap(1, 0); k.tap(1, 0)
        evs, leds = k.events()
        check(chars(evs) == "Qq", f"shift one-shot after timeout (got {chars(evs)!r})")
        check((0, 1, 0) in leds and leds[-1] == (0, 0, 0), f"caps LED blinks for the one-shot ({leds})")

        # 4. Caps lock (double tap), digits unshifted, tap to leave
        k.tap(4, 1); k.tap(4, 1)
        k.tap(2, 1); k.tap(0, 1); k.tap(2, 2)
        evs, leds = k.events()
        check(chars(evs) == "S3D", f"caps lock (got {chars(evs)!r})")
        check(all(e[2] & 0x20 for e in presses(evs)), "CZ_MOD_CAPS set")
        check(leds and leds[-1] == (0, 2, 0), f"caps LED fast blink when locked ({leds})")
        if emu.wait(r"\$ ", 1):      # shell on the serial console: check the expander's LED registers
            emu.proc.stdin.write(b"power ioe\r")
            emu.proc.stdin.flush()
            check(emu.wait(r"leds caps fast, fn off, sym off", 5), "m5ioe1 LED-mode register: caps = fast")
        k.tap(4, 1); k.tap(2, 1)
        evs, leds = k.events()
        check(chars(evs) == "s" and leds and leds[-1] == (0, 0, 0), f"caps off (got {chars(evs)!r} {leds})")

        # 5. Sym layer symbols
        sym = [((4, 4), "!"), ((0, 0), "@"), ((1, 2), "_"), ((1, 6), "["), ((2, 4), '"'), ((3, 8), "?"),
               ((2, 8), "|"), ((1, 0), "~")]
        for rc, _ in sym:
            k.tap(4, 3); k.tap(*rc)
        evs, leds = k.events()
        want = "".join(s for _, s in sym)
        check(chars(evs) == want, f"sym symbols {want!r} (got {chars(evs)!r})")
        check(all(e[2] & 0x10 for e in presses(evs)), "CZ_MOD_SYM set")
        check((3, 0, 0) in leds, f"sym LED on ({leds[:2]})")

        # 6. Fn held: arrows; Fn lock; Fn+Shift
        k.down(4, 2, 0.05)
        for rc in [(2, 3), (3, 2), (3, 3), (3, 4), (4, 4), (0, 9)]:
            k.tap(*rc)
        k.up(4, 2)
        evs, leds = k.events()
        codes = [e[0] for e in presses(evs)]
        check(codes == [103, 105, 108, 106, 59, 111], f"fn arrows/F1/Delete (got {codes})")
        check((0, 0, 3) in leds and leds[-1] == (0, 0, 0), f"fn LED on while held ({leds})")
        k.tap(4, 2); k.tap(4, 2); k.tap(2, 3); k.tap(2, 3); k.tap(4, 2); k.tap(2, 3)
        evs, _ = k.events()
        codes = [e[0] for e in presses(evs)]
        check(codes == [103, 103, 33], f"fn lock, then off (got {codes})")

        # 7. Ctrl / Alt
        k.down(3, 0, 0.05); k.tap(3, 4); k.up(3, 0)
        k.down(3, 1, 0.05); k.tap(3, 3); k.up(3, 1)
        evs, _ = k.events()
        p = presses(evs)
        check(len(p) == 2 and p[0][0] == 46 and p[0][2] == 2 and p[0][3] == ord("c"), f"ctrl+c ({p[:1]})")
        check(len(p) == 2 and p[1][2] == 4 and p[1][3] == ord("x"), f"alt+x ({p[1:]})")

        # 8. key repeat: hold 'a' ~1 s -> 400 ms delay then every 60 ms
        k.down(2, 0, 1.0); k.up(2, 0)
        evs, _ = k.events()
        reps = presses(evs, REPEAT)
        check(5 <= len(reps) <= 12 and all(r[3] == ord("a") for r in reps),
              f"repeat while held ~1 s (got {len(reps)} repeats)")
        check(evs and evs[-1][1] == RELEASED, "release ends repeat")
        time.sleep(0.3)
        evs, _ = k.events()
        check(not presses(evs, REPEAT), "no repeats after release")
        # modifiers never repeat
        k.down(4, 3, 1.0); k.up(4, 3)
        evs, _ = k.events()
        check(not [e for e in evs if e[1] == REPEAT], "held Sym does not repeat")
        check(not presses(evs), "Sym held > 300 ms and released alone: layer off, nothing typed")

        # 9. PV side buttons go through the matrix path
        k.button(1)      # CZ_KEY_ESC
        k.button(15)     # CZ_KEY_TAB
        evs, _ = k.events()
        codes = [(e[0], e[3]) for e in presses(evs)]
        check(codes == [(1, 27), (15, 9)], f"side buttons Esc/Tab via matrix (got {codes})")

        check("CPU EXCEPTION" not in emu.log and "KERNEL PANIC" not in emu.log, "no crash")
    finally:
        emu.finish()
    print(f"{'OK' if not fails else 'FAILED'}: {checks} checks, {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
