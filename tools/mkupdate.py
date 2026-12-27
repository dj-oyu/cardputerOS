#!/usr/bin/env python3
"""Create / inspect CardputerOS update packages (.czu) - stdlib only.

  python3 tools/mkupdate.py -k build/x/kernel8.img -o cardputeros-0.2-update.czu
  python3 tools/mkupdate.py --info file.czu          # print the header, verify everything
  python3 tools/mkupdate.py --index dist/cardputeros-index.txt --czu dist/x.czu --app build/x/elfapps/*.elf

A package is a 256-byte header followed by kernel8.img and, in v2, probe.bin.
The device installs it into its inactive A/B slot and boots it once with the
firmware's tryboot flag (docs/modules/update.md).  Header (little endian):

  off  size  field
    0     8  magic "CZUPDATE"
    8     4  format version (1 or 2)
   12     4  header size (256; the image starts here)
   16     4  flags (0)
   20     4  image type (1 = kernel8.img, raw aarch64 image)
   24     8  image size
   32    32  SHA-256 of the image
   64    32  board id "cardputer-zero" (NUL padded)
   96    32  OS version "0.2"
  128    24  build id (16 hex digits, = the CZBUILDID= marker inside the image)
  152    56  full version string "CardputerOS 0.2 (Dec 19 2026 12:00:00)"
  208     8  creation time (unix seconds)
  216     8  probe size (0 in v1)
  224    32  SHA-256 of bytes 0..223 (header checksum)

There is no signature: whoever can copy a file onto the card over USB mass
storage already has raw write access to the whole card (and could replace
kernel8.img directly), so a signature would not protect anything there.

Online updates (`update online`, `pkg`) read a release index next to the
packages (--index): the size and SHA-256 of the .czu and of each ELF app.  The
device fetches the index over HTTPS with the certificate checked, so the
index is as trustworthy as the server, and every download must match it.
Format (key = value lines, '#' comments; the device ignores unknown keys):

  format = 1
  os.version / os.build / os.file / os.size / os.sha256 / os.time
  app.<id>.title / .abi / .file / .size / .sha256     (one group per ELF app)

Importable: make_package(kernel, out), read_package(path) -> dict, image_info(bytes),
elf_app_info(path) -> dict, make_index(out, czu, apps).
"""
import argparse
import hashlib
import os
import re
import struct
import sys
import time

MAGIC = b"CZUPDATE"
FORMAT = 1
PAIRED_FORMAT = 2
PROBE_MAX = 64 * 1024 * 1024
HDR_SIZE = 256
SUM_OFF = 224
BOARD = "cardputer-zero"
IMAGE_KERNEL = 1
IMAGE_MIN, IMAGE_MAX = 64 * 1024, 32 * 1024 * 1024
MARKER_RX = re.compile(rb"CZBUILDID=([0-9a-f]{16})\x00")
VERSION_RX = re.compile(rb"CardputerOS ([0-9][^ \x00(]*) \(([^)\x00]*)\)\x00")


class PackageError(Exception):
    pass


def image_info(data):
    """Build id and version of a kernel image: dict(build, version, version_full)."""
    ids = MARKER_RX.findall(data)
    if len(ids) != 1:
        raise PackageError(f"image has {len(ids)} CZBUILDID markers (need exactly 1: build with tools/build.py "
                           "including services/update)")
    bid = ids[0].decode()
    if bid == "0" * 16:
        raise PackageError("image has no build id (marker not stamped: link it with tools/build.py)")
    m = VERSION_RX.search(data)
    if not m:
        raise PackageError("no 'CardputerOS <version> (...)' string in the image: not a CardputerOS kernel")
    full = m.group(0)[:-1].decode()
    if len(full) > 55:
        raise PackageError("version string too long")
    if not (IMAGE_MIN <= len(data) <= IMAGE_MAX):
        raise PackageError(f"image size {len(data)} out of range")
    if data[56:60] == b"ARM\x64":                 # aarch64 Linux Image header (optional)
        isz = struct.unpack_from("<Q", data, 16)[0]
        if isz and isz < len(data):
            raise PackageError("aarch64 Image header: image_size smaller than the file")
    return dict(build=bid, version=m.group(1).decode(), version_full=full)


def _field(s, n):
    b = s.encode()
    if len(b) >= n:
        raise PackageError(f"field too long: {s!r}")
    return b + b"\0" * (n - len(b))


def compiler_id(image):
    """(generation, SHA-256) from the one compiler marker, or (0, None)."""
    marks = list(re.finditer(rb"CZTOOL([12])\x00", image))
    if not marks:
        return 0, None
    at = marks[0].end()
    if len(marks) != 1 or at + 32 > len(image):
        raise PackageError("ambiguous or incomplete Oxide compiler marker")
    return int(marks[0][1]), image[at:at + 32]


