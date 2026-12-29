#!/usr/bin/env python3
"""Talk to a Cardputer Zero over its USB serial console (stdlib only).

Device: `usb console on` once (or usb.console=1 in system/settings.ini),
USB switch on Slave, right USB-C port to the computer.  It shows up as a CDC
ACM port (macOS /dev/cu.usbmodem*, Linux /dev/ttyACM*, Windows COMn) and is
found by its USB ID 1209:0001 "Cardputer Zero", never another board's port.
Windows needs pyserial (`pip install pyserial`) and has no `shell`.  Emulator: run
`python3 tools/emu/usbhost.py serial --link /tmp/cz.pty` and use --port /tmp/cz.pty.

  python3 tools/czterm.py run 'wifi test'           # output + the command's exit status
  python3 tools/czterm.py get /sd/system/logs/boot.log boot.log
  python3 tools/czterm.py logs build/hwlogs/live     # every file of /sd/system/logs
  python3 tools/czterm.py put local.bin /sd/x.bin    # binary upload (recv), SHA-256 checked
  python3 tools/czterm.py zclaw-server              # register an inference endpoint over USB
  python3 tools/czterm.py shot screen.png            # the device's screen (`screenshot`), 2x PNG
  python3 tools/czterm.py update build/default/kernel8.img
        # .czu -> card -> `update apply` -> trial boot -> waits for the new
        # build to answer and to commit (falls back to the old one by itself)
  python3 tools/czterm.py wait | shell | ports
  python3 tools/czterm.py batch -f tests/device/v3d.czb --out build/hw/v3d
        # many commands over one connection, with @shot / @expect / @status
        # checks; prints PASS/FAIL and the time of each step

`get` and `shot` use the device's `send` (base64 + SHA-256), a third of the
bytes of `hexdump -C`; on a build without it they fall back to hexdump.
"""
import argparse
import base64
import glob
import hashlib
import os
import re
import select
import struct
import subprocess
import sys
import tempfile
import time
import zlib

WINDOWS = sys.platform == "win32"
if not WINDOWS:
    import termios
    import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ANSI = re.compile(rb"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b[()][0-9A-Za-z]|\x1b[=>]")
END_RE = re.compile(rb"##CZEND (-?\d+)##")


class CzError(Exception):
    pass


CZ_VID, CZ_PID = 0x1209, 0x0001         # services/usb (pid.codes test PID: also check the name)


