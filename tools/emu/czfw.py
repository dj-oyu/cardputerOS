#!/usr/bin/env python3
"""Raspberry Pi boot firmware emulation for the CardputerOS emulator (czrun --fw).

QEMU's raspi3ap loads one -kernel image directly, so A/B kernel slots and the
fail-safe trial boot (tryboot) of the updater (services/update) cannot work
there by themselves.  With --fw, czrun boots like the real firmware does on
every (re)boot:

  * tryboot flag set (czpv_header.reboot_flags & CZPV_REBOOT_F_TRYBOOT, the
    emulator's stand-in for the mailbox SET_REBOOT_FLAGS tag): read
    tryboot.txt, otherwise config.txt.  The flag is one-shot: cleared here.
  * Parse it minimally: `[all]`, `[none]`, `[tryboot]`, model filters (this
    board is a CM0: [cm0] [pi0] [pi0w] [pi02] match, [pi3] [pi4] ... do not,
    per the config.txt "Model filters" table), `include FILE`, `kernel=`
    (the last one wins).  No kernel= -> kernel8.img (arm_64bit=1 default).
  * Copy that kernel out of the SD image with mtools and (re)start QEMU with
    it.  QEMU runs with -no-reboot, so a guest reset (watchdog reboot) ends
    QEMU and czrun restarts it here: serial log, script position, PV shared
    RAM and czhelper stay the same.
  * Watchdog emulation: QEMU resets immediately when the PM watchdog is armed
    (no countdown), so the trial kernel does not arm it in the emulator.
    Instead, while a tryboot boot runs, a guest panic (guest_state = PANIC)
    or a stalled heartbeat (no PV poll for --fw-wdog seconds, i.e. a hung
    kernel) is treated as the watchdog reset the hardware would do: QEMU is
    restarted and the firmware boots config.txt (the old slot) again.  The
    panic lines of such a trial boot are tagged "trial-boot crash" in the log
    so test scripts do not abort on them.
  * --fw-no-tryboot emulates firmware without tryboot support (flag ignored).

Usage: python3 tools/emu/czrun.py --fw --sd sd.img --run '...'   (-k is ignored)
In tests: emu = czrun.Emu(args); czfw.attach(emu, ...); emu.start()

Command line (the GUI emulator's core, emu/core/czemu.c, runs this at every
(re)boot when its firmware emulation is on, so both use the same decision):
  python3 tools/emu/czfw.py select --sd sd.img [--tryboot] --out FILE [--boot N]
prints the firmware's log lines ("boot N: config.txt + os.txt -> kernel8b.img"),
extracts the chosen kernel to FILE and ends with one machine-readable line
  selected: config=<file> kernel=<name> tryboot=<0|1> files=<a+b>
(tryboot=0 after a fallback: missing trial kernel -> power cycle).  Exit 0, or
1 when no kernel could be loaded ("boot failed: ..."), 2 on usage errors.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import codecs

OFF_HEADER = 0x0
HDR_HOST_FEATURES = OFF_HEADER + 8
HDR_GUEST_MAGIC = OFF_HEADER + 12
HDR_HEARTBEAT = OFF_HEADER + 20
HDR_GUEST_STATE = OFF_HEADER + 32
HDR_REBOOT_FLAGS = OFF_HEADER + 40
F_FIRMWARE = 1 << 9
REBOOT_F_TRYBOOT = 1
STATE_POWEROFF, STATE_REBOOT, STATE_PANIC = 4, 5, 6
SECTOR = 512

# config.txt model filters seen by a Compute Module 0 (raspberrypi/documentation,
# config_txt/conditional.adoc: "[cm0] Compute Module 0 (also sees [pi02] contents)",
# "[pi02] Zero 2 W (also sees [pi0w] and [pi0] contents)")
CM0_FILTERS = {"cm0", "pi02", "pi0w", "pi0"}
MODEL_FILTERS = {"pi1", "pi2", "pi3", "pi3+", "pi4", "pi5", "pi400", "pi500", "cm0", "cm1", "cm3", "cm3+",
                 "cm4", "cm4s", "cm5", "pi0", "pi0w", "pi02"}
MT_ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1", MTOOLS_NO_VFAT="0", MTOOLS_LOWER_CASE="0")
FAULT_TAGS = (("KERNEL PANIC", "trial-boot crash"), ("NESTED PANIC", "nested trial-boot crash"),
              ("CPU EXCEPTION", "trial-boot cpu exception"))


def partition_offset(img):
    """Byte offset of the first FAT partition (MBR), 0 for a superfloppy."""
    with open(img, "rb") as f:
        mbr = f.read(SECTOR)
    if len(mbr) == SECTOR and mbr[510:512] == b"\x55\xaa":
        for i in range(4):
            e = mbr[446 + 16 * i: 462 + 16 * i]
            ptype, lba = e[4], struct.unpack_from("<I", e, 8)[0]
            if ptype in (0x01, 0x04, 0x06, 0x0B, 0x0C, 0x0E) and lba:
                return lba * SECTOR
    return 0


class SdCard:
    def __init__(self, img):
        self.img = img
        self.spec = f"{img}@@{partition_offset(img)}"

    def read(self, name):
        r = subprocess.run(["mtype", "-i", self.spec, "::/" + name], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, env=MT_ENV)
        return r.stdout if r.returncode == 0 else None

    def extract(self, name, dest):
        r = subprocess.run(["mcopy", "-n", "-o", "-i", self.spec, "::/" + name, dest], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, env=MT_ENV)
        return r.returncode == 0 and os.path.exists(dest)


def parse_config(read, name, tryboot, log=None, depth=0, state=None):
    """Minimal config.txt interpreter: returns the selected kernel file name (or None).
    read(name) -> bytes or None.  state carries the result across includes."""
    if state is None:
        state = {"kernel": None, "files": []}
    data = read(name)
    if data is None:
        if log:
            log(f"{name}: not found")
        return state
    state["files"].append(name)
    model_ok, try_ok, other_ok = True, True, True
    for raw in data.decode("utf-8", "replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            f = line[1:-1].strip().lower()
            if f == "all":
                model_ok, try_ok, other_ok = True, True, True
            elif f == "none":
                other_ok = False
            elif f == "tryboot":
                try_ok = tryboot
            elif f in MODEL_FILTERS:
                model_ok = f in CM0_FILTERS
            else:                       # EDID=, gpio, serial, board-type=, partition= ...: not emulated
                other_ok = False
            continue
        if not (model_ok and try_ok and other_ok):
            continue
        m = re.match(r"include\s+(\S+)$", line)
        if m:
            if depth < 4:
                parse_config(read, m.group(1), tryboot, log, depth + 1, state)
            continue
        if "=" in line:
            k, v = (x.strip() for x in line.split("=", 1))
            if k == "kernel" and v:
                state["kernel"] = v
    return state


def choose_kernel(read, tryboot, log=None):
    """The firmware's decision for one boot: (config file, files read, kernel name).
    tryboot.txt when the tryboot flag is set (config.txt if it is missing)."""
    cfg = "tryboot.txt" if tryboot else "config.txt"
    st = parse_config(read, cfg, tryboot, log=log)
    if tryboot and not st["files"]:
        if log:
            log("tryboot.txt missing: using config.txt")
        cfg = "config.txt"
        st = parse_config(read, cfg, tryboot, log=log)
    return cfg, st["files"], st["kernel"] or "kernel8.img"


def boot_select(img, tryboot, out, boot=None, log=None):
    """One (re)boot of the firmware for an external emulator (the `select` CLI):
    pick the kernel like Firmware.select_kernel / Firmware._restart and copy it
    to `out`.  A trial kernel that cannot be loaded makes the firmware hang
    until the user power-cycles: emulated as a normal boot (as _restart does).
    Returns dict(config, kernel, tryboot, files) or None (boot failed)."""
    log = log or (lambda m: None)
    sd = SdCard(img)
    n = f" {boot}" if boot is not None else ""
    while True:
        cfg, files, kernel = choose_kernel(sd.read, tryboot, log)
        if os.path.exists(out):
            os.remove(out)
        if sd.extract(kernel, out):
            log(f"boot{n}: {' + '.join(files) or cfg} -> {kernel}" + (" (tryboot)" if tryboot else ""))
            return dict(config=cfg, kernel=kernel, tryboot=tryboot, files=files)
        if not tryboot:
            log(f"boot failed: {kernel} not found on the SD card")
            return None
        log(f"{cfg}: {kernel} not found - power cycle")
        tryboot = False


class Firmware:
    def __init__(self, emu, ignore_tryboot=False, wdog_s=15.0, panic_reset_s=1.5, max_boots=40):
        self.emu = emu
        self.ignore_tryboot = ignore_tryboot
        self.wdog_s = wdog_s
        self.panic_reset_s = panic_reset_s
        self.max_boots = max_boots
        self.boots = 0
        self.tryboot = False          # the current boot is a tryboot (trial) boot
        self.restarting = False
        self.failed = None            # reason the firmware gave up
        self.boot_log = []            # (config file, kernel, tryboot) per boot
        self.readers = []
        self.dir = tempfile.mkdtemp(prefix="czfw-")
        self.sd = None
        self._orig_start = emu.start
        self._orig_wait = emu.wait

    # ---- logging (into czrun's log, so scripts can wait for it) ----------------
    def log(self, msg):
        line = f"[czfw] {msg}\n"
        with self.emu.log_lock:
            self.emu.log += line
        if not getattr(self.emu.args, "quiet", False):
            sys.stdout.write(line)
            sys.stdout.flush()

    # ---- the firmware's boot decision ---------------------------------------------
    def select_kernel(self, tryboot):
        cfg, files, kernel = choose_kernel(self.sd.read, tryboot, log=lambda m: self.log(m))
        self.boots += 1
        dest = os.path.join(self.dir, f"boot{self.boots}-{os.path.basename(kernel)}")
        if not self.sd.extract(kernel, dest):
            return None, cfg, kernel
        self.boot_log.append((cfg, kernel, tryboot))
        self.log(f"boot {self.boots}: {' + '.join(files) or cfg} -> {kernel}"
                 + (" (tryboot)" if tryboot else ""))
        return dest, cfg, kernel

    # ---- process plumbing -----------------------------------------------------------
    def reader(self, proc=None):
        """czrun's serial reader bound to one QEMU process; tags trial-boot faults."""
        emu = self.emu
        proc = proc or emu.proc
        self.readers.append(threading.current_thread())
        dec = codecs.getincrementaldecoder("utf-8")(errors="replace")   # incremental UTF-8
        while True:
            ch = proc.stdout.read1(4096) if hasattr(proc.stdout, "read1") else proc.stdout.read(1)
            if not ch:
                break
            text = dec.decode(ch).replace("\r", "")
            with emu.log_lock:
                new = emu.log + text
                if self.tryboot:
                    k = max(0, len(emu.log) - 32)
                    tail = new[k:]
                    for a, b in FAULT_TAGS:
                        tail = tail.replace(a, b)
                    new = new[:k] + tail
                emu.log = new
            if not emu.args.quiet:
                sys.stdout.write(text)
                sys.stdout.flush()

    def _guard(self, proc):
        me, q = os.getpid(), proc.pid
        subprocess.Popen(["/bin/sh", "-c", f"while kill -0 {me} 2>/dev/null && kill -0 {q} 2>/dev/null; do "
                          f"sleep 1; done; kill -0 {me} 2>/dev/null || kill -TERM {q} 2>/dev/null"],
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True, close_fds=True)

    def start(self):
        emu = self.emu
        if not emu.args.sd:
            raise RuntimeError("--fw needs --sd (the firmware boots from the SD card)")
        self.sd = SdCard(emu.args.sd)
        kernel, cfg, name = self.select_kernel(False)
        if not kernel:
            raise RuntimeError(f"--fw: {cfg} selects {name}, which is not on the SD card")
        emu.args.kernel = kernel
        qa = list(emu.args.qemu_arg or [])
        if "-no-reboot" not in qa:
            qa.append("-no-reboot")
        emu.args.qemu_arg = qa
        emu._reader = self.reader
        self._orig_start()
        self._features()
        threading.Thread(target=self._monitor, daemon=True).start()

    def _features(self):
        emu = self.emu
        if not emu.args.no_pv:
            f = emu.u32(HDR_HOST_FEATURES)
            if not f & F_FIRMWARE:
                emu.u32(HDR_HOST_FEATURES, f | F_FIRMWARE)

    def _restart(self, why):
        """The guest reset (or the emulated watchdog fired): boot again."""
        emu = self.emu
        self.restarting = True
        try:
            old = emu.proc
            for t in list(self.readers):        # drain the old QEMU's last output first
                t.join(2)
            self.readers = []
            flags = emu.u32(HDR_REBOOT_FLAGS) if not emu.args.no_pv else 0
            if not emu.args.no_pv:
                emu.u32(HDR_REBOOT_FLAGS, 0)          # one-shot: the firmware clears it
            tryboot = bool(flags & REBOOT_F_TRYBOOT)
            if tryboot and self.ignore_tryboot:
                self.log("tryboot flag set but ignored (--fw-no-tryboot)")
                tryboot = False
            self.log(f"reset ({why})")
            if self.boots >= self.max_boots:
                self.failed = f"more than {self.max_boots} boots"
                self.log(f"giving up: {self.failed}")
                return
            kernel, cfg, name = self.select_kernel(tryboot)
            if not kernel:
                if tryboot:
                    # the firmware cannot load the trial kernel: it hangs until the
                    # user power-cycles; emulate that power cycle (normal boot)
                    self.log(f"{cfg}: {name} not found - power cycle")
                    tryboot = False
                    kernel, cfg, name = self.select_kernel(False)
                if not kernel:
                    self.failed = f"{name} not found on the SD card"
                    self.log(f"boot failed: {self.failed}")
                    return
            self.tryboot = tryboot
            if not emu.args.no_pv:
                emu.u32(HDR_GUEST_STATE, 0)
                emu.u32(HDR_GUEST_MAGIC, 0)
            cmd = list(old.args)
            cmd[cmd.index("-kernel") + 1] = kernel
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.PIPE)
            self._guard(proc)
            emu.proc = proc
            threading.Thread(target=self.reader, args=(proc,), daemon=True).start()
            self._features()
        finally:
            self.restarting = False

    def _monitor(self):
        emu = self.emu
        panic_t = None
        hb, hb_t = None, time.time()
        proc = emu.proc
        while not emu.stop and not self.failed:
            if emu.proc is not proc:
                proc, panic_t, hb, hb_t = emu.proc, None, None, time.time()
            rc = proc.poll()
            if rc is not None:
                if emu.stop:
                    break
                if rc != 0:
                    self.failed = f"QEMU exited with status {rc}"
                    self.log(self.failed)
                    break
                self._restart("guest reboot")
                continue
            if self.tryboot and not emu.args.no_pv:
                st = emu.u32(HDR_GUEST_STATE)
                if st == STATE_PANIC:
                    if panic_t is None:
                        panic_t = time.time()
                        self.log(f"trial boot crashed: watchdog reset in {self.panic_reset_s:g} s")
                    elif time.time() - panic_t >= self.panic_reset_s:
                        self.restarting = True
                        self._kill(proc)
                        self._restart("watchdog: trial boot crashed")
                        continue
                h = emu.u32(HDR_HEARTBEAT)
                if h != hb:
                    hb, hb_t = h, time.time()
                elif st != STATE_PANIC and time.time() - hb_t > self.wdog_s:
                    self.log(f"trial boot hung for {self.wdog_s:g} s: watchdog reset")
                    self.restarting = True
                    self._kill(proc)
                    self._restart("watchdog: trial boot hung")
                    continue
            if not emu.args.no_pv and not emu.u32(HDR_HOST_FEATURES) & F_FIRMWARE:
                self._features()
            time.sleep(0.05)

    @staticmethod
    def _kill(proc):
        proc.terminate()
        try:
            proc.wait(3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(2)

    # ---- czrun's wait() across restarts ---------------------------------------------------
    def wait(self, pattern, timeout, start=0):
        emu = self.emu
        t_end = time.time() + timeout
        while True:
            if self._orig_wait(pattern, max(0.0, t_end - time.time()), start):
                return True
            if time.time() >= t_end or emu.stop or self.failed:
                return False
            if not (self.restarting or emu.proc.poll() == 0):
                return False                    # panic outside a trial, power off, ...
            while (self.restarting or emu.proc.poll() is not None) and time.time() < t_end and not self.failed:
                time.sleep(0.05)

    def cleanup(self):
        shutil.rmtree(self.dir, ignore_errors=True)


def attach(emu, ignore_tryboot=False, wdog_s=15.0, panic_reset_s=1.5):
    """Make czrun.Emu boot through the firmware emulation (call before emu.start())."""
    fw = Firmware(emu, ignore_tryboot=ignore_tryboot, wdog_s=wdog_s, panic_reset_s=panic_reset_s)
    emu.fw = fw
    emu.start = fw.start
    emu.wait = fw.wait
    orig_finish = emu.finish

    def finish():
        orig_finish()
        fw.cleanup()
    emu.finish = finish
    return fw


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description="Raspberry Pi boot firmware emulation: kernel choice for one boot "
                                             "(used by the GUI emulator core emu/core/czemu.c)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("select", help="pick the kernel from the SD image (config.txt / tryboot.txt) and extract it")
    s.add_argument("--sd", required=True, help="raw SD card image")
    s.add_argument("--tryboot", action="store_true", help="the tryboot flag is set (one-shot: the caller clears it)")
    s.add_argument("--out", required=True, help="write the chosen kernel image here")
    s.add_argument("--boot", type=int, help="boot number for the log line")
    a = ap.parse_args(argv)
    if not os.path.exists(a.sd):
        print(f"boot failed: SD image {a.sd} not found", flush=True)
        return 1
    if not shutil.which("mtype") or not shutil.which("mcopy"):
        print("boot failed: mtools (mtype, mcopy) not installed (brew install mtools)", flush=True)
        return 1
    res = boot_select(a.sd, a.tryboot, a.out, a.boot, log=lambda m: print(m, flush=True))
    if not res:
        return 1
    print(f"selected: config={res['config']} kernel={res['kernel']} tryboot={int(res['tryboot'])} "
          f"files={'+'.join(res['files']) or '-'}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