def make_header(image, info, created=None, probe_size=0):
    h = bytearray(HDR_SIZE)
    h[0:8] = MAGIC
    struct.pack_into("<IIIIQ", h, 8, PAIRED_FORMAT if probe_size else FORMAT, HDR_SIZE, 0, IMAGE_KERNEL, len(image))
    h[32:64] = hashlib.sha256(image).digest()
    h[64:96] = _field(BOARD, 32)
    h[96:128] = _field(info["version"], 32)
    h[128:152] = _field(info["build"], 24)
    h[152:208] = _field(info["version_full"], 56)
    struct.pack_into("<q", h, 208, int(time.time() if created is None else created))
    struct.pack_into("<Q", h, 216, probe_size)
    h[SUM_OFF:] = hashlib.sha256(bytes(h[:SUM_OFF])).digest()
    return bytes(h)


def make_package(kernel, out, created=None, *, probe=None):
    with open(kernel, "rb") as f:
        image = f.read()
    info = image_info(image)
    generation, expected = compiler_id(image)
    tool = b""
    if generation == 2:
        path = probe or os.path.join(os.path.dirname(kernel), "gen", "lib_tamago", "probe.bin")
        with open(path, "rb") as f:
            tool = f.read(PROBE_MAX + 1)
        if not 0 < len(tool) <= PROBE_MAX or hashlib.sha256(tool).digest() != expected:
            raise PackageError(f"mismatched Oxide compiler: {path}")
    elif probe:
        raise PackageError("kernel does not support per-slot compilers")
    data = make_header(image, info, created, len(tool)) + image + tool
    tmp = out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, out)
    return dict(info, path=out, size=len(data), image_size=len(image), probe_size=len(tool))


def _cstr(b):
    if b"\0" not in b:
        raise PackageError("unterminated string field")
    return b.split(b"\0", 1)[0].decode("utf-8", "replace")