def _macos_ports():
    """Serial ports of USB devices 1209:0001 named "Cardputer Zero" (ioreg).
    Devices behind hubs are nested in the tree: properties belong to the
    innermost USB device above them."""
    try:
        out = subprocess.run(["ioreg", "-r", "-c", "IOUSBHostDevice", "-l", "-w0"], capture_output=True,
                             text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    found, stack = [], []                               # stack: (column, device)
    for line in out.splitlines():
        col = line.find("+-o ")
        if col >= 0:
            while stack and stack[-1][0] >= col:
                stack.pop()
            if "<class IOUSBHostDevice" in line:
                dev = {"name": line[col + 4:].split("@")[0].split("  <")[0], "ports": []}
                found.append(dev)
                stack.append((col, dev))
            continue
        if not stack:
            continue
        m = re.search(r'"(idVendor|idProduct|USB Serial Number|IOCalloutDevice)" = (?:"([^"]*)"|(\d+))', line)
        if m:
            dev = stack[-1][1]
            key = m.group(1)
            val = m.group(2) if m.group(2) is not None else int(m.group(3))
            if key == "IOCalloutDevice":
                dev["ports"].append(val)
            else:
                dev.setdefault(key, val)
    res = []
    for d in found:
        if d.get("idVendor") == CZ_VID and d.get("idProduct") == CZ_PID and \
                (d["name"].startswith("Cardputer") or str(d.get("USB Serial Number", "")).startswith("CZ")):
            res += [p for p in d["ports"] if p.startswith("/dev/cu.") and p not in res]
    return res


def _linux_ports():
    res = []
    for tty_dir in sorted(glob.glob("/sys/class/tty/ttyACM*")):
        dev = os.path.realpath(os.path.join(tty_dir, "device"))
        for up in (os.path.dirname(dev), os.path.dirname(os.path.dirname(dev))):
            try:
                vid = int(open(os.path.join(up, "idVendor")).read(), 16)
                pid = int(open(os.path.join(up, "idProduct")).read(), 16)
                prod = open(os.path.join(up, "product")).read().strip() if os.path.exists(
                    os.path.join(up, "product")) else ""
            except (OSError, ValueError):
                continue
            if (vid, pid) == (CZ_VID, CZ_PID) and prod.startswith("Cardputer"):
                res.append("/dev/" + os.path.basename(tty_dir))
            break
    return res


def _windows_ports():
    """COM ports of 1209:0001 whose USB serial number is the Cardputer's "CZ..."
    (Windows reports no product name for CDC ACM ports)."""
    try:
        from serial.tools import list_ports
    except ImportError:
        raise CzError("Windows: pyserial is needed (pip install pyserial)")
    return [p.device for p in list_ports.comports()
            if (p.vid, p.pid) == (CZ_VID, CZ_PID) and str(p.serial_number or "").startswith("CZ")]


def ports():
    """Cardputer serial ports only (USB 1209:0001 "Cardputer Zero"): never some
    other board's /dev/cu.usbmodem* or COM port."""
    if WINDOWS:
        return _windows_ports()
    return _macos_ports() if sys.platform == "darwin" else _linux_ports()


LOOKBACK = 4096                               # read_until(): the longest match


class Port:
    def __init__(self, path=None, wait=0.0, log=None):
        self.log = log or (lambda s: None)
        self.path = path
        self.fd = None
        self.ser = None                       # Windows: a pyserial port
        self.buf = bytearray()
        self.open(wait)

    def open(self, wait=0.0):
        t0 = time.monotonic()
        while True:
            path = self.path or (ports() or [None])[0]
            if path and (WINDOWS or os.path.exists(path)):
                try:
                    if WINDOWS:
                        import ctypes
                        import serial
                        self.ser = serial.Serial(path, 115200, timeout=0, write_timeout=10)
                        self.ser.dtr = self.ser.rts = True
                        self.rx, self.read_ms = ctypes.create_string_buffer(65536), None
                    else:
                        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
                    break
                except (OSError, ValueError) as e:
                    if time.monotonic() - t0 > wait:
                        raise CzError(f"{path}: {e}")
            elif time.monotonic() - t0 > wait:
                raise CzError("no Cardputer serial port (USB switch on Slave, right USB-C to this computer, "
                              "`usb console on` on the device)" if not self.path else f"{self.path}: not found")
            time.sleep(0.25)
        self.cur = path
        self.buf = bytearray()
        if WINDOWS:
            return
        try:
            tty.setraw(self.fd)
            a = termios.tcgetattr(self.fd)
            a[2] |= termios.CLOCAL | termios.CREAD
            a[4] = a[5] = termios.B115200
            termios.tcsetattr(self.fd, termios.TCSANOW, a)
        except termios.error:
            pass                              # a pty from usbhost.py
        try:
            import fcntl
            fcntl.ioctl(self.fd, getattr(termios, "TIOCMBIS", 0x8004746C),
                        (getattr(termios, "TIOCM_DTR", 2) | getattr(termios, "TIOCM_RTS", 4)).to_bytes(4, "little"))
        except (OSError, ImportError):
            pass
        self.buf = bytearray()

    def close(self):
        if self.ser is not None:
            try:
                self.ser.close()
            except OSError:
                pass
            self.ser = None
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None

    def write(self, data):
        if self.ser is not None:
            try:
                self.ser.write(data)
                self.ser.flush()
            except Exception as e:            # serial.SerialException / timeout: the device went away
                raise CzError(f"port gone ({e})")
            return
        view = memoryview(data)
        while view:
            try:
                n = os.write(self.fd, view)
                view = view[n:]
            except BlockingIOError:
                select.select([], [self.fd], [], 1.0)
            except OSError as e:
                raise CzError(f"port gone ({e})")

    def read_some(self, timeout):
        if self.ser is not None:
            try:
                return self._read_windows(timeout)
            except Exception as e:
                raise CzError(f"port gone ({e})")
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return b""
        try:
            data = os.read(self.fd, 65536)
        except BlockingIOError:
            return b""
        except OSError as e:
            raise CzError(f"port gone ({e})")
        if not data:
            raise CzError("port closed")
        return data

    def _read_windows(self, timeout):
        """What has arrived, or the first bytes that do within `timeout`.

        Windows' driver keeps 16 KiB (more cannot be set) and loses whole packets when nobody
        reads them in time, without an error.  pyserial's read() cannot return early, and each
        change of its timeout sets up the port again (9 control requests), so this asks Windows."""
        import ctypes
        from serial import win32
        h, ov, ms = self.ser._port_handle, self.ser._overlapped_read, max(int(timeout * 1000), 1)
        if ms != self.read_ms:
            t = win32.COMMTIMEOUTS()
            t.ReadIntervalTimeout = t.ReadTotalTimeoutMultiplier = win32.MAXDWORD
            t.ReadTotalTimeoutConstant = ms
            t.WriteTotalTimeoutConstant = 10000
            if not win32.SetCommTimeouts(h, ctypes.byref(t)):
                raise ctypes.WinError()
            self.read_ms = ms
        n = win32.DWORD()
        win32.ResetEvent(ov.hEvent)
        if not win32.ReadFile(h, self.rx, len(self.rx), ctypes.byref(n), ctypes.byref(ov)) and \
                win32.GetLastError() not in (win32.ERROR_SUCCESS, win32.ERROR_IO_PENDING):
            raise ctypes.WinError()
        if not win32.GetOverlappedResult(h, ctypes.byref(ov), ctypes.byref(n), True):
            raise ctypes.WinError()
        return ctypes.string_at(self.rx, n.value)

    def read_until(self, pattern, timeout):
        """Read until regex `pattern` matches the buffer; returns (match, text up to its end).
        No match may be longer than LOOKBACK: only that much is searched again, because a search
        of all the megabytes of a file at each read is too slow for the driver (_read_windows)."""
        t0 = time.monotonic()
        seen = 0
        while True:
            m = pattern.search(self.buf, max(seen - LOOKBACK, 0))
            if m:
                text, self.buf = bytes(self.buf[:m.end()]), self.buf[m.end():]
                return m, text
            seen = len(self.buf)
            left = timeout - (time.monotonic() - t0)
            if left <= 0:
                raise CzError(f"timeout after {timeout:g} s (got {ANSI.sub(b'', self.buf)[-300:]!r})")
            self.buf += self.read_some(min(left, 0.5))

    def drain(self, quiet=0.3, limit=3.0):
        t0 = time.monotonic()
        last = time.monotonic()
        while time.monotonic() - t0 < limit and time.monotonic() - last < quiet:
            if self.read_some(0.05):
                last = time.monotonic()
        self.buf = bytearray()

    _n = 0

    def run(self, cmd, timeout=60.0):
        """Run one shell line; returns (status, output text)."""
        Port._n += 1
        n = Port._n
        self.drain(0.15, 1.0)
        self.write(b"\x15")                   # Ctrl+U: clear a half-typed line
        line = f'{cmd} ; echo -e "\\x23\\x23CZEND $?\\x23\\x23"\r'.encode()
        self.write(line)
        m, text = self.read_until(END_RE, timeout)
        status = int(m.group(1))
        # output = after the (last redraw of the) echoed command line, before the marker;
        # a session banner / prompt printed first is dropped with it
        body = text[:m.start()]
        i = body.rfind(b"CZEND $?")
        if i >= 0:
            j = body.find(b"\n", i)
            body = body[j + 1:] if j >= 0 else b""
        out = ANSI.sub(b"", body).replace(b"\r\n", b"\n").replace(b"\r", b"")
        return status, out.decode("utf-8", "replace")

    def put(self, local, remote, timeout=120.0):
        with open(local, "rb") as f:
            return self.put_bytes(f.read(), remote, timeout, local)

    def put_bytes(self, data, remote, timeout=120.0, local="<memory>"):
        sha = hashlib.sha256(data).hexdigest()
        self.drain(0.15, 1.0)
        self.write(b"\x15")
        self.write(f"recv {remote} {len(data)} {sha}\r".encode())
        m, _ = self.read_until(re.compile(rb"recv: (ready for \d+ bytes|FAILED[^\r\n]*)"), 15.0)
        if b"FAILED" in m.group(0):
            raise CzError(m.group(0).decode())
        t0 = time.monotonic()
        # The device reads up to 4 KiB at a time, and a shorter end shows by a short USB
        # packet only.  Whole packets (512 bytes) have none: the last byte then goes alone.
        end = len(data) - (len(data) % 512 == 0 and len(data) % 4096 != 0)
        for i in range(0, end, 16384):
            self.write(data[i:min(i + 16384, end)])
        if end < len(data):
            self.write(data[end:])
        m, _ = self.read_until(re.compile(rb"recv: (OK [0-9a-f]{64}|FAILED[^\r\n]*)"), timeout)
        if b"FAILED" in m.group(0):
            raise CzError(m.group(0).decode())
        dt = time.monotonic() - t0
        self.log(f"put {local} -> {remote}: {len(data)} bytes in {dt:.1f} s ({len(data) / max(dt, 1e-3) / 1024:.0f} KiB/s)")
        return sha


SHOT_TMP = "/sd/czterm-shot.bmp"
HEX_RE = re.compile(r"^([0-9a-f]{8})  ((?:[0-9a-f]{2}  ?)+)")
SEND_RE = re.compile(r"send: BEGIN (-?\d+)\n(.*?)send: OK ([0-9a-f]{64}) (\d+)", re.S)


def fetch_file(p, remote, timeout):
    """A file's bytes: `send` (base64 + SHA-256, checked), or `hexdump -C` on
    builds that do not have it."""
    st, out = p.run(f"send {remote}", max(timeout, 60))
    m = SEND_RE.search(out)
    if st == 0 and m:
        data = base64.b64decode("".join(m.group(2).split()))
        if len(data) != int(m.group(4)) or hashlib.sha256(data).hexdigest() != m.group(3):
            raise CzError(f"send {remote}: {len(data)} bytes, size or SHA-256 mismatch")
        return data
    if "send: FAILED" in out:
        raise CzError(out.strip())
    st, out = p.run(f"hexdump -C {remote}", max(timeout, 120))
    if st:
        raise CzError(f"hexdump {remote}: " + out.strip()[-200:])
    data = bytearray()
    for line in out.splitlines():
        m = HEX_RE.match(line)
        if m and int(m.group(1), 16) == len(data):
            data += bytes.fromhex(m.group(2).replace(" ", ""))[:16]
    return bytes(data)


def fetch_screenshot(p, timeout):
    """The device's screen: `screenshot` writes a 16-bit BMP to the card, read
    back with fetch_file and removed.  Returns (w, h, RGB565 little-endian
    pixels, rows top-down)."""
    st, out = p.run(f"screenshot {SHOT_TMP}", timeout)
    if st:
        raise CzError("screenshot failed: " + out.strip())
    data = bytearray(fetch_file(p, SHOT_TMP, timeout))
    p.run(f"rm {SHOT_TMP}", timeout)
    if len(data) < 66 or data[:2] != b"BM" or len(data) != struct.unpack_from("<I", data, 2)[0]:
        raise CzError(f"screenshot: got {len(data)} bytes, not a whole BMP")
    off, = struct.unpack_from("<I", data, 10)
    w, h = struct.unpack_from("<ii", data, 18)
    bpp, = struct.unpack_from("<H", data, 28)
    if bpp != 16:
        raise CzError(f"screenshot: {bpp} bpp BMP")
    stride = w * 2
    rows = [bytes(data[off + y * stride: off + (y + 1) * stride]) for y in range(abs(h))]
    if h > 0:
        rows.reverse()                    # bottom-up BMP
    return w, abs(h), b"".join(rows), bytes(data)


def write_png(path, rgb565, w, h, scale=1):
    px = struct.unpack("<%dH" % (w * h), rgb565)
    raw = bytearray()
    for y in range(h):
        row = bytearray()
        for c in px[y * w:(y + 1) * w]:
            r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
            row += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))) * scale
        raw += (b"\x00" + bytes(row)) * scale

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w * scale, h * scale, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b""))


