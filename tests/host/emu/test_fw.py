#!/usr/bin/env python3
"""Boot firmware emulation of the GUI emulator core (emu/core, cfg.firmware) and
the `czfw.py select` CLI it runs.  No real kernel, no window:

 1. `tools/emu/czfw.py select` vs czfw's own Firmware.select_kernel (the code
    behind `czrun --fw`) on SD images with different config.txt / os.txt /
    tryboot.txt / kernels: same kernel, same config file, same bytes extracted;
    plus the CLI's power-cycle fallback and its failure exit.
 2. The C core through `czhelper --launch --fw` with a fake QEMU (a script that
    maps the shared RAM like the guest, reports what it sees and then reboots
    with/without the tryboot flag, panics, hangs, commits or powers off):
    tryboot -> tryboot.txt -> kernel8b.img; trial panic -> watchdog reset ->
    config.txt; trial hang (heartbeat stall) -> reset; commit (os.txt -> B) ->
    plain reboot boots kernel8b.img; --fw-no-tryboot ignores the flag; a panic
    outside a trial is not reset; without --fw nothing changes (-k kernel, no
    CZPV_F_FIRMWARE); CZPV_F_USB + ring geometry; the instance registry and
    tools/emu/usbhost.py info / --pid / the one-host lock.
usage: test_fw.py      (needs mtools and emu/build/czhelper)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import types

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import czfw     # noqa: E402
import usbhost  # noqa: E402

HELPER = os.path.join(ROOT, "emu", "build", "czhelper")
CZFW = os.path.join(ROOT, "tools", "emu", "czfw.py")
USBHOST = os.path.join(ROOT, "tools", "emu", "usbhost.py")
MT_ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1", MTOOLS_NO_VFAT="0", MTOOLS_LOWER_CASE="0")
fails = []


def check(cond, what):
    print(("PASS " if cond else "FAIL ") + what)
    if not cond:
        fails.append(what)


def make_card(path, files):
    """Superfloppy FAT16 image (czfw handles MBR and superfloppy cards)."""
    with open(path, "wb") as f:
        f.truncate(16 << 20)
    subprocess.run(["mformat", "-i", path, "-T", "32768", "-h", "4", "-s", "32", "::"], check=True, env=MT_ENV,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    tmp = path + ".f"
    for name, data in files.items():
        with open(tmp, "wb") as f:
            f.write(data.encode() if isinstance(data, str) else data)
        subprocess.run(["mcopy", "-o", "-i", path, tmp, "::/" + name], check=True, env=MT_ENV)
    os.remove(tmp)


def card_read(path, name):
    r = subprocess.run(["mtype", "-i", path, "::/" + name], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                       env=MT_ENV)
    return r.stdout if r.returncode == 0 else None


# ---------------------------------------------------------------- 1. CLI vs Firmware
def cli_select(img, tryboot, out):
    cmd = [sys.executable, CZFW, "select", "--sd", img, "--out", out, "--boot", "7"] + (["--tryboot"] if tryboot else [])
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    m = re.search(r"^selected: config=(\S+) kernel=(\S+) tryboot=([01]) files=(\S+)$", r.stdout, re.M)
    return r.returncode, r.stdout, (m.groups() if m else None)


def python_select(img, tryboot):
    """czrun --fw's decision: czfw.Firmware.select_kernel on a stand-in czrun.Emu."""
    emu = types.SimpleNamespace(start=None, wait=None, log="", log_lock=threading.Lock(),
                                args=types.SimpleNamespace(quiet=True))
    fw = czfw.Firmware(emu)
    fw.sd = czfw.SdCard(img)
    try:
        dest, cfg, kernel = fw.select_kernel(tryboot)
        data = open(dest, "rb").read() if dest else None
        return cfg, kernel, data, emu.log
    finally:
        fw.cleanup()


