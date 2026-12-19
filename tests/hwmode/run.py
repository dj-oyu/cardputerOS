#!/usr/bin/env python3
"""Run the REAL-HARDWARE driver paths under plain QEMU (no PV devices).

Build:  python3 tools/build.py -B build/hwtest -j8 -D CZ_FORCE_PLATFORM_HW
Run:    python3 tests/hwmode/run.py -k build/hwtest/kernel8.img --sd build/lead/sd.img \
            "hwinfo" "wifi on" "@sleep 5" "power"

The kernel believes it runs on a Cardputer Zero: console on the mini UART
(QEMU's 2nd serial port), ST7789/TCA8418/ES8389/m5ioe1/BQ27220/RX8130 drivers
probe the (empty) I2C/SPI buses, CYW43 probes QEMU's SDHCI, BT probes UART0.
Checks that every hardware path fails cleanly (no hang/panic) when a chip is
missing.  Arguments are shell commands; "@sleep N" waits N seconds host-side.
Exit status 1 on panic/fault or when the shell stops answering.
"""
import argparse, os, subprocess, sys, threading, time

ap = argparse.ArgumentParser()
ap.add_argument("-k", "--kernel", default="build/hwtest/kernel8.img")
ap.add_argument("--sd")
ap.add_argument("--timeout", type=float, default=30, help="per command")
ap.add_argument("cmds", nargs="*")
a = ap.parse_args()

qemu = ["qemu-system-aarch64", "-M", "raspi3ap", "-kernel", a.kernel, "-display", "none",
        "-monitor", "none", "-serial", "null", "-serial", "stdio"]
if a.sd:
    qemu += ["-drive", f"if=sd,format=raw,file={a.sd}"]
p = subprocess.Popen(qemu, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
out = bytearray()

def reader():
    while True:
        b = p.stdout.read1(4096)
        if not b:
            break
        out.extend(b)
threading.Thread(target=reader, daemon=True).start()

def wait_for(s, t):
    t0 = time.time()
    while s not in out:
        if time.time() - t0 > t or p.poll() is not None:
            return False
        time.sleep(0.1)
    return True

ok = wait_for(b"boot complete", 30)
time.sleep(1)
for cmd in a.cmds if ok else []:
    if cmd.startswith("@sleep "):
        time.sleep(float(cmd[7:]))
        continue
    mark = len(out)
    p.stdin.write((cmd + "\r").encode()); p.stdin.flush()
    t0 = time.time()
    while True:
        time.sleep(0.2)
        if out.rfind(b"$ ", mark) > mark + len(cmd):
            break
        if time.time() - t0 > a.timeout:
            ok = False
            out.extend(f"\n[hwmode] no prompt after '{cmd}' within {a.timeout}s\n".encode())
            break
    if not ok:
        break
    time.sleep(0.3)
p.kill()
text = out.decode("utf-8", "replace")
sys.stdout.write(text)
bad = any(k in text for k in ("PANIC", "panic:", "Unhandled exception", "stack overflow"))
print(f"\n[hwmode] {'FAIL' if (bad or not ok) else 'PASS'}")
sys.exit(1 if (bad or not ok) else 0)