def connect(a, wait=None):
    return Port(a.port, a.wait if wait is None else wait, log=lambda s: print(s, file=sys.stderr))


def wait_update_commit(p, want):
    # update.commit_s allows up to 300 s, then the slot is read back.
    deadline = time.monotonic() + 360
    while True:
        st, us = p.run("update status", 60.0)
        state = re.search(r"^state:\s+(\w+)", us, re.M)
        running = re.search(r"^running: .*?build ([0-9a-f]{16})", us, re.M)
        if st or not state or (want and (not running or running[1] != want)):
            raise CzError(f"cannot confirm the requested build\n{us}")
        if state[1] == "committed":
            return us
        if state[1] != "trial" or time.monotonic() >= deadline:
            raise CzError(f"update did not commit\n{us}")
        time.sleep(1)


def cmd_update(a):
    img = a.file
    tmpdir = tempfile.mkdtemp(prefix="czterm")
    if img.endswith(".czu"):
        czu = img
    else:
        czu = os.path.join(tmpdir, "remote.czu")
        subprocess.run([sys.executable, os.path.join(ROOT, "tools/mkupdate.py"), "-k", img, "-o", czu],
                       check=True, stdout=subprocess.DEVNULL)
    import mkupdate
    try:
        package = mkupdate.read_package(czu)
    except (OSError, mkupdate.PackageError) as e:
        raise CzError(str(e)) from e
    want = package["build"]
    p = connect(a)
    st, out = p.run("version")
    print(out.strip())
    st, us = p.run("update status")
    if "tryboot: NOT available" in us and "reboot flags" in us:
        # the firmware mailbox stopped answering (seen after heavy V3D use);
        # a reboot brings it back, and a trial boot is not possible without it
        print("tryboot not available (" + us.split("NOT available - ")[-1].strip() + "): rebooting first")
        p.write(b"reboot\r")
        p.close()
        time.sleep(3)
        p = Port(a.port, 120.0)
        p.run("version", 30.0)
    install_timeout = 120.0 + package["probe_size"] / (128 * 1024)
    p.put(czu, "/sd/remote-update.czu", timeout=install_timeout)
    p.write(b"update apply /sd/remote-update.czu\r")
    try:
        _, text = p.read_until(re.compile(rb"Rebooting into the new version|update: [^\r\n]+\r\n"), install_timeout)
        txt = ANSI.sub(b"", text).decode("utf-8", "replace")
        if "Rebooting" not in txt:
            raise CzError("install failed:\n" + txt.strip())
        print("installed, device reboots (trial boot)")
    finally:
        pass
    p.close()
    time.sleep(3)
    p = None
    t0 = time.monotonic()
    while time.monotonic() - t0 < 120:
        try:
            p = Port(a.port, 5.0)
            st, out = p.run("version", 10.0)
            break
        except CzError:
            if p:
                p.close()
            p = None
            time.sleep(1)
    if not p:
        raise CzError("the device did not come back on USB within 120 s (check the screen; the old "
                      "version boots again by itself if the new one fails)")
    print(out.strip())
    running = re.search(r"build: ([0-9a-f]{16})", out)
    if want and running and running.group(1) != want:
        st, us = p.run("update status")
        raise CzError(f"running {running.group(1)}, not the new {want} (trial boot failed?)\n{us}")
    print("waiting for the trial boot to commit...")
    print(wait_update_commit(p, want).strip())
    p.run("rm /sd/remote-update.czu")
    return 0


