#!/usr/bin/env python3
"""Host tests for the update tools (run by tests/host/update/run.sh).

  test_tools.py <test_update binary> <scratch dir>

mkupdate.py <-> upd_core.c interop (good / truncated / bad hash / wrong board /
bad header), mkimage.os_txt() == the kernel's os.txt bytes, usbupdate.py on a
fake volume (never ejects: the volume is a plain directory), and the czfw.py
config.txt interpreter (filters, include, tryboot).
"""
import hashlib
import os
import random
import shutil
import struct
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import mkupdate  # noqa: E402
import czfw      # noqa: E402

CBIN, OUT = sys.argv[1], sys.argv[2]
fails = []


def check(cond, what):
    if not cond:
        fails.append(what)
        print("FAIL", what)


def fake_kernel(path, build="00112233445566ff", size=300 * 1024):
    rnd = random.Random(7)
    data = bytearray(rnd.getrandbits(8) for _ in range(size))
    for i, b in enumerate(data):
        if b == ord("C"):
            data[i] = ord("c")
    v = b"CardputerOS 0.3 (Dec 19 2026 10:00:00)\0"
    data[1000:1000 + len(v)] = v
    m = b"CZBUILDID=" + build.encode() + b"\0"
    data[5000:5000 + len(m)] = m
    with open(path, "wb") as f:
        f.write(data)
    return bytes(data)


def c_ok(path):
    r = subprocess.run([CBIN, path], stdout=subprocess.PIPE, text=True)
    return r.returncode == 0, r.stdout.strip()


def tool(*args):
    return subprocess.run([sys.executable, "-I"] + list(args), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True)


def test_mkupdate():
    k = os.path.join(OUT, "fake-kernel.img")
    fake_kernel(k)
    pkg = os.path.join(OUT, "fake.czu")
    r = tool(os.path.join(ROOT, "tools", "mkupdate.py"), "-k", k, "-o", pkg)
    check(r.returncode == 0, f"mkupdate: {r.stdout}")
    ok, msg = c_ok(pkg)
    check(ok and msg == "build 00112233445566ff version 0.3", f"C parser accepts mkupdate output: {msg}")
    check(tool(os.path.join(ROOT, "tools", "mkupdate.py"), "--info", pkg).returncode == 0, "mkupdate --info good")
    data = open(pkg, "rb").read()

    def variant(name, blob, c_reason):
        p = os.path.join(OUT, name)
        with open(p, "wb") as f:
            f.write(blob)
        ok, msg = c_ok(p)
        check(not ok and c_reason in msg, f"C rejects {name}: {msg!r} (want {c_reason!r})")
        r = tool(os.path.join(ROOT, "tools", "mkupdate.py"), "--info", p)
        check(r.returncode != 0, f"mkupdate --info rejects {name}")

    variant("truncated.czu", data[:-1000], "incomplete")
    variant("long.czu", data + b"x", "incomplete")
    flipped = bytearray(data)
    flipped[256 + 20000] ^= 0x40
    variant("badhash.czu", bytes(flipped), "checksum mismatch")
    h = bytearray(data[:256])
    h[64:96] = b"cardputer-adv".ljust(32, b"\0")
    h[224:256] = hashlib.sha256(bytes(h[:224])).digest()
    variant("board.czu", bytes(h) + data[256:], "board")
    h = bytearray(data[:256])
    h[100] ^= 1
    variant("hdrsum.czu", bytes(h) + data[256:], "corrupt")
    variant("magic.czu", b"NOTCZUPD" + data[8:], "not")
    variant("short.czu", data[:100], "short")

    paired = os.path.join(OUT, "paired.img")
    compiler = os.path.join(OUT, "probe.bin")
    output = os.path.join(OUT, "pair.czu")
    tool_bytes = bytes(range(256)) * 257
    image = bytearray(fake_kernel(paired))
    # The marker straddles both the scanner window and the read boundary.
    marker = b"CZTOOL2\0" + hashlib.sha256(tool_bytes).digest()
    image[65534:65534 + len(marker)] = marker
    with open(paired, "wb") as f:
        f.write(image)
    with open(compiler, "wb") as f:
        f.write(tool_bytes)
    mkupdate.make_package(paired, output, probe=compiler)
    check(mkupdate.read_package(output)["probe_size"] == len(tool_bytes), "compiler size")
    check(c_ok(output)[0], "C accepts a paired image")
    pair = open(output, "rb").read()
    variant("bad-tool.czu", pair[:-1] + b"x", "checksum")
    variant("short-tool.czu", pair[:-1], "incomplete")
    variant("missing-tool.czu", mkupdate.make_header(image, mkupdate.image_info(image)) + image, "marker")
    try:
        mkupdate.make_package(paired, output, probe=paired)
    except mkupdate.PackageError:
        pass
    else:
        check(False, "packaging a mismatched tool succeeded")

    # mkupdate refuses kernels without (stamped) build ids
    k0 = os.path.join(OUT, "unstamped.img")
    fake_kernel(k0, build="0" * 16)
    r = tool(os.path.join(ROOT, "tools", "mkupdate.py"), "-k", k0, "-o", os.path.join(OUT, "x.czu"))
    check(r.returncode != 0 and "build id" in r.stdout, f"mkupdate rejects an unstamped kernel: {r.stdout}")
    return pkg


