"""Helpers for the CardputerOS integration tests (stdlib only).

The tests drive the real kernel in QEMU through tools/emu/czrun.py.  We import
czrun's Emu class so a test can interleave actions and checks (send a shell
command, wait for *its* output, take a screenshot, ...).  If czrun's API ever
changes incompatibly, every emulator test reports ERROR with the reason.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
import wave
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLS = os.path.join(ROOT, "tools")
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.join(TOOLS, "emu"))

CROSS = os.environ.get("CROSS", "aarch64-elf-")
FAULT_RX = re.compile(r"KERNEL PANIC|CPU EXCEPTION|panic:", re.I)
ANSI_RX = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b[()][A-Z0-9]|\x1b[=>]")


def strip_ansi(s):
    return ANSI_RX.sub("", s)


class Skip(Exception):
    """Feature not implemented (yet): the test reports SKIP."""


class Fail(Exception):
    """Expectation failed: the test reports FAIL."""


def check(cond, msg):
    if not cond:
        raise Fail(msg)


# --------------------------------------------------------------------------- build info
class BuildInfo:
    """What the linked kernel contains: defined symbols, shell commands, apps."""

    def __init__(self, build_dir):
        self.build_dir = build_dir
        self.kernel = os.path.join(build_dir, "kernel8.img")
        self.elf = os.path.join(build_dir, "kernel8.elf")
        self.map = os.path.join(build_dir, "kernel8.map")
        self.defined = set()
        self.weak = set()
        self.undefined = set()
        self.shell_cmds = []
        self.apps = []
        self.initcalls = []
        self.refresh()

    def refresh(self):
        if os.path.exists(self.elf):
            out = subprocess.run([CROSS + "nm", self.elf], stdout=subprocess.PIPE, text=True).stdout
            for ln in out.splitlines():
                parts = ln.split()
                # weak definitions (W/V) are the placeholder stubs of kernel/stubs: not a real feature
                if len(parts) == 3 and parts[1] not in ("U", "w", "v", "W", "V"):
                    self.defined.add(parts[2])
                elif len(parts) == 3:
                    self.weak.add(parts[2])
                elif len(parts) == 2 and parts[0] in ("U", "w"):
                    self.undefined.add(parts[1])
        if os.path.exists(self.map):
            txt = open(self.map, errors="replace").read()
            self.shell_cmds = sorted(set(re.findall(r"^\s*\.cz_shell_cmd\.([\w\-]+)", txt, re.M)))
            self.apps = sorted(set(re.findall(r"^\s*\.cz_app\.(\w+)", txt, re.M)))
            self.initcalls = re.findall(r"^\s*\.cz_initcall\.(\w+)\.(\w+)", txt, re.M)

    def has(self, *symbols):
        return all(s in self.defined for s in symbols)

    def has_cmd(self, *names):
        return all(n in self.shell_cmds for n in names)

    def first_cmd(self, *names):
        for n in names:
            if n in self.shell_cmds:
                return n
        return None


def czrun_help():
    r = subprocess.run([sys.executable, os.path.join(TOOLS, "emu", "czrun.py"), "-h"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return r.stdout


# --------------------------------------------------------------------------- guest
class _Args(argparse.Namespace):
    """czrun argument namespace; unknown attributes default to None so newer
    czrun versions with more options still work."""

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)
        return None


def _czrun_defaults():
    """Defaults of czrun's own argument parser (introspected, so new options get their defaults)."""
    import czrun  # noqa
    defaults = {}
    src = open(czrun.__file__).read()
    # cheap but robust: run czrun's main() parser construction by parsing an empty argv
    old_argv, old_parse = sys.argv, argparse.ArgumentParser.parse_args
    captured = {}

    def fake_parse(self, args=None, namespace=None):
        ns = old_parse(self, [], namespace)
        captured["ns"] = ns
        raise SystemExit(0)

    try:
        sys.argv = ["czrun.py"]
        argparse.ArgumentParser.parse_args = fake_parse
        try:
            czrun.main()
        except SystemExit:
            pass
    finally:
        argparse.ArgumentParser.parse_args = old_parse
        sys.argv = old_argv
    if "ns" in captured:
        defaults = vars(captured["ns"])
    del src
    base = {"qemu": "qemu-system-aarch64", "qemu_arg": [], "scale": 2, "battery": 80, "timeout": 20,
            "gdb": False, "linger": 0.5, "quiet": True, "no_pv": False, "run": "", "script": None,
            "expect": None, "audio": None, "sd": None}
    base.update(defaults)
    return base


