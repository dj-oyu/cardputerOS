#!/usr/bin/env python3
"""CardputerOS footprint and idle-wakeup measurement under plain QEMU raspi3ap
(BCM2837, 512 MB = the Cardputer Zero's CM0 class SoC), next to static facts
of a Linux build for the same SoC (image sizes, tick configuration).

Measured for CardputerOS (idle shell, with its GUI, network stack and drivers
running):

  * boot: host wall time from QEMU start to the first shell prompt
  * RAM in use after boot (heap + the kernel's static footprint)
  * idle interrupts (= CPU wakeups) per second over a measurement window
  * boot image size

Linux is not booted; only its files are inspected: Alpine Linux "rpi" aarch64.
Get it with:
  curl -O https://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/aarch64/alpine-rpi-<ver>-aarch64.tar.gz
and extract boot/ (vmlinuz-rpi, initramfs-rpi, modloop-rpi, config-*).

usage: linux_vs_cz.py --linux-dir DIR --cz-kernel build/hwtest/kernel8.img
                      [--cz-sd build/hwtest/sd.img] [--window 30] [--out FILE.md]
CardputerOS should be built with -D CZ_FORCE_PLATFORM_HW so it takes the
real-hardware code paths (console on the mini UART = QEMU's second serial).
"""
import argparse, os, re, select, subprocess, sys, time

QEMU = "qemu-system-aarch64"


class Guest:
    def __init__(self, argv):
        self.t0 = time.monotonic()
        self.p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, bufsize=0)
        self.buf = b""

    def read_until(self, pat, timeout):
        rx = re.compile(pat)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            m = rx.search(self.buf)
            if m:
                out, self.buf = self.buf[:m.end()], self.buf[m.end():]
                return out.decode("utf-8", "replace")
            r, _, _ = select.select([self.p.stdout], [], [], 0.2)
            if r:
                d = os.read(self.p.stdout.fileno(), 65536)
                if not d:
                    break
                self.buf += d
        raise TimeoutError("waiting for %r; tail: %r" % (pat, self.buf[-400:]))

    def cmd(self, line, prompt, timeout=30):
        self.p.stdin.write(line.encode() + b"\r")
        self.p.stdin.flush()
        return self.read_until(prompt, timeout)

    def close(self):
        self.p.kill()
        self.p.wait()


def linux_static(d):
    """Static facts about a Linux build for the same SoC (no boot)."""
    boot = os.path.join(d, "boot")
    kern = os.path.join(boot, "vmlinuz-rpi")
    initrd = os.path.join(boot, "initramfs-rpi")
    modloop = os.path.join(boot, "modloop-rpi")
    cfg = next((os.path.join(boot, f) for f in os.listdir(boot) if f.startswith("config-")), None)
    conf = open(cfg).read() if cfg else ""
    hz = re.search(r"^CONFIG_HZ=(\d+)", conf, re.M)
    return dict(kernel=os.path.getsize(kern), initrd=os.path.getsize(initrd),
                modloop=os.path.getsize(modloop) if os.path.exists(modloop) else 0,
                hz=int(hz.group(1)) if hz else None,
                nohz_idle="CONFIG_NO_HZ_IDLE=y" in conf,
                version=os.path.basename(cfg)[7:] if cfg else "?")