def test_cli(tmp):
    shipped = open(os.path.join(ROOT, "config", "config.txt")).read()
    osa, osb = "kernel=kernel8.img\n", "kernel=kernel8b.img\n"
    cases = {
        "shipped-A": {"config.txt": shipped, "os.txt": osa, "kernel8.img": "KA", "kernel8b.img": "KB"},
        "shipped-B": {"config.txt": shipped, "os.txt": osb, "kernel8.img": "KA", "kernel8b.img": "KB"},
        "trial": {"config.txt": shipped, "os.txt": osa, "tryboot.txt": "[all]\nkernel=kernel8b.img\n",
                  "kernel8.img": "KA", "kernel8b.img": "KB"},
        "filters": {"config.txt": "[pi3]\nkernel=p3.img\n[cm0]\nkernel=cm0.img\n[tryboot]\nkernel=t.img\n[all]\n",
                    "p3.img": "P3", "cm0.img": "CM0", "t.img": "T"},
        "no-config": {"kernel8.img": "KA"},
    }
    for name, files in cases.items():
        img = os.path.join(tmp, f"cli-{name}.img")
        make_card(img, files)
        for tb in (False, True):
            out = os.path.join(tmp, "cli-kernel.img")
            rc, text, sel = cli_select(img, tb, out)
            cfg, kernel, data, pylog = python_select(img, tb)
            what = f"czfw select {name}{' --tryboot' if tb else ''}"
            check(rc == 0 and sel is not None, f"{what}: exit 0 + selected line"
                  + ("" if rc == 0 and sel else f" ({text.strip()!r})"))
            if not sel:
                continue
            check((sel[0], sel[1], sel[2]) == (cfg, kernel, "1" if tb else "0"),
                  f"{what}: {sel[0]} -> {sel[1]} = czrun --fw's {cfg} -> {kernel}")
            check(open(out, "rb").read() == data, f"{what}: same kernel bytes extracted")
            line = re.search(r"^boot 7: .*$", text, re.M)
            pyline = re.search(r"boot 1: (.*)", pylog)
            check(line and pyline and line.group(0)[len("boot 7: "):] == pyline.group(1),
                  f"{what}: log line {line.group(0) if line else None!r} matches czfw's")
    # trial kernel missing: the firmware hangs until a power cycle -> normal boot (czfw._restart)
    img = os.path.join(tmp, "cli-missing.img")
    make_card(img, {"config.txt": shipped, "os.txt": osa, "tryboot.txt": "kernel=kernel8b.img\n",
                    "kernel8.img": "KA"})
    out = os.path.join(tmp, "cli-kernel.img")
    rc, text, sel = cli_select(img, True, out)
    check(rc == 0 and sel and sel[1] == "kernel8.img" and sel[2] == "0" and "not found - power cycle" in text
          and open(out, "rb").read() == b"KA", f"czfw select: missing trial kernel -> power cycle -> A ({sel})")
    img = os.path.join(tmp, "cli-empty.img")
    make_card(img, {"config.txt": "kernel=nothere.img\n"})
    rc, text, sel = cli_select(img, False, out)
    check(rc == 1 and sel is None and "boot failed: nothere.img not found" in text,
          f"czfw select: missing kernel -> exit 1 ({text.strip()!r})")


# ---------------------------------------------------------------- 2. C core + fake QEMU
FAKE_QEMU = r'''#!/usr/bin/env python3
# Fake qemu-system-aarch64 for tests/host/emu/test_fw.py: acts like a guest on the PV window.
import mmap, os, re, struct, subprocess, sys, time
a = sys.argv
mem = re.search(r"mem-path=(.*?),share=on", a[a.index("-object") + 1]).group(1).replace(",,", ",")
kernel = open(a[a.index("-kernel") + 1]).read().split()
drive = [x for x in a if x.startswith("if=sd")]
sd = drive[0].split("file=", 1)[1].replace(",,", ",") if drive else None
fd = os.open(mem, os.O_RDWR)
mm = mmap.mmap(fd, 0x1000000, offset=0x1B000000)
u32 = lambda off, v=None: struct.unpack_from("<I", mm, off)[0] if v is None else struct.pack_into("<I", mm, off, v)
name, actions = kernel[0], kernel[1].split(",")
st = os.path.join(os.environ["FAKE_STATE"], name)
n = int(open(st).read()) if os.path.exists(st) else 0
open(st, "w").write(str(n + 1))
act = actions[min(n, len(actions) - 1)]
print(f"fake: boot kernel={name} run={n + 1} action={act} features={u32(8):#x} flags={u32(40)} "
      f"usb_rings={u32(0x9000 + 32 + 8):#x},{u32(0x9000 + 48 + 8):#x}", flush=True)
u32(12, 0x54535547)
u32(32, 1)
def beat(sec):
    t = time.time()
    while time.time() - t < sec:
        u32(20, u32(20) + 1)
        time.sleep(0.01)
if act == "run":
    beat(1e9)
elif act == "tryboot-reboot":
    beat(0.3); u32(40, 1); u32(32, 5); sys.exit(0)
elif act == "reboot":
    beat(0.3); u32(32, 5); sys.exit(0)
elif act == "panic":
    beat(0.3); u32(32, 6); print("KERNEL PANIC: fake", flush=True); time.sleep(1e9)
elif act == "hang":
    time.sleep(1e9)
elif act == "commit-reboot":
    beat(0.3)
    tmp = st + ".os"
    open(tmp, "w").write("kernel=kernel8b.img\n")
    subprocess.run(["mcopy", "-o", "-i", sd, tmp, "::/os.txt"], check=True,
                   env=dict(os.environ, MTOOLS_SKIP_CHECK="1"))
    print("fake: os.txt -> kernel8b.img", flush=True)
    u32(32, 5); sys.exit(0)
elif act == "poweroff":
    beat(0.3); u32(32, 4); sys.exit(0)
'''


