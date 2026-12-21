#!/usr/bin/env python3
"""CardputerOS SDK helper (stdlib only): new app projects, and apps onto the device.

  python3 tools/czapp.py new snake [DIR]     a project from the template (DIR: ./snake),
                                             --title "Snake" --glyph S
  python3 tools/czapp.py install app.elf     copy it to /sd/apps on the device
  python3 tools/czapp.py run app.elf         install it and start it (a running copy is quit first)

`make install` and `make run` in a project call the last two.  The device is reached

  * over its USB console (the default): USB switch on Slave, the right USB-C port to this
    computer, `usb console on` on the device once (tools/czterm.py finds the port), or
  * over SSH: --ssh cardputer@<address> (WiFi on and `ssh on` on the device; the password
    is asked for, or put your key in /sd/system/ssh/authorized_keys).  --ssh-opts passes more
    options to ssh, e.g. --ssh-opts "-p 2222 -i ~/.ssh/id_ed25519".
"""
import argparse
import hashlib
import os
import re
import shlex
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.dirname(HERE)
APP_DIR = "/sd/apps"
ID_RE = re.compile(r"^[a-z0-9._-]{1,23}$")


def die(msg):
    sys.exit(f"czapp: {msg}")


# ------------------------------------------------------------------------ new
def cmd_new(a):
    if not ID_RE.match(a.id):
        die(f"{a.id!r}: an app id is 1 to 23 characters of a-z 0-9 . _ -")
    if not os.path.exists(os.path.join(SDK, "mk", "config.mk")):
        die(f"{SDK} is the SDK's source, not an SDK: make one with `make sdk` in the CardputerOS tree")
    title = a.title or " ".join(w.capitalize() for w in re.split(r"[._-]+", a.id) if w) or a.id
    if len(title.encode()) > 31:
        die("the title is at most 31 bytes")
    glyph = (a.glyph or title.lstrip()[:1] or a.id[0]).upper()
    if len(glyph) != 1 or not (" " < glyph < "\x7f") or glyph in "'\\":
        die("the glyph is one printable ASCII character")
    dest = os.path.abspath(a.dir or a.id)
    if os.path.exists(dest) and os.listdir(dest):
        die(f"{dest} exists and is not empty")
    tdir = os.path.join(SDK, "template")
    names = sorted(n for n in os.listdir(tdir) if os.path.isfile(os.path.join(tdir, n))
                   and not n.endswith((".elf", ".o", ".d")) and n != "compile_flags.txt")  # not a build's
    title_c = title.replace("\\", "\\\\").replace('"', '\\"')
    os.makedirs(dest, exist_ok=True)
    for name in names:
        with open(os.path.join(tdir, name)) as f:
            text = f.read()
        if name == "app.c":
            text = (text.replace('"My App"', f'"{title_c}"').replace("My App", title)
                    .replace("'M'", f"'{glyph}'").replace("myapp", a.id))
            name = a.id + ".c"
        elif name == "Makefile":
            text = (text.replace("My App", title).replace("myapp", a.id)
                    .replace("CZ_SDK ?= ..", f"CZ_SDK ?= {SDK}"))
        with open(os.path.join(dest, name), "w") as f:
            f.write(text)
    rel = os.path.relpath(dest)
    print(f"OK {rel}/: {a.id}.c, Makefile (SDK {SDK})\n\n"
          f"  cd {shlex.quote(rel)}\n"
          f"  make            # -> {a.id}.elf\n"
          f"  make run        # copy it to the device and start it (DEVICE=user@host: over SSH)")
    return 0


# ------------------------------------------------------------------- device
def _czterm():
    for d in (HERE, os.path.join(os.path.dirname(SDK), "tools")):   # the SDK, or the CardputerOS tree
        if os.path.exists(os.path.join(d, "czterm.py")):
            sys.path.insert(0, d)
            import czterm
            return czterm
    die("czterm.py not found next to czapp.py")


def _check_listed(out, remote):
    """Print the `elf` list's line of the app from REMOTE; fail when the device refused the file."""
    for line in out.splitlines():
        if remote.lower() in line.lower():
            print(line.strip())
            if "(not an app)" in line:                  # "-  (not an app)  PATH: why"
                die(f"the device refused {remote}")
            return
    print(out.strip())
    die(f"{remote} is not listed by `elf`")


