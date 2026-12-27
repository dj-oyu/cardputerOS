#!/usr/bin/env python3
"""Build SD-card contents / images for CardputerOS (stdlib + mtools).

  python3 tools/mkimage.py --emu      [-B build/image]   ->  build/image/sd.img
        Raw image for QEMU / the emulator (size must be a power of two: QEMU's SD
        model refuses anything else).  MBR, one FAT32 partition (type 0x0C) from
        LBA 2048 (1 MiB) to the end, volume label CARDPUTER.
  python3 tools/mkimage.py --release  [-B build/image]   ->  build/release/
        sdcard/                       the files to copy onto any FAT32 SD card
        cardputeros-<ver>-sdcard.zip  same, zipped
        cardputeros-<ver>-sd.img      ready-to-flash raw image (dd / Raspberry Pi Imager / Etcher)
        SHA256SUMS

Card layout (identical for both):
  /bootcode.bin /start_cd.elf /fixup_cd.dat /start.elf /fixup.dat
  /start_x.elf /fixup_x.dat   (full VPU firmware: H.264, start_x=1 + gpu_mem=64)
  /LICENCE.broadcom
  /config.txt          (config/config.txt, ends with "include os.txt")
  /os.txt              A/B slot selector, 64 bytes: kernel=kernel8.img (slot A)
  /kernel8.img         slot A (from the build dir); slot B /kernel8b.img is written by updates
  /README.txt          (config/sd-README.txt)
  /firmware/brcm/      WiFi + Bluetooth blobs         /firmware/licenses/
  /system/settings.ini (config/settings.ini + --set overrides)
  /system/version.txt  /system/ssh/authorized_keys (only with --authorized-keys)
  /apps/               user apps: <build-dir>/apps/*.app (tools/buildapp.py)
  /music/              CC0 test tracks (tools/gen_music.py)

Blobs come from tools/fetch_firmware.py (downloaded into tools/cache/, never committed).
For --emu a missing firmware download is only a warning (QEMU does not need it).

Other options:
  --size 256M          image size (K/M/G suffix)
  --set key=value      override a settings.ini default (repeatable)
  --authorized-keys F  install F as /system/ssh/authorized_keys
  --no-music / --no-firmware / --extra SRC=DEST (copy a host file or dir to the card)
  -o FILE              output image path (--emu)
  --keep               --emu: if the image exists only replace /kernel8.img (slot A) and reset
                       /os.txt to slot A, and update the apps in /apps (keeps files and settings stored on the emulated card);
                       create it otherwise
--release also writes cardputeros-<ver>-update.czu (tools/mkupdate.py) for USB updates.

Host-side helpers for tests (import mkimage): sd_read(img, path), sd_list(img, path),
sd_write(img, path, data), os_txt(slot).
"""
import argparse
import datetime
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import fetch_firmware  # noqa: E402
import gen_music       # noqa: E402
import mkupdate        # noqa: E402

PART_START_LBA = 2048          # 1 MiB alignment (what SD cards / Raspberry Pi Imager use)
SECTOR = 512
VOLUME_LABEL = "CARDPUTER"
MT_ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1", MTOOLS_NO_VFAT="0", MTOOLS_LOWER_CASE="0")


# ------------------------------------------------------------------------ helpers
def die(msg):
    print(f"mkimage: ERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def parse_size(s):
    m = re.fullmatch(r"(\d+)([KMG]?)i?B?", s.strip(), re.I)
    if not m:
        raise argparse.ArgumentTypeError(f"bad size {s!r}")
    mul = {"": 1, "K": 1 << 10, "M": 1 << 20, "G": 1 << 30}[m.group(2).upper()]
    return int(m.group(1)) * mul


def run(cmd, **kw):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=MT_ENV, **kw)
    if r.returncode != 0:
        die(f"{' '.join(cmd)} failed:\n{r.stdout}")
    return r.stdout


def need_mtools():
    for t in ("mformat", "mcopy", "mmd", "mdir", "mtype"):
        if not shutil.which(t):
            die(f"'{t}' not found: install mtools (macOS: brew install mtools, Debian: apt install mtools)")


def version():
    """'0.1' from kernel/core/main.c (cz_version_string)."""
    try:
        with open(os.path.join(ROOT, "kernel", "core", "main.c")) as f:
            m = re.search(r'"CardputerOS\s+([0-9][^\s"(]*)', f.read())
            if m:
                return m.group(1)
    except OSError:
        pass
    return "0.0"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 16), b""):
            h.update(b)
    return h.hexdigest()


SLOT_FILES = {"A": "kernel8.img", "B": "kernel8b.img"}
OS_TXT_SIZE = 64