class Helper:
    def __init__(self, tmp, name, card_files, args, kernel_file=None):
        self.dir = os.path.join(tmp, name)
        os.makedirs(self.dir)
        self.img = os.path.join(self.dir, "sd.img")
        make_card(self.img, card_files)
        fake = os.path.join(self.dir, "fake-qemu")
        with open(fake, "w") as f:
            f.write(FAKE_QEMU)
        os.chmod(fake, 0o755)
        env = dict(os.environ, FAKE_STATE=self.dir)
        cmd = [HELPER, "--launch", "--qemu", fake, "--sd", self.img, "--no-net", "--no-wifi", "--no-bt",
               "--ssh-port", "0"] + args
        if kernel_file:
            kf = os.path.join(self.dir, "direct-kernel")
            with open(kf, "w") as f:
                f.write(kernel_file)
            cmd += ["-k", kf]
        self.p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                  env=env)
        self.out = []
        threading.Thread(target=self._rd, daemon=True).start()

    def _rd(self):
        for ln in self.p.stdout:
            self.out.append(ln.decode(errors="replace"))

    def text(self):
        return "".join(self.out)

    def wait_exit(self, timeout):
        try:
            self.p.wait(timeout)
            time.sleep(0.2)
            return True
        except subprocess.TimeoutExpired:
            return False

    def stop(self):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(5)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait()
        time.sleep(0.2)


def in_order(text, pats):
    pos = 0
    for p in pats:
        m = re.compile(p, re.M).search(text, pos)
        if not m:
            return f"missing /{p}/ after offset {pos}"
        pos = m.end()
    return None


def scenario(tmp, name, files, args, expect, timeout=15, absent=(), kernel_file=None, exits=True):
    h = Helper(tmp, name, files, args, kernel_file)
    ok = h.wait_exit(timeout) if exits else (time.sleep(timeout) or True)
    h.stop()
    text = h.text()
    err = in_order(text, expect)
    bad = [a for a in absent if re.search(a, text, re.M)]
    check(ok and not err and not bad, f"core fw: {name}" + (f" ({err})" if err else "")
          + (f" (unexpected {bad})" if bad else "") + ("" if ok else " (czhelper did not exit)"))
    if err or bad or not ok:
        print("    " + "\n    ".join(text.splitlines()[-25:]))
    return h, text


