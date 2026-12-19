#!/usr/bin/env python3
"""Boot a kernel built with -D CZ_SELFTEST -D CZ_SELFTEST_PANIC (or _CANARY),
wait for the panic, check the PV guest state is PANIC and save an LCD
screenshot of the panic screen.

usage: panic_screen.py KERNEL8.IMG OUT.PNG [EXPECT_REGEX]
"""
import os
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import czrun  # noqa: E402


def main():
    kernel, out = sys.argv[1], sys.argv[2]
    expect = sys.argv[3] if len(sys.argv) > 3 else "system halted"

    class A:
        def __getattr__(self, name):      # options added to czrun later: off
            return None
    a = A()
    a.kernel, a.sd, a.no_pv, a.battery, a.gdb, a.qemu, a.qemu_arg = kernel, None, False, 80, False, "qemu-system-aarch64", []
    a.quiet, a.audio, a.scale = True, None, 2
    emu = czrun.Emu(a)
    emu.start()
    rc = 1
    try:
        t0 = time.time()
        while time.time() - t0 < 40 and "system halted" not in emu.log:
            time.sleep(0.1)
        time.sleep(0.3)
        state = emu.guest_state()
        emu.screenshot(out)
        import re
        ok = re.search(expect, emu.log) is not None and state == 6
        print(emu.log[emu.log.find("!!! KERNEL PANIC"):].strip())
        print(f"guest_state={state} (6=PANIC) expect /{expect}/: {'found' if ok else 'MISSING'}; screenshot -> {out}")
        rc = 0 if ok else 1
    finally:
        emu.finish()
    return rc


if __name__ == "__main__":
    sys.exit(main())
