#!/usr/bin/env python3
"""Specs of the Web app: pages that check themselves, run in a desktop browser and in QEMU.

  python3 tests/host/web/spec.py [AREA[/PAGE]] ...     in Edge or Chrome, headless: is what the specs expect right?
  python3 tests/host/web/spec.py --serve [PORT]        only the server
  python3 tests/integration/run_all.py -k web.spec     in QEMU (tests/integration/test_web_spec.py)

A spec is tests/host/web/specs/<area>/<page>.html with ../kit.js; <area>/server.py answers what no file gives.  A file
that starts with "_" is a part of others.  <meta name=kit content="..."> in a page: "only-app: why" keeps it from the
desktop browser, "only-browser: why" from QEMU, "known: why" for what is not there yet (has to fail in QEMU).
The browser gets an empty profile of its own, which is deleted afterwards."""
import argparse
import base64
import glob
import http.server
import importlib.util
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
SPECS = os.path.join(HERE, "specs")
TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml", ".png": "image/png",
         ".jpg": "image/jpeg", ".ttf": "font/ttf", ".woff": "font/woff", ".woff2": "font/woff2", ".json": "application/json", ".txt": "text/plain"}


def pages(wanted=()):
    """[(area/page, flags)], flags: {"known": why, ...}"""
    out = []
    for f in sorted(glob.glob(os.path.join(SPECS, "*", "*.html"))):
        name = os.path.relpath(f, SPECS).replace(os.sep, "/")[:-5]
        if os.path.basename(f).startswith("_") or (wanted and not any(name == w or name.split("/")[0] == w for w in wanted)):
            continue
        with open(f, encoding="utf-8") as h:
            m = re.search(r'<meta name="?kit"? content="([\w-]+): ([^"]*)"', h.read())
        out.append((name, {m.group(1): m.group(2)} if m else {}))
    return out


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def reply(self, body, status=200, ctype="text/html", headers=()):
        """headers: a dict, or pairs where one name comes twice."""
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers.items() if isinstance(headers, dict) else headers):
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def handle_any(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        path, _, query = self.path.partition("?")
        self.server.seen.append((self.command, self.path))
        area, _, rest = path.lstrip("/").partition("/")
        hook = self.server.hook(area)
        if hook and hook.answer(self, "/" + rest, query, body):
            return
        f = os.path.normpath(os.path.join(SPECS, path.lstrip("/")))
        if self.command in ("GET", "HEAD") and f.startswith(SPECS + os.sep) and os.path.isfile(f):
            with open(f, "rb") as h:
                return self.reply(h.read(), ctype=TYPES.get(os.path.splitext(f)[1], "application/octet-stream"))
        self.reply(b"<title>404</title>not here", 404)

    do_GET = do_HEAD = do_POST = do_PUT = do_DELETE = do_PATCH = do_OPTIONS = handle_any


class Server(http.server.ThreadingHTTPServer):
    """.seen: (method, path) of all requests.  .other: the port of a second one, another origin."""
    daemon_threads = True

    def __init__(self, host="127.0.0.1", port=0, other=None):
        super().__init__((host, port), Handler)
        self.seen, self.hooks, self.state = [], {}, {}
        self.loading = threading.Lock()
        self.port = self.server_address[1]
        if other is None:
            self.second = Server(host, 0, self.port)
            other = self.second.port
        self.other = other
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def hook(self, area):
        with self.loading:               # a page asks for several files at once
            return self._hook(area)

    def _hook(self, area):
        if area not in self.hooks:
            f = os.path.join(SPECS, area, "server.py")
            self.hooks[area] = None
            if re.fullmatch(r"\w+", area) and os.path.isfile(f):
                spec = importlib.util.spec_from_file_location(f"spec_{area}", f)
                self.hooks[area] = m = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(m)
        return self.hooks[area]

    def close(self):
        if hasattr(self, "second"):
            self.second.close()
        self.shutdown()
        self.server_close()


class Tally:
    """Takes the KIT lines of one spec."""
    def __init__(self):
        self.good = self.bad = 0
        self.lines, self.done, self.acts = [], False, []

    def line(self, s):
        w = s.split(" ", 1)
        if w[0] == "page":
            g, b = w[1].split()[:2]
            self.good, self.bad = self.good + int(g), self.bad + int(b)
        elif w[0] == "BAD":
            self.lines.append(w[1])
        elif w[0] == "done":
            self.done = True
        elif w[0] == "act":
            return w[1].split(" ", 1)[1]


# ---- a desktop browser, over the DevTools protocol ----
class Tab:
    def __init__(self, url):
        host, path = re.match(r"ws://([^/]+)(/.*)", url).groups()
        name, port = host.split(":")
        self.s = socket.create_connection((name, int(port)), 10)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(f"GET {path} HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                       f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
        self.f = self.s.makefile("rb")
        while self.f.readline() not in (b"\r\n", b""):
            pass
        self.n = 0

    def send(self, method, **params):
        self.n += 1
        b = json.dumps({"id": self.n, "method": method, "params": params}).encode()
        size = bytes([0x80 | len(b)]) if len(b) < 126 else b"\xfe" + len(b).to_bytes(2, "big") if len(b) < 65536 else b"\xff" + len(b).to_bytes(8, "big")
        self.s.sendall(b"\x81" + size + b"\0\0\0\0" + b)            # a mask of zeros
        return self.n

    def recv(self, timeout):
        """The next message, or None."""
        data = b""
        while True:
            self.s.settimeout(timeout)
            try:
                a = self.f.read(2)
            except (TimeoutError, OSError):
                self.f = self.s.makefile("rb")                       # a file that timed out reads no more
                return None
            if len(a) < 2:
                raise EOFError("the browser closed the connection")
            n = a[1] & 127
            self.s.settimeout(10)
            if n > 125:
                n = int.from_bytes(self.f.read(2 if n == 126 else 8), "big")
            data += self.f.read(n)
            if a[0] & 0x80:
                return json.loads(data) if a[0] & 15 in (0, 1) else {}


KEYS = {"Enter": 13, "Tab": 9, "Escape": 27, "Backspace": 8, "Delete": 46, "ArrowLeft": 37, "ArrowUp": 38, "ArrowRight": 39,
        "ArrowDown": 40, "Home": 36, "End": 35, "Space": 32, "PageUp": 33, "PageDown": 34}


def press(tab, name, shift=False):
    if len(name) == 1:
        code = ord(name.upper()) if name.isalnum() else 0
        p = {"key": name, "windowsVirtualKeyCode": code, "code": f"Key{name.upper()}" if name.isalpha() else ""}
        text = name
    else:
        p = {"key": " " if name == "Space" else name, "code": name, "windowsVirtualKeyCode": KEYS[name]}
        text = {"Enter": "\r", "Space": " "}.get(name)
    p["modifiers"] = 8 if shift else 0
    tab.send("Input.dispatchKeyEvent", type="keyDown" if text else "rawKeyDown", **p, **({"text": text} if text else {}))
    tab.send("Input.dispatchKeyEvent", type="keyUp", **p)


def user(tab, what):
    verb, _, rest = what.partition(" ")
    if verb == "click":
        x, y = map(int, rest.split())
        for t in ("mouseMoved", "mousePressed", "mouseReleased"):
            tab.send("Input.dispatchMouseEvent", type=t, x=x, y=y, **({} if t == "mouseMoved" else {"button": "left", "clickCount": 1}))
    elif verb == "type":
        for c in rest:
            press(tab, c, c.isupper())
    elif verb == "key":
        press(tab, rest.split("+")[-1], rest.startswith("Shift+"))
    else:
        raise ValueError(f"act {what}")


def find_browser():
    names = [os.environ.get("WEB_BROWSER", ""), r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
             r"C:\Program Files\Google\Chrome\Application\chrome.exe", "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
             shutil.which("chromium") or "", shutil.which("google-chrome") or ""]
    return next((n for n in names if n and os.path.exists(n)), None)


def in_browser(exe, names, show=print):
    """{name: Tally}"""
    profile = tempfile.mkdtemp(prefix="czspec-")
    srv, out = Server(), {}
    # 320x146: what the Web app shows of a page
    p = subprocess.Popen([exe, "--headless=new", f"--user-data-dir={profile}", "--remote-debugging-port=0", "--no-first-run", "--disable-extensions",
                          "--disable-background-networking", "--disable-sync", "--hide-scrollbars", "about:blank"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        port_file = os.path.join(profile, "DevToolsActivePort")
        for _ in range(200):
            if os.path.exists(port_file) and os.path.getsize(port_file):
                break
            time.sleep(0.1)
        with open(port_file) as f:
            port = int(f.readline())
        for name in names:
            r = urllib.request.Request(f"http://127.0.0.1:{port}/json/new?about:blank", method="PUT")
            info = json.load(urllib.request.urlopen(r, timeout=10))
            tab, t = Tab(info["webSocketDebuggerUrl"]), Tally()
            tab.send("Runtime.enable")
            tab.send("Emulation.setDeviceMetricsOverride", width=320, height=146, deviceScaleFactor=1, mobile=False)
            tab.send("Page.navigate", url=f"http://127.0.0.1:{srv.port}/{name}.html")
            end = time.time() + 40
            while not t.done and time.time() < end:
                m = tab.recv(1)
                if m and m.get("method") == "Runtime.consoleAPICalled":
                    s = str(m["params"]["args"][0].get("value", "")) if m["params"]["args"] else ""
                    what = t.line(s[4:]) if s.startswith("KIT ") else None
                    if what:
                        user(tab, what)
            out[name] = t
            show(f"{'PASS' if t.done and not t.bad and t.good else 'FAIL'}   {name:28} {t.good} good, {t.bad} bad{'' if t.done else ', did not end'}")
            for x in t.lines:
                show(f"       {x}")
            urllib.request.urlopen(f"http://127.0.0.1:{port}/json/close/{info['id']}", timeout=10).read()
        try:
            v = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json/version", timeout=10))
            Tab(v["webSocketDebuggerUrl"]).send("Browser.close")
            p.wait(10)
        except (OSError, subprocess.TimeoutExpired):
            pass
    finally:
        if p.poll() is None:
            p.kill()
            p.wait(10)
        srv.close()
        shutil.rmtree(profile, ignore_errors=True)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("specs", nargs="*")
    ap.add_argument("--serve", action="store_true", help="only the server, on the given port")
    a = ap.parse_args()
    if a.serve:
        srv = Server(port=int(a.specs[0]) if a.specs else 0)
        print(f"http://127.0.0.1:{srv.port}/", flush=True)
        threading.Event().wait()
    exe = find_browser()
    if not exe:
        sys.exit("no Edge or Chrome found; set WEB_BROWSER")
    names = [n for n, flags in pages(a.specs) if "only-app" not in flags]
    if not names:
        sys.exit("no such spec")
    out = in_browser(exe, names)
    failed = [n for n, t in out.items() if not t.done or t.bad or not t.good]
    print(f"{len(out) - len(failed)} of {len(out)} specs are right in {os.path.basename(exe)}")
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