def save_shot(p, out, timeout, scale=2):
    w, h, pix, bmp = fetch_screenshot(p, timeout)
    d = os.path.dirname(out)
    if d:
        os.makedirs(d, exist_ok=True)
    if out.lower().endswith(".bmp"):
        with open(out, "wb") as f:
            f.write(bmp)
    else:
        write_png(out, pix, w, h, max(1, scale))
    return w, h


def run_batch(p, lines, outdir, timeout, log):
    """Lines: a shell command, or a directive about the last command:
         @expect REGEX      its output must match (re.M)
         @reject REGEX      its output must not match
         @status N          its exit status must be N (default: 0 is checked
                            only when no @status follows)
         @shot NAME.png     screenshot into --out
         @sleep SECONDS
         # comment
    Returns the number of failed checks."""
    fails, steps = 0, []
    last = None                                   # [cmd, status, out, checked_status]

    def close_last():
        nonlocal fails
        if last and not last[3] and last[1] != 0:
            fails += 1
            log(f"  FAIL status {last[1]} (expected 0)")

    t_all = time.monotonic()
    for raw in lines:
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        t0 = time.monotonic()
        if line.startswith("@"):
            word, _, arg = line[1:].partition(" ")
            arg = arg.strip()
            if word in ("expect", "reject"):
                hit = bool(last and re.search(arg, last[2], re.M))
                ok = hit if word == "expect" else not hit
                log(f"  {'ok  ' if ok else 'FAIL'} {word} /{arg}/")
                fails += not ok
            elif word == "status":
                if last:
                    last[3] = True
                    ok = last[1] == int(arg)
                    log(f"  {'ok  ' if ok else 'FAIL'} status {last[1]} == {arg}")
                    fails += not ok
            elif word == "shot":
                path = os.path.join(outdir, arg) if outdir else arg
                w, h = save_shot(p, path, timeout)
                log(f"@shot {path} ({w}x{h}, {time.monotonic() - t0:.1f} s)")
            elif word == "sleep":
                time.sleep(float(arg))
            else:
                raise CzError(f"batch: unknown directive @{word}")
            continue
        close_last()
        st, out = p.run(line, timeout)
        dt = time.monotonic() - t0
        last = [line, st, out, False]
        steps.append((line, st, dt))
        log(f"$ {line}   [status {st}, {dt:.1f} s]")
        for o in out.rstrip("\n").splitlines():
            log("  | " + o)
    close_last()
    log(f"== {'PASS' if not fails else f'FAIL ({fails})'}: {len(steps)} commands in "
        f"{time.monotonic() - t_all:.1f} s")
    return fails