def os_txt(slot="A"):
    """/os.txt selecting a kernel slot: exactly 64 bytes, byte-identical to what the
    updater writes (services/update upd_ostxt_format), so it can be rewritten in place."""
    s = f"kernel={SLOT_FILES[slot]}\n# CardputerOS boot slot {slot}"
    return (s + " " * (OS_TXT_SIZE - 1 - len(s)) + "\n").encode()


def kernel_build_id(kernel):
    try:
        with open(kernel, "rb") as f:
            return mkupdate.image_info(f.read())["build"]
    except (OSError, mkupdate.PackageError):
        return None


# ------------------------------------------------------------------------ staging
def read_settings_defaults():
    with open(os.path.join(ROOT, "config", "settings.ini")) as f:
        return f.read()


def apply_settings_overrides(text, overrides):
    lines = text.splitlines()
    for ov in overrides:
        if "=" not in ov:
            die(f"--set expects key=value, got {ov!r}")
        k, v = ov.split("=", 1)
        k = k.strip()
        for i, ln in enumerate(lines):
            if ln.split("=", 1)[0].strip() == k and not ln.lstrip().startswith("#"):
                lines[i] = f"{k}={v}"
                break
        else:
            lines.append(f"{k}={v}")
    return "\n".join(lines) + "\n"


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def built_apps(build_dir):
    d = os.path.join(build_dir, "apps")
    return [os.path.join(d, f) for f in sorted(os.listdir(d)) if f.endswith(".app")] if os.path.isdir(d) else []


def oxide_tool(kernel, build_dir):
    """The kernel pins the exact compiler including its built-in JS modules."""
    with open(kernel, "rb") as f:
        data = f.read()
    try:
        _, expected = mkupdate.compiler_id(data)
    except mkupdate.PackageError as e:
        die(str(e))
    if not expected:
        return None
    tool = os.path.join(build_dir, "gen", "lib_tamago", "probe.bin")
    if not os.path.isfile(tool) or bytes.fromhex(sha256(tool)) != expected:
        die(f"missing or mismatched Oxide compiler: {tool}")
    return tool


def stage(root, kernel, args, firmware_required):
    """Assemble the card contents in directory `root`. Returns a list of warnings."""
    warnings = []
    if os.path.isdir(root):
        shutil.rmtree(root)
    os.makedirs(root)
    ver = version()

    # firmware blobs
    fwdir = None
    if not args.no_firmware:
        try:
            fwdir = fetch_firmware.ensure(quiet=not args.verbose)
        except RuntimeError as e:
            if firmware_required:
                die(f"{e}\n(run python3 tools/fetch_firmware.py to see details)")
            warnings.append(f"firmware not available ({e}); image has no boot/WiFi/BT blobs")
    if fwdir:
        for name in ("bootcode.bin", "start_cd.elf", "fixup_cd.dat", "start.elf", "fixup.dat",
                     "start_x.elf", "fixup_x.dat", "LICENCE.broadcom"):
            copy(os.path.join(fwdir, "boot", name), os.path.join(root, name))
        for sub in ("brcm", "licenses"):
            for name in sorted(os.listdir(os.path.join(fwdir, sub))):
                copy(os.path.join(fwdir, sub, name), os.path.join(root, "firmware", sub, name))

    copy(os.path.join(ROOT, "config", "config.txt"), os.path.join(root, "config.txt"))
    copy(kernel, os.path.join(root, "kernel8.img"))           # slot A
    with open(os.path.join(root, "os.txt"), "wb") as f:       # boot slot A
        f.write(os_txt("A"))
    with open(os.path.join(ROOT, "config", "sd-README.txt")) as f:
        readme = f.read().replace("@VERSION@", ver)
    with open(os.path.join(root, "README.txt"), "w", newline="\r\n") as f:
        f.write(readme)

    os.makedirs(os.path.join(root, "system", "ssh"), exist_ok=True)
    with open(os.path.join(root, "system", "settings.ini"), "w") as f:
        f.write(apply_settings_overrides(read_settings_defaults(), args.set))
    now = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")
    with open(os.path.join(root, "system", "version.txt"), "w") as f:
        f.write(f"CardputerOS {ver}\nbuilt: {now}\nkernel8.img sha256: {sha256(kernel)}\n"
                f"kernel8.img build id: {kernel_build_id(kernel) or 'none'}\n")
    if args.authorized_keys:
        copy(args.authorized_keys, os.path.join(root, "system", "ssh", "authorized_keys"))

    for app in built_apps(args.build_dir):
        copy(app, os.path.join(root, "apps", os.path.basename(app)))

    if not args.no_music:
        tracks = gen_music.generate(quiet=not args.verbose)
        mdir = os.path.join(root, "music")
        for t in tracks:
            copy(t, os.path.join(mdir, os.path.basename(t)))
        lic = os.path.join(gen_music.DEFAULT_OUT, "LICENSE.txt")
        if os.path.exists(lic):
            copy(lic, os.path.join(mdir, "LICENSE.txt"))
        if len(tracks) < 4:
            warnings.append("some music tracks were skipped (no FLAC/MP3 encoder)")

    slot_tool = args.oxide_tool and args.paired
    for ex in args.extra:
        if "=" not in ex:
            die(f"--extra expects SRC=DEST, got {ex!r}")
        src, dst = ex.split("=", 1)
        if slot_tool and dst.lstrip("/") == "probe.bin":
            dst = "oxide/probe-a.bin"
        dst = os.path.join(root, dst.lstrip("/"))
        if os.path.isdir(src):
            shutil.copytree(src, dst, dirs_exist_ok=True)
        else:
            copy(src, dst)
    if args.oxide_tool:
        dest = "oxide/probe-a.bin" if slot_tool else ("probe.bin" if args.emu else "oxide/probe.bin")
        target = os.path.join(root, dest)
        if os.path.exists(target):
            if sha256(target) != sha256(args.oxide_tool):
                die(f"conflicting compiler at {dest}")
        else:
            copy(args.oxide_tool, target)
        if not args.emu:
            gen = os.path.dirname(args.oxide_tool)
            notices = os.path.join(root, "oxide", "licenses")
            shutil.copytree(os.path.join(gen, "licenses"), notices, dirs_exist_ok=True)
            copy(os.path.join(gen, "esbuild.LICENSE.md"), os.path.join(notices, "esbuild.LICENSE.md"))
    return warnings