def test_ostxt():
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import mkimage
    for slot in "AB":
        c = subprocess.run([CBIN, "--ostxt", slot], stdout=subprocess.PIPE).stdout
        check(c == mkimage.os_txt(slot), f"os.txt slot {slot}: kernel {c!r} != mkimage {mkimage.os_txt(slot)!r}")
        check(len(c) == 64, "os.txt is 64 bytes")


def test_usbupdate(pkg):
    vol = os.path.join(OUT, "vol")
    shutil.rmtree(vol, ignore_errors=True)
    os.makedirs(os.path.join(vol, "update"))
    with open(os.path.join(vol, "config.txt"), "w") as f:
        f.write("# CardputerOS - Raspberry Pi firmware configuration\n")
    open(os.path.join(vol, "kernel8.img"), "wb").close()
    old = os.path.join(vol, "update", "old.czu")
    open(old, "wb").write(b"old")
    u = os.path.join(ROOT, "tools", "usbupdate.py")
    r = tool(u, pkg, "--volume", vol, "--dry-run")
    check(r.returncode == 0 and not os.path.exists(os.path.join(vol, "fake.czu")), f"usbupdate --dry-run: {r.stdout}")
    check(os.path.exists(old), "dry run keeps old packages")
    r = tool(u, pkg, "--volume", vol)              # plain dir, not a mount point: never ejected
    dst = os.path.join(vol, "fake.czu")
    check(r.returncode == 0 and "not a mount point" in r.stdout, f"usbupdate copy: {r.stdout}")
    check(os.path.exists(dst) and open(dst, "rb").read() == open(pkg, "rb").read(), "usbupdate copied the package")
    check(not os.path.exists(old), "usbupdate removed the older package")
    check(not [f for f in os.listdir(vol) if f.endswith(".part")], "no temp file left")
    bad = os.path.join(OUT, "truncated.czu")
    r = tool(u, bad, "--volume", vol, "--no-eject")
    check(r.returncode == 1 and not os.path.exists(os.path.join(vol, "truncated.czu")), "usbupdate rejects bad pkg")
    nov = os.path.join(OUT, "novol")
    os.makedirs(nov, exist_ok=True)
    r = tool(u, pkg, "--volume", os.path.join(OUT, "does-not-exist"), "--no-eject")
    check(r.returncode == 1, "usbupdate: missing volume")