def test_core(tmp):
    cfg = "# CardputerOS\n[all]\ninclude os.txt\n"
    osa = "kernel=kernel8.img\n"
    trial = {"config.txt": cfg, "os.txt": osa, "tryboot.txt": "[all]\nkernel=kernel8b.img\n"}
    # 1. trial boot panics -> watchdog reset -> config.txt (slot A)
    _, text = scenario(tmp, "panic", dict(trial, **{"kernel8.img": "A tryboot-reboot,poweroff",
                                                    "kernel8b.img": "B panic"}),
                       ["--fw", "--fw-panic-reset", "0.8"],
                       [r"^\[czfw\] boot 1: config\.txt \+ os\.txt -> kernel8\.img$",
                        r"fake: boot kernel=A run=1 action=tryboot-reboot features=(0x\w+) flags=0 usb_rings=0x20000,0x20000",
                        r"^\[czfw\] reset \(guest reboot\)$",
                        r"^\[czfw\] boot 2: tryboot\.txt -> kernel8b\.img \(tryboot\)$",
                        r"fake: boot kernel=B run=1 action=panic .* flags=0 ",
                        r"^\[czfw\] trial boot crashed: watchdog reset in 0\.8 s$",
                        r"^\[czfw\] reset \(watchdog: trial boot crashed\)$",
                        r"^\[czfw\] boot 3: config\.txt \+ os\.txt -> kernel8\.img$",
                        r"fake: boot kernel=A run=2 action=poweroff"])
    m = re.search(r"kernel=A run=1 .* features=(0x\w+)", text)
    f = int(m.group(1), 16) if m else 0
    check(f & (1 << 9) and f & (1 << 8), f"core fw: host features {f:#x} have CZPV_F_FIRMWARE and CZPV_F_USB")
    # 2. trial boot hangs (heartbeat stalls) -> watchdog reset
    scenario(tmp, "hang", dict(trial, **{"kernel8.img": "A tryboot-reboot,poweroff", "kernel8b.img": "B hang"}),
             ["--fw", "--fw-wdog", "1.5"],
             [r"^\[czfw\] boot 2: tryboot\.txt -> kernel8b\.img \(tryboot\)$",
              r"^\[czfw\] trial boot hung for 1\.5 s: watchdog reset$",
              r"^\[czfw\] reset \(watchdog: trial boot hung\)$",
              r"^\[czfw\] boot 3: config\.txt \+ os\.txt -> kernel8\.img$", r"kernel=A run=2 action=poweroff"])
    # 3. the trial commits (os.txt -> B) and reboots: a plain boot of kernel8b.img
    h, _ = scenario(tmp, "commit", dict(trial, **{"kernel8.img": "A tryboot-reboot",
                                                  "kernel8b.img": "B commit-reboot,poweroff"}), ["--fw"],
                    [r"^\[czfw\] boot 2: tryboot\.txt -> kernel8b\.img \(tryboot\)$", r"fake: os\.txt -> kernel8b\.img",
                     r"^\[czfw\] reset \(guest reboot\)$",
                     r"^\[czfw\] boot 3: config\.txt \+ os\.txt -> kernel8b\.img$", r"kernel=B run=2 action=poweroff"],
                    absent=[r"boot 3: .*\(tryboot\)", r"watchdog"])
    check(card_read(h.img, "os.txt") == b"kernel=kernel8b.img\n", "core fw: os.txt on the card selects slot B")
    # 4. firmware without tryboot: the flag is ignored
    scenario(tmp, "no-tryboot", dict(trial, **{"kernel8.img": "A tryboot-reboot,poweroff", "kernel8b.img": "B run"}),
             ["--fw", "--fw-no-tryboot"],
             [r"^\[czfw\] tryboot flag set but ignored \(--fw-no-tryboot\)$", r"^\[czfw\] reset \(guest reboot\)$",
              r"^\[czfw\] boot 2: config\.txt \+ os\.txt -> kernel8\.img$", r"kernel=A run=2 action=poweroff"],
             absent=[r"kernel=B"])
    # 5. without --fw: -k kernel, no firmware feature, no [czfw] lines (unchanged behaviour)
    _, text = scenario(tmp, "direct", dict(trial, **{"kernel8.img": "A run", "kernel8b.img": "B run"}), [],
                       [r"fake: boot kernel=K run=1 action=tryboot-reboot features=(0x\w+)",
                        r"fake: boot kernel=K run=2 action=poweroff"],
                       absent=[r"\[czfw\]"], kernel_file="K tryboot-reboot,poweroff")
    m = re.search(r"kernel=K run=1 .* features=(0x\w+)", text)
    f = int(m.group(1), 16) if m else 1 << 9
    check(not f & (1 << 9) and f & (1 << 8), f"core direct: features {f:#x}: CZPV_F_USB, no CZPV_F_FIRMWARE")
    # 6. a panic outside a trial boot stays (no watchdog); registry, usbhost info/--pid, one-host lock
    h = Helper(tmp, "panic-normal", dict(trial, **{"kernel8.img": "A panic", "kernel8b.img": "B run"}),
               ["--fw", "--fw-panic-reset", "0.5"])
    try:
        t0 = time.time()
        while "KERNEL PANIC" not in h.text() and time.time() - t0 < 10:
            time.sleep(0.1)
        time.sleep(2.0)
        check("KERNEL PANIC" in h.text() and "[czfw] reset" not in h.text() and "watchdog" not in h.text(),
              "core fw: a panic outside a trial boot is not reset")
        inst = [d for d in usbhost.list_instances() if d["pid"] == h.p.pid]
        check(len(inst) == 1 and inst[0]["firmware"] == "1" and inst[0]["usb"] == "1" and inst[0]["sd"] == h.img,
              f"registry: {usbhost.instances_dir()} lists the instance"
              + (f" ({inst[0]['file']})" if inst else ""))
        r = subprocess.run([sys.executable, USBHOST, "--pid", str(h.p.pid), "info"], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        check(r.returncode == 0 and f"emulator: pid {h.p.pid}" in r.stdout and "usb port: yes" in r.stdout
              and "firmware: emulated" in r.stdout, f"usbhost --pid info: {r.stdout.strip()!r}")
        if inst:
            fd = usbhost.host_lock(inst[0]["shm"])          # another USB host is attached
            try:
                r = subprocess.run([sys.executable, USBHOST, "--shm", inst[0]["shm"], "info"],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                check(r.returncode == 1 and "busy: another USB host" in r.stdout,
                      f"usbhost: second USB host refused ({r.stdout.strip()!r})")
            finally:
                os.close(fd)
            reg = inst[0]["file"]
    finally:
        h.stop()
    check(not inst or not os.path.exists(reg), "registry entry removed when the emulator exits")


def main():
    for t in ("mformat", "mcopy", "mtype"):
        if not shutil.which(t):
            print(f"SKIP test_fw.py: {t} (mtools) not installed")
            return 0
    if not os.path.exists(HELPER):
        print(f"missing {HELPER} (cmake --build emu/build)")
        return 1
    tmp = tempfile.mkdtemp(prefix="czfw-test-")
    try:
        test_cli(tmp)
        test_core(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"{len(fails)} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