def cz_run(kernel, sd, window):
    argv = [QEMU, "-M", "raspi3ap", "-kernel", kernel, "-display", "none",
            "-monitor", "none", "-serial", "null", "-serial", "stdio"]
    if sd:
        argv += ["-drive", f"if=sd,format=raw,file={sd},snapshot=on"]
    g = Guest(argv)
    P = rb"\$ (\x1b\[K)?"
    try:
        g.read_until(P, 120)
        boot = time.monotonic() - g.t0
        g.cmd("sleep 5", P, 30)
        free = g.cmd("free", P)
        p0 = g.cmd("power", P)
        t0 = time.monotonic()
        g.cmd(f"sleep {window}", P, window + 60)
        p1 = g.cmd("power", P)
        dt = time.monotonic() - t0
        ps = g.cmd("ps", P)
        # second window with the display asleep (the state a pocket device idles in)
        g.cmd("power sleep", P)
        g.cmd("sleep 2", P, 30)
        q0 = g.cmd("power", P)
        t1 = time.monotonic()
        g.cmd(f"sleep {window}", P, window + 60)
        q1 = g.cmd("power", P)
        dt2 = time.monotonic() - t1
        g.cmd("power wake", P)

        def irqs(txt):
            return int(re.search(r"(\d+) IRQs total", txt).group(1))

        # heap in use + the kernel's static footprint (text/data/bss), KiB
        heap_used = int(re.search(r"heap:\s+\d+\s+(\d+)", free).group(1))
        elf = os.path.splitext(kernel)[0] + ".elf"
        static_kib = 0
        if os.path.exists(elf):
            sz = subprocess.run(["aarch64-elf-size", elf], capture_output=True, text=True).stdout
            static_kib = int(sz.splitlines()[1].split()[3]) // 1024
        used_kib = heap_used + static_kib
        nthreads = len([l for l in ps.splitlines() if re.match(r"\s*\d+\s+\S+\s+(run|ready|sleep|wait|block|zomb|susp|dead)", l, re.I)]) \
            or len([l for l in ps.splitlines() if re.match(r"\s*\d+\s", l)])
        return dict(boot_s=boot, ram_used_kib=used_kib, irq_per_s=(irqs(p1) - irqs(p0)) / dt,
                    irq_per_s_sleep=(irqs(q1) - irqs(q0)) / dt2,
                    window_s=dt, tasks=nthreads, image_bytes=os.path.getsize(kernel),
                    raw_free=free, raw_power=p1, raw_power_sleep=q1)
    finally:
        g.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--linux-dir", required=True)
    ap.add_argument("--cz-kernel", required=True)
    ap.add_argument("--cz-sd")
    ap.add_argument("--window", type=int, default=30)
    ap.add_argument("--out")
    a = ap.parse_args()
    cz = cz_run(a.cz_kernel, a.cz_sd, a.window)
    lx = linux_static(a.linux_dir)
    M = 2 ** 20
    md = ["## CardputerOS, measured (QEMU raspi3ap = BCM2837, 512 MB; real-hardware driver paths)", "",
          "| | value |", "|---|---|",
          f"| Boot to shell prompt (host wall time, incl. QEMU start) | {cz['boot_s']:.2f} s |",
          f"| RAM in use after boot (heap + kernel text/data/bss) | {cz['ram_used_kib'] / 1024:.1f} MiB |",
          f"| Interrupts (CPU wakeups) per second, idle, display on (status-bar clock) | {cz['irq_per_s']:.2f} |",
          f"| Interrupts (CPU wakeups) per second, idle, display asleep | {cz['irq_per_s_sleep']:.2f} |",
          f"| Threads | {cz['tasks']} |",
          f"| Boot image (kernel8.img, everything included) | {cz['image_bytes'] / M:.2f} MiB |",
          "", f"Window {a.window} s.", "",
          f"## Linux for the same SoC, static (Alpine linux-rpi {lx['version']})", "",
          "| | value |", "|---|---|",
          f"| Kernel Image | {lx['kernel'] / M:.1f} MiB |",
          f"| initramfs | {lx['initrd'] / M:.1f} MiB |",
          f"| Kernel modules (modloop) | {lx['modloop'] / M:.1f} MiB |",
          f"| Total before any userland | {(lx['kernel'] + lx['initrd'] + lx['modloop']) / M:.1f} MiB |",
          f"| Tick | HZ={lx['hz']}, NO_HZ_IDLE={'yes' if lx['nohz_idle'] else 'no'} |"]
    text = "\n".join(md)
    print(text)
    if a.out:
        with open(a.out, "w") as f:
            f.write(text + "\n")
    print("\n[cz free]\n" + cz["raw_free"] + "\n[cz power]\n" + cz["raw_power"] + "\n[cz power, display asleep]\n" + cz["raw_power_sleep"], file=sys.stderr)


if __name__ == "__main__":
    main()