def test_czfw():
    files = {
        "config.txt": "# c\n[all]\narm_64bit=1\n[pi4]\nkernel=pi4.img\n[all]\ninclude os.txt\n",
        "os.txt": czfw_os("B"),
        "tryboot.txt": "[all]\narm_64bit=1\n[all]\nkernel=kernel8.img\n",
    }

    def kern(name, tryboot, fs=files):
        return czfw.parse_config(lambda n: fs[n].encode() if n in fs else None, name, tryboot)["kernel"]
    check(kern("config.txt", False) == "kernel8b.img", "czfw: include os.txt selects slot B")
    check(kern("tryboot.txt", True) == "kernel8.img", "czfw: tryboot.txt")
    fs = dict(files, **{"config.txt": "kernel=a.img\n[cm0]\nkernel=b.img\n[pi3]\nkernel=c.img\n[all]\n"})
    check(kern("config.txt", False, fs) == "b.img", "czfw: [cm0] matches, [pi3] does not")
    fs = dict(files, **{"config.txt": "kernel=a.img\n[tryboot]\nkernel=t.img\n[all]\n"})
    check(kern("config.txt", False, fs) == "a.img", "czfw: [tryboot] skipped on a normal boot")
    check(kern("config.txt", True, fs) == "t.img", "czfw: [tryboot] applies on a tryboot boot")
    fs = dict(files, **{"config.txt": "[none]\nkernel=x.img\n[all]\ninclude missing.txt\n"})
    check(kern("config.txt", False, fs) is None, "czfw: [none] + missing include -> default kernel")
    fs = dict(files, **{"config.txt": "[pi4]\ninclude os.txt\n[all]\n"})
    check(kern("config.txt", False, fs) is None, "czfw: include inside a non-matching section is skipped")
    st = czfw.parse_config(lambda n: None, "tryboot.txt", True)
    check(st["files"] == [], "czfw: missing tryboot.txt reported")
    # the shipped config.txt + os.txt from mkimage
    import mkimage
    real = {"config.txt": open(os.path.join(ROOT, "config", "config.txt")).read(),
            "os.txt": mkimage.os_txt("A").decode()}
    check(kern("config.txt", False, real) == "kernel8.img", "czfw: shipped config.txt + os.txt A")
    real["os.txt"] = mkimage.os_txt("B").decode()
    check(kern("config.txt", False, real) == "kernel8b.img", "czfw: shipped config.txt + os.txt B")
    real.pop("os.txt")
    check(kern("config.txt", False, real) is None, "czfw: shipped config.txt without os.txt -> default")


def czfw_os(slot):
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import mkimage
    return mkimage.os_txt(slot).decode()


def test_mbr_offset():
    p = os.path.join(OUT, "mbr.img")
    mbr = bytearray(512)
    mbr[446 + 4] = 0x0C
    struct.pack_into("<I", mbr, 446 + 8, 2048)
    mbr[510:512] = b"\x55\xaa"
    with open(p, "wb") as f:
        f.write(mbr)
    check(czfw.partition_offset(p) == 2048 * 512, "czfw: MBR partition offset")


def test_commit_status():
    import czterm
    from unittest.mock import Mock, patch
    want = "00112233445566ff"
    port = Mock()
    def status(state, build=want):
        return 0, f"running: CardputerOS 0.1, build {build}, slot B\nstate:   {state}\n"
    port.run.side_effect = [status("trial"), status("committed")]
    with patch.object(czterm.time, "sleep"):
        check("committed" in czterm.wait_update_commit(port, want), "wait for pair commit")
    for result in (status("failed"), status("committed", "1234567890abcdef")):
        port.run.side_effect = [result]
        try:
            czterm.wait_update_commit(port, want)
            check(False, "reject failed or wrong build")
        except czterm.CzError:
            pass


test_commit_status()