# ------------------------------------------------------------------------ image
def write_mbr(img, total_sectors, disk_id):
    """MBR with one FAT32 LBA (0x0C) partition from PART_START_LBA to the end."""
    nsec = total_sectors - PART_START_LBA
    mbr = bytearray(SECTOR)
    struct.pack_into("<I", mbr, 440, disk_id)
    # status, CHS first (dummy, LBA is used), type, CHS last (max), LBA start, sectors
    entry = struct.pack("<B3sB3sII", 0x00, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff", PART_START_LBA, nsec)
    mbr[446:462] = entry
    mbr[510:512] = b"\x55\xaa"
    with open(img, "r+b") as f:
        f.write(mbr)


def make_image(img, size, root, label=VOLUME_LABEL):
    if size < 64 << 20:
        die("image size must be >= 64 MiB (FAT32 needs >= 65525 clusters)")
    os.makedirs(os.path.dirname(os.path.abspath(img)), exist_ok=True)
    if os.path.exists(img):
        os.remove(img)
    with open(img, "wb") as f:
        f.truncate(size)           # sparse
    total = size // SECTOR
    disk_id = int(hashlib.sha256(img.encode()).hexdigest()[:8], 16)
    write_mbr(img, total, disk_id)
    spec = f"{img}@@{PART_START_LBA * SECTOR}"
    run(["mformat", "-i", spec, "-F", "-T", str(total - PART_START_LBA), "-h", "64", "-s", "32",
         "-H", str(PART_START_LBA), "-v", label, "-N", f"{disk_id:08x}", "::"])
    entries = sorted(os.listdir(root))
    if entries:
        run(["mcopy", "-i", spec, "-s", "-Q", "-m", "-o"] + [os.path.join(root, e) for e in entries] + ["::/"])
    return img


def _spec(img):
    return f"{img}@@{PART_START_LBA * SECTOR}"


def sd_read(img, path):
    """Read a file from the FAT partition of a CardputerOS image (bytes, or None if missing)."""
    r = subprocess.run(["mtype", "-i", _spec(img), "::" + path], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, env=MT_ENV)
    return r.stdout if r.returncode == 0 else None


def sd_list(img, path="/"):
    """Names in a directory of the image (list of str, None if missing)."""
    r = subprocess.run(["mdir", "-i", _spec(img), "-b", "::" + path], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, env=MT_ENV, text=True)
    if r.returncode != 0:
        return None
    return [os.path.basename(ln.rstrip("/")) for ln in r.stdout.splitlines() if ln.strip()]


def sd_write(img, path, data):
    tmp = img + ".tmpfile"
    with open(tmp, "wb") as f:
        f.write(data)
    try:
        run(["mcopy", "-i", _spec(img), "-o", "-Q", tmp, "::" + path])
    finally:
        os.remove(tmp)


def fsck(img):
    """Best-effort consistency check with mtools (mdir of the root must work)."""
    run(["mdir", "-i", _spec(img), "::/"])


# ------------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--emu", action="store_true", help="QEMU/emulator image <build>/sd.img")
    mode.add_argument("--release", action="store_true", help="release folder + zip + .img in build/release")
    ap.add_argument("-B", "--build-dir", default="build/image", help="build dir holding kernel8.img")
    ap.add_argument("-k", "--kernel", help="kernel image (default <build-dir>/kernel8.img)")
    ap.add_argument("-o", "--output", help="output image (--emu) or directory (--release)")
    ap.add_argument("--size", type=parse_size, default=parse_size("256M"))
    ap.add_argument("--set", action="append", default=[], metavar="KEY=VALUE")
    ap.add_argument("--authorized-keys", metavar="FILE")
    ap.add_argument("--extra", action="append", default=[], metavar="SRC=DEST")
    ap.add_argument("--no-music", action="store_true")
    ap.add_argument("--no-firmware", action="store_true")
    ap.add_argument("--no-img", action="store_true", help="--release: skip the raw .img")
    ap.add_argument("--keep", action="store_true", help="--emu: update kernel8.img in an existing image")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()

    os.chdir(ROOT)
    need_mtools()
    kernel = args.kernel or os.path.join(args.build_dir, "kernel8.img")
    if not os.path.exists(kernel):
        die(f"{kernel} not found - build first: python3 tools/build.py -B {args.build_dir}")
    args.oxide_tool = oxide_tool(kernel, args.build_dir)
    with open(kernel, "rb") as f:
        args.paired = mkupdate.compiler_id(f.read())[0] == 2
    ver = version()

    if args.emu:
        if args.size & (args.size - 1):
            die("--emu image size must be a power of two (QEMU SD card model requirement)")
        out = args.output or os.path.join(args.build_dir, "sd.img")
        if args.keep and os.path.exists(out):
            if args.oxide_tool:
                if args.paired and sd_list(out, "/oxide") is None:
                    run(["mmd", "-i", _spec(out), "::/oxide"])
                dest = "::/oxide/probe-a.bin" if args.paired else "::/probe.bin"
                run(["mcopy", "-i", _spec(out), "-o", "-Q", "-m", args.oxide_tool, dest])
            run(["mcopy", "-i", _spec(out), "-o", "-Q", "-m", kernel, "::/kernel8.img"])
            for app in built_apps(args.build_dir):
                if sd_list(out, "/apps") is None:
                    run(["mmd", "-i", _spec(out), "::/apps"])
                run(["mcopy", "-i", _spec(out), "-o", "-Q", "-m", app, "::/apps/" + os.path.basename(app)])
            sd_write(out, "/os.txt", os_txt("A"))      # boot the new kernel (slot A)
            print(f"OK {out} (kept; kernel8.img = slot A updated, os.txt -> slot A)")
            return 0
        root = os.path.join(os.path.dirname(out) or ".", "sdroot")
        warns = stage(root, kernel, args, firmware_required=False)
        make_image(out, args.size, root)
        fsck(out)
        for w in warns:
            print(f"mkimage: warning: {w}")
        print(f"OK {out} ({args.size >> 20} MiB, FAT32 @ LBA {PART_START_LBA})")
        return 0

    # --release
    outdir = args.output or os.path.join("build", "release")
    os.makedirs(outdir, exist_ok=True)
    stamp = datetime.date.today().strftime("%Y%m%d")
    base = f"cardputeros-{ver}-{stamp}"
    for old in os.listdir(outdir):
        if old.startswith("cardputeros-"):
            os.remove(os.path.join(outdir, old))
    root = os.path.join(outdir, "sdcard")
    warns = stage(root, kernel, args, firmware_required=not args.no_firmware)
    zpath = os.path.join(outdir, base + "-sdcard.zip")
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for dp, dns, fns in os.walk(root):
            dns.sort()
            for fn in sorted(fns):
                full = os.path.join(dp, fn)
                z.write(full, os.path.relpath(full, root))
    produced = [zpath]
    try:
        upath = os.path.join(outdir, f"cardputeros-{ver}-update.czu")
        mkupdate.make_package(kernel, upath, probe=args.oxide_tool if args.paired else None)
        produced.append(upath)
    except mkupdate.PackageError as e:
        warns.append(f"no update package: {e}")
    if not args.no_img:
        ipath = os.path.join(outdir, base + "-sd.img")
        make_image(ipath, args.size, root)
        fsck(ipath)
        produced.append(ipath)
    with open(os.path.join(outdir, "SHA256SUMS"), "w") as f:
        for p in produced:
            f.write(f"{sha256(p)}  {os.path.basename(p)}\n")
    for w in warns:
        print(f"mkimage: warning: {w}")
    print(f"OK release in {outdir}/:")
    print(f"  sdcard/   (copy these files onto a FAT32-formatted SD card)")
    for p in produced:
        print(f"  {os.path.basename(p)}  ({os.path.getsize(p) >> 10} KiB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