# Keep the defaults and byte limits aligned with apps/settings/infer_cfg.{c,h}.
ZCLAW_SERVERS = {
    "openai": ("OpenAI", "https://api.openai.com/v1/responses"),
    "anthropic": ("Anthropic", "https://api.anthropic.com/v1/messages"),
    "gemini": ("Google Gemini", "https://generativelanguage.googleapis.com/v1beta/interactions"),
    "openrouter": ("OpenRouter", "https://openrouter.ai/api/v1/chat/completions"),
}


def zclaw_config(a):
    import getpass
    import warnings
    from urllib.parse import urlsplit

    provider = a.provider or ("custom" if a.url else None)
    if not provider:
        names = [*ZCLAW_SERVERS, "custom"]
        for i, name in enumerate(names, 1):
            print(f"{i}. {name}")
        choice = input("接続先 (1-5): ").strip().lower()
        provider = names[int(choice) - 1] if re.fullmatch("[1-5]", choice) else choice
    if provider == "custom":
        url = (a.url or input("API URL: ")).strip().rstrip("/")
        try:
            parts = urlsplit(url)
            host = parts.hostname
            _ = parts.port  # reject invalid ports
        except ValueError:
            raise CzError("URL が不正です") from None
        if (not host or not url.startswith(("http://", "https://")) or not url.isascii()
                or re.search(r'[\x00-\x20\x7f?#@"\\<>]', url)):
            raise CzError("鍵やクエリを含まない HTTP/HTTPS URL を指定してください")
        if not parts.path.endswith(("/chat/completions", "/responses", "/messages", "/interactions")):
            url += ("" if parts.path else "/v1") + "/chat/completions"
        name = host
    elif provider in ZCLAW_SERVERS and not a.url:
        name, url = ZCLAW_SERVERS[provider]
    else:
        raise CzError("独自の URL は custom を選択してください")
    model = (a.model or input("モデル ID: ")).strip()
    name = (a.name or name).strip()
    for field, value, limit in (("名前", name, 39), ("URL", url, 199), ("モデル", model, 95)):
        if not value or not value.isprintable() or len(value.encode()) > limit:
            raise CzError(f"{field} は 1〜{limit} バイトで指定してください")
    print(f"{name} / {model} → {url}")
    if a.key_env:
        key = os.environ.get(a.key_env)
        if not key:
            raise CzError("指定した環境変数が空です")
    else:
        # Never fall back to echoed input on a redirected terminal.
        with warnings.catch_warnings():
            warnings.simplefilter("error", getpass.GetPassWarning)
            try:
                key = getpass.getpass("APIキー (非表示): ")
            except getpass.GetPassWarning:
                raise CzError("非表示入力に対応する端末か --key-env を使ってください") from None
    key = key.strip()
    if not key and provider != "custom":
        raise CzError("APIキーが空です")
    if key and not url.startswith("https://"):
        raise CzError("鍵を使う接続先には HTTPS が必要です")
    if len(key.encode()) > 199 or not key.isprintable():
        raise CzError("APIキーは199バイト以内の印字可能な文字にしてください")
    return provider, dict(name=name, url=url, model=model, key=key, stateless=True, images=a.images)