def install_usb(a, local, remote, start):
    czterm = _czterm()
    try:
        p = czterm.Port(a.port, a.wait, log=lambda s: print(s, file=sys.stderr))
        p.run(f"mkdir -p {APP_DIR}", 15)
        p.put(local, remote)
        st, out = p.run("elf scan", 30)
        _check_listed(out, remote)
        if start:
            st, out = p.run(f"elf run {remote}", 30)
            sys.stdout.write(out)
            if st:
                return st
            print(f"started {remote}")
    except czterm.CzError as e:
        die(str(e))
    return 0


def install_ssh(a, local, remote, start):
    if not shutil.which("ssh"):
        die("ssh not found")
    data = open(local, "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    line = f"mkdir -p {APP_DIR} ; recv {remote} {len(data)} {sha} && elf scan"
    if start:
        line += f" && elf run {remote} && echo started {remote}"
    opts = [os.path.expanduser(o) for o in shlex.split(a.ssh_opts or "")]
    p = subprocess.Popen(["ssh", "-o", "ConnectTimeout=10"] + opts + [a.ssh, line],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    buf = b""
    while b"recv: ready for" not in buf and b"FAILED" not in buf:
        c = p.stdout.read1(4096)
        if not c:
            break
        buf += c
    if b"recv: ready for" not in buf:
        p.stdin.close()
        p.wait()
        sys.stdout.write(buf.decode("utf-8", "replace"))
        die(f"the device did not take the file (ssh exit status {p.returncode})")
    p.stdin.write(data)
    p.stdin.flush()
    rest, _ = p.communicate(timeout=120)
    out = (buf + rest).decode("utf-8", "replace").replace("\r", "")
    m = re.search(r"recv: (OK ([0-9a-f]{64})|FAILED.*)", out)
    if not m or m.group(2) != sha:
        sys.stdout.write(out)
        die("upload failed" + (f": {m.group(1)}" if m else ""))
    _check_listed(out, remote)
    for ln in out.splitlines():
        if ln.startswith(("elf: ", "app: ", "started ")):
            print(ln)
    return 0 if (not start or f"started {remote}" in out) else 1


def cmd_install(a, start=False):
    local = a.file
    if not os.path.isfile(local):
        die(f"{local}: no such file")
    with open(local, "rb") as f:
        if f.read(4) != b"\x7fELF":
            die(f"{local} is not an ELF file")
    name = os.path.basename(local)
    if not name.endswith(".elf") or name.endswith(".debug.elf"):
        die(f"{name}: install the stripped NAME.elf, not the .debug.elf")
    remote = f"{APP_DIR}/{name}"
    return install_ssh(a, local, remote, start) if a.ssh else install_usb(a, local, remote, start)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="czapp.py", description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    n = sub.add_parser("new", help="make an app project from the template")
    n.add_argument("id", help="the app's id (a-z 0-9 . _ -), also the name of its file")
    n.add_argument("dir", nargs="?", help="the project's directory (default: ./ID)")
    n.add_argument("--title", help="the launcher's label (default: from the id)")
    n.add_argument("--glyph", help="the tile's letter (default: the title's first)")
    for name, what in (("install", "copy an app to /sd/apps on the device"),
                       ("run", "install an app and start it")):
        p = sub.add_parser(name, help=what)
        p.add_argument("file", help="the app (NAME.elf)")
        p.add_argument("--ssh", metavar="USER@HOST", help="over SSH instead of the USB console")
        p.add_argument("--ssh-opts", metavar="OPTS", help="more ssh options (one string)")
        p.add_argument("--port", help="the USB console's serial port (default: found by its USB ID)")
        p.add_argument("--wait", type=float, default=10.0, help="seconds to wait for the USB console")
    a = ap.parse_args(argv)
    if a.cmd == "new":
        return cmd_new(a)
    return cmd_install(a, start=a.cmd == "run")


if __name__ == "__main__":
    sys.exit(main())