class Guest:
    """One QEMU run of the kernel (PV emulator mode unless no_pv=True)."""

    def __init__(self, kernel, sd=None, audio=None, net=False, no_pv=False, battery=80,
                 timeout=20, log_path=None, extra=None, scale=2):
        import czrun  # noqa
        self.czrun = czrun
        d = _czrun_defaults()
        args = _Args(**d)
        args.kernel, args.sd, args.audio = kernel, sd, audio
        args.no_pv, args.battery, args.quiet, args.scale = no_pv, battery, True, scale
        args.timeout = timeout
        if net:
            args.net = True
        for k, v in (extra or {}).items():
            setattr(args, k, v)
        self.args = args
        self.emu = czrun.Emu(args)
        self.log_path = log_path
        self.started = False
        self.t_start = None

    # -- lifecycle --
    def __enter__(self):
        self.start()
        return self

    def __exit__(self, *exc):
        self.stop()

    def _utf8_reader(self):
        """Serial reader with an incremental UTF-8 decoder (multi-byte characters split across
        reads must not turn into U+FFFD).  Used while czrun's own reader decodes per chunk."""
        import codecs
        emu = self.emu
        dec = codecs.getincrementaldecoder("utf-8")("replace")
        while True:
            ch = emu.proc.stdout.read1(4096) if hasattr(emu.proc.stdout, "read1") else emu.proc.stdout.read(1)
            if not ch:
                break
            text = dec.decode(ch).replace("\r", "")
            with emu.log_lock:
                emu.log += text

    def start(self):
        self.t_start = time.time()
        import inspect
        try:
            src = inspect.getsource(type(self.emu)._reader)
        except (OSError, TypeError, AttributeError):
            src = "incremental"
        if "incremental" not in src and "proc.stdout" in src:
            self.emu._reader = self._utf8_reader
        out = sys.stdout
        try:
            sys.stdout = open(os.devnull, "w")       # czrun prints helper/forward info
            self.emu.start()
        finally:
            sys.stdout.close()
            sys.stdout = out
        self.started = True
        return self

    def stop(self):
        if not self.started:
            return
        self.started = False
        out = sys.stdout
        try:
            sys.stdout = open(os.devnull, "w")       # czrun prints the audio summary
            self.emu.finish()
        finally:
            sys.stdout.close()
            sys.stdout = out
        if self.log_path:
            os.makedirs(os.path.dirname(self.log_path), exist_ok=True)
            with open(self.log_path, "w") as f:
                f.write(self.log)

    # -- log --
    @property
    def log(self):
        with self.emu.log_lock:
            return self.emu.log

    def mark(self):
        return len(self.log)

    def since(self, mark):
        return self.log[mark:]

    def faulted(self):
        m = FAULT_RX.search(self.log)
        return m.group(0) if m else None

    def alive(self):
        return self.emu.proc is not None and self.emu.proc.poll() is None

    def wait(self, regex, timeout=10, start=0, flags=0, allow_fault=False):
        """Wait until regex matches the log after offset `start`. Returns the match or None
        (also at once when the guest faulted, unless allow_fault: tests that panic on purpose)."""
        rx = re.compile(regex, flags)
        t0 = time.time()
        while True:
            m = rx.search(self.log, start)
            if m:
                return m
            if time.time() - t0 > timeout or not self.alive() or (not allow_fault and self.faulted()):
                return None
            time.sleep(0.05)

    def wait_quiet(self, quiet_s=0.5, timeout=10):
        """Wait until no new log output arrived for quiet_s seconds."""
        t0 = time.time()
        n, last_change = len(self.log), time.time()
        while time.time() - t0 < timeout:
            time.sleep(0.05)
            m = len(self.log)
            if m != n:
                n, last_change = m, time.time()
            elif time.time() - last_change >= quiet_s:
                return True
        return False

    def boot(self, timeout=15):
        m = self.wait(r"boot complete in (\d+) ms", timeout)
        if not m:
            raise Fail("no 'boot complete' within %ds%s" % (timeout, self._fault_note()))
        return int(m.group(1))

    def _fault_note(self):
        f = self.faulted()
        if f:
            i = self.log.find(f)
            return " — guest fault: " + self.log[max(0, i - 200):i + 600].strip()
        return ""

    # -- serial console --
    def serial(self, text):
        data = text.replace("\n", "\r")
        self.emu.proc.stdin.write(data.encode())
        self.emu.proc.stdin.flush()

    def cmd(self, line, timeout=8, expect=None, quiet_s=0.6):
        """Send a shell command on the serial console and return its output (everything the
        guest printed until it went quiet, or until `expect` matched)."""
        m0 = self.mark()
        self.serial(line + "\n")
        if expect:
            if not self.wait(expect, timeout, start=m0):
                raise Fail(f"`{line}`: expected /{expect}/ not seen; got: {self.since(m0)[-600:]!r}"
                           + self._fault_note())
            self.wait_quiet(0.3, 3)
        else:
            self.wait(r"\S", min(timeout, 3), start=m0 + len(line))
            self.wait_quiet(quiet_s, timeout)
        out = strip_ansi(self.since(m0))
        if self.faulted():
            raise Fail(f"guest fault while running `{line}`" + self._fault_note())
        return out

    # -- keyboard / screen / power --
    def key(self, name, mods=""):
        cz = self.czrun
        m = 0
        for x in filter(None, mods.split("+")):
            m |= {"shift": cz.MOD_SHIFT, "ctrl": cz.MOD_CTRL, "alt": cz.MOD_ALT, "fn": cz.MOD_FN,
                  "sym": cz.MOD_SYM}[x.lower()]
        if name.upper() in cz.KEYS:
            self.emu.key(cz.KEYS[name.upper()], m, 0)
        else:
            code, sm = cz.char_to_code(name)
            self.emu.key(code, m | sm, ord(name) if len(name) == 1 else 0)

    def hold(self, name, down):
        """Press a key and keep it down, or let it go."""
        code, _ = self.czrun.char_to_code(name)
        self.emu.push_event(2, 1 if down else 0, code=code, mods=0, ch=ord(name) if down else 0)

    def type(self, text):
        self.emu.type_text(text)

    def shot(self, path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        return self.emu.screenshot(path)

    def hshot(self, path, scale=0.5):
        """Screenshot of the emulated HDMI monitor (czrun --hdmi); None when its output is off."""
        os.makedirs(os.path.dirname(path), exist_ok=True)
        return self.emu.hdmi_screenshot(path, scale)

    def mouse(self, rest):
        """czrun's `mouse` verb (needs extra={"mouse": ...}): move / at / click / wheel."""
        err = self.emu.mouse(rest)
        if err:
            raise Fail(f"mouse {rest}: {err}")

    def usbkey(self, rest, verb="usbkey"):
        """czrun's USB keyboard verbs (needs extra={"usbkbd": "1"}): usbkey, usbkey_down, usbkey_up,
        usbtype."""
        err = self.emu.usbkey(verb, rest)
        if err:
            raise Fail(f"{verb} {rest}: {err}")

    def qmp(self, cmd, args=None):
        """A QMP command to QEMU (with --mouse / --usbkbd), e.g. device_del."""
        return self.emu.qmp_cmd(cmd, args)

    def hdmi_plug(self, plugged):
        self.emu.u32(self.czrun.OFF_HEADER + self.czrun.HDR_HDMI_HPD, 1 if plugged else 0)

    def frame_seq(self):
        return self.emu.u32(self.czrun.OFF_DISPLAY + 16)

    def battery(self, pct):
        self.emu.u32(self.czrun.OFF_POWER, int(pct))

    def power_button(self):
        o = self.czrun.OFF_POWER + 12
        self.emu.u32(o, self.emu.u32(o) + 1)


# --------------------------------------------------------------------------- images
def read_png(path):
    """Decode the PNGs czrun writes (8-bit RGB, non-interlaced). Returns (w, h, rows of bytes)."""
    data = open(path, "rb").read()
    check(data[:8] == b"\x89PNG\r\n\x1a\n", f"{path}: not a PNG")
    pos, idat = 8, b""
    w = h = 0
    while pos < len(data):
        ln, typ = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
            check(depth == 8 and ctype == 2, "unsupported PNG format")
        elif typ == b"IDAT":
            idat += body
        pos += 12 + ln
    raw = zlib.decompress(idat)
    stride = w * 3
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:
            for i in range(3, stride):
                line[i] = (line[i] + line[i - 3]) & 255
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif f != 0:
            raise Fail(f"PNG filter {f} not supported")
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def image_stats(path):
    """(unique colours, fraction of pixels different from the most common colour)."""
    w, h, rows = read_png(path)
    counts = {}
    for r in rows[::2]:
        for x in range(0, len(r), 6):
            c = r[x:x + 3]
            counts[c] = counts.get(c, 0) + 1
    total = sum(counts.values())
    top = max(counts.values()) if counts else 0
    return len(counts), (1 - top / total) if total else 0.0


def image_diff(a, b):
    """Fraction of sampled pixels that differ between two PNGs."""
    _, _, ra = read_png(a)
    _, _, rb = read_png(b)
    n = d = 0
    for y in range(0, min(len(ra), len(rb)), 2):
        for x in range(0, min(len(ra[y]), len(rb[y])), 6):
            n += 1
            d += ra[y][x:x + 3] != rb[y][x:x + 3]
    return d / n if n else 0.0


# --------------------------------------------------------------------------- audio
def wav_analysis(path):
    """Returns dict(rms_dbfs, peak, seconds, rate, channels, freq_hz (zero-crossing estimate))."""
    with wave.open(path, "rb") as w:
        ch, rate, n = w.getnchannels(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    import array
    a = array.array("h")
    a.frombytes(raw[: len(raw) // 2 * 2])
    if sys.byteorder == "big":
        a.byteswap()
    left = a[0::ch] if ch > 1 else a
    if not left:
        return dict(rms_dbfs=-120.0, peak=0, seconds=0.0, rate=rate, channels=ch, freq_hz=0.0, active_s=0.0)
    import math
    # only analyse the loud part (skip leading/trailing silence)
    win = max(1, rate // 50)
    active = [i for i in range(0, len(left) - win, win)
              if max(abs(v) for v in left[i:i + win]) > 300]
    seg = left[active[0]:active[-1] + win] if active else left
    ss = sum(v * v for v in seg) / max(1, len(seg))
    rms = math.sqrt(ss)
    zc = sum(1 for i in range(1, len(seg)) if (seg[i - 1] < 0) != (seg[i] < 0))
    return dict(rms_dbfs=20 * math.log10(max(rms, 1e-9) / 32768), peak=max(abs(v) for v in left),
                seconds=len(left) / rate, rate=rate, channels=ch,
                freq_hz=zc / 2 / (len(seg) / rate) if seg else 0.0, active_s=len(active) * win / rate)


def which(tool):
    return shutil.which(tool)


# --------------------------------------------------------------------------- registry
TESTS = []


def test(name, area, slow=False):
    """Decorator: register fn(ctx) as an integration test.  Return a short detail string."""
    def deco(fn):
        TESTS.append(dict(name=name, area=area, fn=fn, slow=slow, doc=(fn.__doc__ or "").strip()))
        return fn
    return deco