def zclaw_install(port, provider, cfg, timeout):
    import json

    root = "/sd/zclaw"

    def listing(path):
        status, output = port.run("ls -l " + path, timeout)
        if status:
            raise CzError("SD の設定一覧を取得できません")
        return {entry.rstrip("/") for entry in output.lower().split()}

    files = listing(root)
    if "agent.mjs" not in files:
        raise CzError("先に ZClaw を SD に導入してください")
    if port.run("mkdir -p " + root + "/servers", timeout)[0]:
        raise CzError("サーバー設定用ディレクトリを作成できません")
    servers = listing(root + "/servers")
    ident = provider
    suffix = 1
    while ident + ".json" in servers:
        suffix += 1
        ident = f"{provider}-{suffix}"
    if suffix > 1:
        cfg = dict(cfg, name=cfg["name"].encode()[:30].decode("utf8", "ignore") + f" ({suffix})")
    activate = "inference.json" not in files and "config.json" not in files
    path = f"{root}/servers/{ident}.json"
    payload = json.dumps(cfg, ensure_ascii=False, separators=(",", ":")).encode()
    try:
        port.put_bytes(payload, path, timeout)
    except (CzError, OSError):
        # A serial timeout can contain raw RX bytes. Never print them here.
        raise CzError("サーバー設定の転送に失敗しました") from None
    if activate:
        try:
            port.put_bytes(json.dumps({"server": ident}).encode(), root + "/inference.json", timeout)
        except (CzError, OSError):
            raise CzError("登録済みです。設定 → Home → 推論サーバーで選択してください") from None
    print(f"登録しました {cfg['name']} ({ident})")
    print("使用中の接続先に設定しました" if activate else "既存の接続先を維持しました。設定 → Home → 推論サーバーで切り替えてください")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="czterm.py", description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("--port", help="serial port (default: the Cardputer's, found by USB VID/PID + name)")
    ap.add_argument("--wait", type=float, default=10.0, help="seconds to wait for the port (default 10)")
    ap.add_argument("--timeout", type=float, default=60.0, help="seconds per command (default 60)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("ports", help="list Cardputer serial ports")
    sub.add_parser("wait", help="wait until the device's port appears and answers")
    r = sub.add_parser("run", help="run a shell command line, print its output, exit with its status")
    r.add_argument("line", nargs="+")
    g = sub.add_parser("get", help="copy a text file from the device (via cat)")
    g.add_argument("remote")
    g.add_argument("local")
    lg = sub.add_parser("logs", help="copy /sd/system/logs/* into a local directory")
    lg.add_argument("dir")
    pu = sub.add_parser("put", help="upload a file (binary, SHA-256 checked)")
    pu.add_argument("local")
    pu.add_argument("remote")
    z = sub.add_parser("zclaw-server", help="register a ZClaw inference server over USB")
    z.add_argument("provider", nargs="?", choices=[*ZCLAW_SERVERS, "custom"])
    z.add_argument("--url", help="custom endpoint URL")
    z.add_argument("--model", help="model ID")
    z.add_argument("--name", help="display name")
    z.add_argument("--no-images", dest="images", action="store_false", help="disable sending preview images")
    z.add_argument("--key-env", help="environment variable containing the key")
    u = sub.add_parser("update", help="install a kernel8.img / .czu with a trial boot and wait for it")
    u.add_argument("file")
    sh = sub.add_parser("shot", help="screenshot of the device's display (.png, or .bmp as stored)")
    sh.add_argument("out")
    sh.add_argument("--scale", type=int, default=2, help="PNG scale factor (default 2, like czrun)")
    sub.add_parser("shell", help="interactive terminal (Ctrl+] quits)")
    b = sub.add_parser("batch", help="run many commands over one connection, with checks")
    b.add_argument("lines", nargs="*", help="commands / @directives (or use -f)")
    b.add_argument("-f", "--file", help="script: one command or @directive per line")
    b.add_argument("--out", help="directory for @shot files and log.txt")
    b.add_argument("--update", metavar="IMG", help="install this kernel8.img first (tryboot)")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "zclaw-server":
            try:
                provider, cfg = zclaw_config(a)
            except (EOFError, KeyboardInterrupt):
                return 130
            zclaw_install(connect(a), provider, cfg, a.timeout)
            return 0
        if a.cmd == "ports":
            print("\n".join(ports()) or "no Cardputer serial port (USB 1209:0001 \"Cardputer Zero\")")
            return 0
        if a.cmd == "update":
            return cmd_update(a)
        if a.cmd == "batch":
            lines = list(a.lines)
            if a.file:
                with open(a.file, encoding="utf-8") as f:
                    lines = f.read().splitlines() + lines
            logf = None
            if a.out:
                os.makedirs(a.out, exist_ok=True)
                logf = open(os.path.join(a.out, "log.txt"), "w", encoding="utf-8")

            def log(s):
                print(s, flush=True)
                if logf:
                    logf.write(s + "\n")
            t0 = time.monotonic()
            if a.update:
                a.file = a.update
                cmd_update(a)
                log(f"@update {a.update} ({time.monotonic() - t0:.1f} s)")
            try:
                return 1 if run_batch(connect(a), lines, a.out, a.timeout, log) else 0
            finally:
                if logf:
                    logf.close()
        p = connect(a)
        if a.cmd == "wait":
            st, out = p.run("version", a.timeout)
            print(out.strip())
            return 0
        if a.cmd == "run":
            st, out = p.run(" ".join(a.line), a.timeout)
            sys.stdout.write(out)
            return st
        if a.cmd == "get":
            data = fetch_file(p, a.remote, a.timeout)
            with open(a.local, "wb") as f:
                f.write(data)
            print(f"{a.remote} -> {a.local} ({len(data)} bytes)")
            return 0
        if a.cmd == "logs":
            os.makedirs(a.dir, exist_ok=True)
            st, out = p.run("ls /sd/system/logs", a.timeout)
            names = [n for n in out.split() if n and not n.endswith("/")]
            for n in names:
                st, body = p.run(f"cat /sd/system/logs/{n}", a.timeout)
                with open(os.path.join(a.dir, n), "w") as f:
                    f.write(body)
                print(f"{n}: {len(body)} chars")
            return 0
        if a.cmd == "shot":
            t0 = time.monotonic()
            w, h = save_shot(p, a.out, a.timeout, a.scale)
            print(f"{a.out} ({w}x{h}, {time.monotonic() - t0:.1f} s)")
            return 0
        if a.cmd == "put":
            sha = p.put(a.local, a.remote, a.timeout)
            print(f"{a.local} -> {a.remote} sha256 {sha}")
            return 0
        if a.cmd == "shell":
            if WINDOWS:
                raise CzError("shell is not available on Windows (use run)")
            old = termios.tcgetattr(0)
            tty.setraw(0)
            try:
                p.write(b"\r")
                while True:
                    r, _, _ = select.select([0, p.fd], [], [])
                    if 0 in r:
                        d = os.read(0, 1024)
                        if b"\x1d" in d:
                            break
                        p.write(d)
                    if p.fd in r:
                        os.write(1, p.read_some(0))
            finally:
                termios.tcsetattr(0, termios.TCSADRAIN, old)
            return 0
    except CzError as e:
        print(f"czterm: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