def fake_elf_app(path, app_id, title, abi=1):
    """A minimal ELF64 app: one PT_LOAD with the cz_app_info descriptor, and a
    .dynsym / .dynstr pair naming it (what mkupdate.elf_app_info reads)."""
    vaddr, data_off = 0x10000, 0x200
    desc = struct.pack("<II24s32s", 0x31505041, abi, app_id.encode(), title.encode()) + bytes(48)
    dynstr = b"\0cz_app_info\0"
    sym = bytes(24) + struct.pack("<IBBHQQ", 1, 0x11, 0, 1, vaddr + 0x20, 64)
    shstr = b"\0.dynsym\0.dynstr\0.shstrtab\0"
    body = bytearray(data_off)
    body += bytes(0x20) + desc
    dynsym_off = len(body); body += sym
    dynstr_off = len(body); body += dynstr
    shstr_off = len(body); body += shstr
    while len(body) % 8:
        body.append(0)
    shoff = len(body)
    sh = [bytes(64),
          struct.pack("<IIQQQQIIQQ", 1, 11, 2, 0, dynsym_off, len(sym), 2, 1, 8, 24),
          struct.pack("<IIQQQQIIQQ", 9, 3, 2, 0, dynstr_off, len(dynstr), 0, 0, 1, 0),
          struct.pack("<IIQQQQIIQQ", 17, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)]
    body += b"".join(sh)
    eh = bytearray(64)
    eh[:16] = b"\x7fELF\x02\x01\x01" + bytes(9)
    struct.pack_into("<HHIQQQIHHHHHH", eh, 16, 3, 183, 1, 0, 64, shoff, 0, 64, 56, 1, 64, len(sh), 3)
    ph = struct.pack("<IIQQQQQQ", 1, 5, data_off, vaddr, vaddr, 0x20 + len(desc), 0x20 + len(desc), 0x1000)
    body[:64] = eh
    body[64:64 + len(ph)] = ph
    with open(path, "wb") as f:
        f.write(body)


def test_index(pkg):
    a1, a2 = os.path.join(OUT, "hello.elf"), os.path.join(OUT, "notes-app.elf")
    fake_elf_app(a1, "hello", "Hello")
    fake_elf_app(a2, "notes-app", "", abi=2)
    check(mkupdate.elf_app_info(a1) == {"id": "hello", "title": "Hello", "abi": 1}, "elf_app_info")
    idx = os.path.join(OUT, "cardputeros-index.txt")
    r = tool(os.path.join(ROOT, "tools", "mkupdate.py"), "--index", idx, "--czu", pkg, "--app", a1, a2)
    check(r.returncode == 0, "mkupdate --index: " + r.stdout)
    out = subprocess.run([CBIN, "--index", idx], stdout=subprocess.PIPE, text=True)
    check(out.returncode == 0, "C parses the index: " + out.stdout)
    lines = out.stdout.splitlines()
    p = mkupdate.read_package(pkg)
    check(lines[0] == f"os 1 {p['version']} {p['build']} {os.path.basename(pkg)} {os.path.getsize(pkg)}",
          "index: OS entry " + lines[0])
    sha1 = hashlib.sha256(open(a1, "rb").read()).hexdigest()
    check(lines[1] == f"app hello|Hello|1|hello.elf|{os.path.getsize(a1)}|{sha1}", "index: app 1 " + lines[1])
    check(lines[2].startswith("app notes-app|notes-app|2|notes-app.elf|"), "index: app 2 " + lines[2])
    # apps only, no OS
    r = tool(os.path.join(ROOT, "tools", "mkupdate.py"), "--index", idx, "--app", a1)
    out = subprocess.run([CBIN, "--index", idx], stdout=subprocess.PIPE, text=True)
    check(r.returncode == 0 and out.stdout.startswith("os 0 "), "index without OS: " + out.stdout)
    # not an app
    bad = os.path.join(OUT, "bad.elf")
    with open(bad, "wb") as f:
        f.write(b"\x7fELF\x02\x01" + bytes(200))
    r = tool(os.path.join(ROOT, "tools", "mkupdate.py"), "--index", idx, "--app", bad)
    check(r.returncode != 0, "index refuses a file that is not an app")


pkg = test_mkupdate()
test_ostxt()
test_usbupdate(pkg)
test_czfw()
test_mbr_offset()
test_index(pkg)
if fails:
    print(f"FAIL: {len(fails)} tool checks failed")
    sys.exit(1)
print("OK: tool checks passed")