def read_package(path, verify=True):
    """Parse (and verify) a package.  Returns a dict; raises PackageError."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < HDR_SIZE:
        raise PackageError("file too short")
    if data[:8] != MAGIC:
        raise PackageError("not a CardputerOS update package")
    fmt, hsize, flags, itype, isize = struct.unpack_from("<IIIIQ", data, 8)
    if fmt not in (FORMAT, PAIRED_FORMAT) or hsize < HDR_SIZE or hsize > 4096 or hsize % 16:
        raise PackageError(f"unsupported format {fmt} / header size {hsize}")
    if hashlib.sha256(data[:SUM_OFF]).digest() != data[SUM_OFF:HDR_SIZE]:
        raise PackageError("header checksum mismatch")
    p = dict(format=fmt, header_size=hsize, flags=flags, image_type=itype, image_size=isize,
             sha256=data[32:64].hex(), board=_cstr(data[64:96]), version=_cstr(data[96:128]),
             build=_cstr(data[128:152]), version_full=_cstr(data[152:208]),
             created=struct.unpack_from("<q", data, 208)[0])
    if p["board"] != BOARD:
        raise PackageError(f"package is for board {p['board']!r}, not {BOARD!r}")
    if itype != IMAGE_KERNEL:
        raise PackageError(f"unknown image type {itype}")
    if not (IMAGE_MIN <= isize <= IMAGE_MAX):
        raise PackageError(f"bad image size {isize}")
    if not re.fullmatch(r"[0-9a-f]{16}", p["build"]) or p["build"] == "0" * 16:
        raise PackageError(f"bad build id {p['build']!r}")
    size = p["probe_size"] = struct.unpack_from("<Q", data, 216)[0]
    if (fmt == PAIRED_FORMAT) != bool(size) or size > PROBE_MAX:
        raise PackageError("bad compiler size")
    if len(data) != hsize + isize + size:
        raise PackageError(f"package size {len(data)} != header {hsize} + image {isize} + compiler {size} (incomplete copy?)")
    if verify:
        image = data[hsize:hsize + isize]
        if hashlib.sha256(image).hexdigest() != p["sha256"]:
            raise PackageError("image SHA-256 mismatch")
        gen, expected = compiler_id(image)
        if (gen == 2) != bool(size):
            raise PackageError("kernel and compiler format mismatch")
        if size and hashlib.sha256(data[hsize + isize:]).digest() != expected:
            raise PackageError("compiler SHA-256 mismatch")
        info = image_info(image)
        if info["build"] != p["build"]:
            raise PackageError(f"image build id {info['build']} != header {p['build']}")
    return p


def elf_app_info(path):
    """id, title and abi of an ELF app (the cz_app_info descriptor, cz/elfapp.h)."""
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"\x7fELF" or d[4] != 2 or d[5] != 1:
        raise PackageError(f"{path}: not a little-endian ELF64 file")
    shoff, = struct.unpack_from("<Q", d, 0x28)
    phoff, = struct.unpack_from("<Q", d, 0x20)
    phentsize, phnum, shentsize, shnum = struct.unpack_from("<HHHH", d, 0x36)
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize) for i in range(shnum)]
    addr = None
    for sh in secs:
        if sh[1] not in (2, 11):                 # SHT_SYMTAB, SHT_DYNSYM
            continue
        strtab = secs[sh[6]]
        for off in range(sh[4], sh[4] + sh[5], 24):
            name, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", d, off)
            n0 = strtab[4] + name
            if d[n0:d.index(b"\0", n0)] == b"cz_app_info" and shndx:
                addr = value
                break
        if addr is not None:
            break
    if addr is None:
        raise PackageError(f"{path}: no cz_app_info (declare the app with CZ_ELF_APP)")
    for i in range(phnum):
        typ, flags, off, vaddr, paddr, filesz, memsz, align = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
        if typ == 1 and vaddr <= addr and addr + 64 <= vaddr + filesz:
            o = off + addr - vaddr
            magic, abi = struct.unpack_from("<II", d, o)
            if magic != 0x31505041:              # "APP1"
                break
            return {"id": _cstr(d[o + 8:o + 32]), "title": _cstr(d[o + 32:o + 64]), "abi": abi}
    raise PackageError(f"{path}: cz_app_info is not a CZ_ELF_APP descriptor")


def _sha_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def make_index(out, czu=None, apps=()):
    """Write the release index for `update online` / `pkg` (see the docstring).
    The files are named by their base names: they go next to the index."""
    lines = ["# CardputerOS release index (tools/mkupdate.py --index)", "format = 1"]
    if czu:
        p = read_package(czu)
        lines += [f"os.version = {p['version']}", f"os.build = {p['build']}",
                  f"os.file = {os.path.basename(czu)}", f"os.size = {os.path.getsize(czu)}",
                  f"os.sha256 = {_sha_file(czu)}", f"os.time = {p['created']}"]
    seen = set()
    for a in apps:
        i = elf_app_info(a)
        if not re.match(r"^[a-z0-9_-]{1,23}$", i["id"]):
            raise PackageError(f"{a}: app id {i['id']!r} is not usable in the index")
        if i["id"] in seen:
            raise PackageError(f"{a}: app id {i['id']} twice")
        seen.add(i["id"])
        name = os.path.basename(a)
        if "/" in name or name.startswith(".") or not name.endswith(".elf"):
            raise PackageError(f"{a}: bad file name")
        k = f"app.{i['id']}"
        lines += [f"{k}.title = {(i['title'] or i['id']).strip()}", f"{k}.abi = {i['abi']}",
                  f"{k}.file = {name}", f"{k}.size = {os.path.getsize(a)}", f"{k}.sha256 = {_sha_file(a)}"]
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")
    return lines


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-k", "--kernel", help="kernel image (kernel8.img from tools/build.py)")
    ap.add_argument("-o", "--output", help="package to write (default cardputeros-<ver>-update.czu next to the kernel)")
    ap.add_argument("--probe", help="matching probe.bin for a relocated kernel")
    ap.add_argument("--info", metavar="CZU", help="show and verify a package")
    ap.add_argument("--index", metavar="OUT", help="write a release index (with --czu and/or --app)")
    ap.add_argument("--czu", help="the OS package the index offers")
    ap.add_argument("--app", nargs="*", default=[], help="ELF apps the index offers")
    args = ap.parse_args()
    try:
        if args.index:
            lines = make_index(args.index, args.czu, args.app)
            print(f"OK {args.index}: " + ("OS " + args.czu if args.czu else "no OS") + f", {len(args.app)} app(s)")
            return 0
        if args.info:
            p = read_package(args.info)
            print(f"{args.info}: OK")
            for k in ("version_full", "version", "build", "board", "image_size", "probe_size", "sha256", "created"):
                v = p[k]
                if k == "created":
                    v = f"{v} ({time.strftime('%Y-%m-%d %H:%M:%S UTC', time.gmtime(v))})"
                print(f"  {k:13s} {v}")
            return 0
        if not args.kernel:
            ap.error("-k KERNEL (or --info FILE) is required")
        with open(args.kernel, "rb") as f:
            info = image_info(f.read())
        out = args.output or os.path.join(os.path.dirname(args.kernel) or ".",
                                          f"cardputeros-{info['version']}-update.czu")
        r = make_package(args.kernel, out, probe=args.probe)
        read_package(out)                       # self check
        print(f"OK {out} ({r['size']} bytes): {r['version_full']}, build {r['build']}")
        return 0
    except (OSError, PackageError) as e:
        print(f"mkupdate: ERROR: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
