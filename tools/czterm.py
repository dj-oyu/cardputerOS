#!/usr/bin/env python3
"""Talk to a Cardputer Zero over its USB serial console (stdlib only).

Device: `usb console on` once (or usb.console=1 in system/settings.ini),
USB switch on Slave, right USB-C port to the computer.  It shows up as a CDC
ACM port (macOS /dev/cu.usbmodem*, Linux /dev/ttyACM*) and is found by its USB
ID 1209:0001 "Cardputer Zero", never another board's port.  Emulator: run
`python3 tools/emu/usbhost.py serial --link /tmp/cz.pty` and use --port /tmp/cz.pty.

  python3 tools/czterm.py run 'wifi test'           # output + the command's exit status
  python3 tools/czterm.py get /sd/system/logs/boot.log boot.log
  python3 tools/czterm.py logs build/hwlogs/live     # every file of /sd/system/logs
  python3 tools/czterm.py put local.bin /sd/x.bin    # binary upload (recv), SHA-256 checked
  python3 tools/czterm.py shot screen.png            # the device's screen (`screenshot`), 2x PNG
  python3 tools/czterm.py update build/default/kernel8.img
        # .czu -> card -> `update apply` -> trial boot -> waits for the new
        # build to answer and to commit (falls back to the old one by itself)
  python3 tools/czterm.py wait | shell | ports
"""
import argparse
import glob
import hashlib
import os
import re
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time
import tty
import zlib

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


def ports():
    """Cardputer serial ports only (USB 1209:0001 "Cardputer Zero"): never some
    other board's /dev/cu.usbmodem*."""
    return _macos_ports() if sys.platform == "darwin" else _linux_ports()


class Port:
    def __init__(self, path=None, wait=0.0, log=None):
        self.log = log or (lambda s: None)
        self.path = path
        self.fd = None
        self.buf = b""
        self.open(wait)

    def open(self, wait=0.0):
        t0 = time.monotonic()
        while True:
            path = self.path or (ports() or [None])[0]
            if path and os.path.exists(path):
                try:
                    self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
                    break
                except OSError as e:
                    if time.monotonic() - t0 > wait:
                        raise CzError(f"{path}: {e}")
            elif time.monotonic() - t0 > wait:
                raise CzError("no Cardputer serial port (USB switch on Slave, right USB-C to this computer, "
                              "`usb console on` on the device)" if not self.path else f"{self.path}: not found")
            time.sleep(0.25)
        self.cur = path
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
        self.buf = b""

    def close(self):
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None

    def write(self, data):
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

    def read_until(self, pattern, timeout):
        """Read until regex `pattern` matches the buffer; returns (match, text up to its end)."""
        t0 = time.monotonic()
        while True:
            m = pattern.search(self.buf)
            if m:
                text, self.buf = self.buf[:m.end()], self.buf[m.end():]
                return m, text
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
        self.buf = b""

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
        data = open(local, "rb").read()
        sha = hashlib.sha256(data).hexdigest()
        self.drain(0.15, 1.0)
        self.write(b"\x15")
        self.write(f"recv {remote} {len(data)} {sha}\r".encode())
        m, _ = self.read_until(re.compile(rb"recv: (ready for \d+ bytes|FAILED[^\r\n]*)"), 15.0)
        if b"FAILED" in m.group(0):
            raise CzError(m.group(0).decode())
        t0 = time.monotonic()
        for i in range(0, len(data), 16384):
            self.write(data[i:i + 16384])
        m, _ = self.read_until(re.compile(rb"recv: (OK [0-9a-f]{64}|FAILED[^\r\n]*)"), timeout)
        if b"FAILED" in m.group(0):
            raise CzError(m.group(0).decode())
        dt = time.monotonic() - t0
        self.log(f"put {local} -> {remote}: {len(data)} bytes in {dt:.1f} s ({len(data) / max(dt, 1e-3) / 1024:.0f} KiB/s)")
        return sha


SHOT_TMP = "/sd/czterm-shot.bmp"
HEX_RE = re.compile(r"^([0-9a-f]{8})  ((?:[0-9a-f]{2}  ?)+)")


def fetch_screenshot(p, timeout):
    """The device's screen: `screenshot` writes a 16-bit BMP to the card, read
    back with `hexdump -C` (the console is text) and removed.  Returns (w, h,
    RGB565 little-endian pixels, rows top-down)."""
    st, out = p.run(f"screenshot {SHOT_TMP}", timeout)
    if st:
        raise CzError("screenshot failed: " + out.strip())
    st, out = p.run(f"hexdump -C {SHOT_TMP}", max(timeout, 120))
    p.run(f"rm {SHOT_TMP}", timeout)
    data = bytearray()
    for line in out.splitlines():
        m = HEX_RE.match(line)
        if m and int(m.group(1), 16) == len(data):
            data += bytes.fromhex(m.group(2).replace(" ", ""))[:16]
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


def cmd_update(a):
    img = a.file
    tmpdir = tempfile.mkdtemp(prefix="czterm")
    if img.endswith(".czu"):
        czu = img
    else:
        czu = os.path.join(tmpdir, "remote.czu")
        subprocess.run([sys.executable, os.path.join(ROOT, "tools/mkupdate.py"), "-k", img, "-o", czu],
                       check=True, stdout=subprocess.DEVNULL)
    blob = open(czu, "rb").read()
    m = re.search(rb"CZBUILDID=([0-9a-f]{16})", blob)
    want = m.group(1).decode() if m else None
    p = connect(a)
    st, out = p.run("version")
    print(out.strip())
    p.put(czu, "/sd/remote-update.czu")
    p.write(b"update apply /sd/remote-update.czu\r")
    try:
        _, text = p.read_until(re.compile(rb"Rebooting into the new version|update: [^\r\n]+\r\n"), 120.0)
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
    print("waiting for the commit (~10 s healthy)...")
    for _ in range(30):
        st, us = p.run("update status", 10.0)
        if "state:   committed" in us or "state: committed" in us:
            break
        time.sleep(1)
    print(us.strip())
    p.run("rm /sd/remote-update.czu")
    return 0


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
    u = sub.add_parser("update", help="install a kernel8.img / .czu with a trial boot and wait for it")
    u.add_argument("file")
    sh = sub.add_parser("shot", help="screenshot of the device's display (.png, or .bmp as stored)")
    sh.add_argument("out")
    sh.add_argument("--scale", type=int, default=2, help="PNG scale factor (default 2, like czrun)")
    sub.add_parser("shell", help="interactive terminal (Ctrl+] quits)")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "ports":
            print("\n".join(ports()) or "no Cardputer serial port (USB 1209:0001 \"Cardputer Zero\")")
            return 0
        if a.cmd == "update":
            return cmd_update(a)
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
            st, out = p.run(f"cat {a.remote}", a.timeout)
            if st:
                sys.stderr.write(out)
                return st
            with open(a.local, "w") as f:
                f.write(out)
            print(f"{a.remote} -> {a.local} ({len(out)} chars)")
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
            w, h, pix, bmp = fetch_screenshot(p, a.timeout)
            if a.out.lower().endswith(".bmp"):
                with open(a.out, "wb") as f:
                    f.write(bmp)
            else:
                write_png(a.out, pix, w, h, max(1, a.scale))
            print(f"{a.out} ({w}x{h})")
            return 0
        if a.cmd == "put":
            sha = p.put(a.local, a.remote, a.timeout)
            print(f"{a.local} -> {a.remote} sha256 {sha}")
            return 0
        if a.cmd == "shell":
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
