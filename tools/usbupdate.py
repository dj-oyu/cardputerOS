#!/usr/bin/env python3
"""Copy a CardputerOS update package onto the Cardputer Zero over USB (stdlib only).

On the device: USB switch to Slave, right USB-C port to this PC, USB app ->
"Connect to PC" (or `usb drive` in the terminal).  The SD card shows up as the
drive CARDPUTER.  Then:

  python3 tools/usbupdate.py build/release/cardputeros-0.2-update.czu

finds the CARDPUTER drive (macOS /Volumes, Linux /media /run/media /mnt or
/proc/mounts, Windows drive letters), checks the package, copies it (as a
hidden temporary file first, renamed when complete), reads it back, flushes and
ejects the drive.  The device then mounts its card again and offers the update.

  --volume PATH   use this mount point (no search)
  --no-eject      leave the drive mounted
  --dry-run       only show what would be done
  --list          list candidate drives
  --emu [SHM]     no real drive: copy into a running CardputerOS emulator over its
                  emulated USB port (tools/emu/usbhost.py plays the PC).  SHM = auto
                  (newest emulator, default), its RAM file, or pid:N.  Start it with
                  emu/run.sh --fw, open the USB app -> Connect to PC, then run this.

Never ejects a directory that is not a mount point (e.g. --volume pointing to a
test directory).  Exit status 0 = copied (and ejected), 1 = error.
"""
import argparse
import glob
import os
import platform
import shutil
import string
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkupdate  # noqa: E402

LABEL = "CARDPUTER"


def is_cardputer(path):
    """A CardputerOS boot volume: config.txt mentioning CardputerOS + a kernel."""
    try:
        if not os.path.isfile(os.path.join(path, "config.txt")):
            return False
        if not (os.path.isfile(os.path.join(path, "kernel8.img")) or os.path.isfile(os.path.join(path, "os.txt"))):
            return False
        with open(os.path.join(path, "config.txt"), "rb") as f:
            return b"CardputerOS" in f.read(65536)
    except OSError:
        return False


def candidates():
    sysname = platform.system()
    out = []
    if sysname == "Darwin":
        out += sorted(glob.glob("/Volumes/*"))
    elif sysname == "Windows":
        out += [f"{d}:\\" for d in string.ascii_uppercase[2:] if os.path.exists(f"{d}:\\")]
    else:
        user = os.environ.get("USER", "")
        for pat in (f"/media/{user}/*", f"/run/media/{user}/*", "/media/*", "/mnt/*"):
            out += sorted(glob.glob(pat))
        try:
            with open("/proc/mounts") as f:
                for line in f:
                    p = line.split()
                    if len(p) > 2 and p[2] in ("vfat", "msdos", "exfat", "fuseblk"):
                        out.append(p[1].replace("\\040", " "))
        except OSError:
            pass
    seen, res = set(), []
    for p in out:
        if p not in seen and os.path.isdir(p):
            seen.add(p)
            res.append(p)
    return res


def find_volumes():
    vols = [p for p in candidates() if is_cardputer(p)]
    # prefer volumes labelled CARDPUTER
    vols.sort(key=lambda p: os.path.basename(os.path.normpath(p)).upper() != LABEL)
    return vols


def flush(path):
    if hasattr(os, "sync"):
        os.sync()


def eject(vol, dry):
    sysname = platform.system()
    if sysname == "Darwin":
        cmd = ["diskutil", "eject", vol]
    elif sysname == "Windows":
        drive = os.path.splitdrive(vol)[0]
        cmd = ["powershell", "-NoProfile", "-Command",
               f"(New-Object -comObject Shell.Application).Namespace(17).ParseName('{drive}').InvokeVerb('Eject')"]
    else:
        dev = None
        try:
            with open("/proc/mounts") as f:
                for line in f:
                    p = line.split()
                    if len(p) > 1 and p[1].replace("\\040", " ") == os.path.normpath(vol):
                        dev = p[0]
        except OSError:
            pass
        if dev and shutil.which("udisksctl"):
            cmd = ["sh", "-c", f"udisksctl unmount -b '{dev}' && (udisksctl power-off -b '{dev}' || true)"]
        else:
            cmd = ["umount", vol]
    print("eject:", " ".join(cmd))
    if dry:
        return True
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        print(r.stdout.strip())
        return False
    return True


def emu_copy(args, pkg):
    """--emu: the same steps through the emulated USB port (usbhost.py is the PC)."""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "emu"))
    import tempfile
    import usbhost
    name = os.path.basename(args.package)
    if not name.lower().endswith(".czu"):
        name += ".czu"
    try:
        with usbhost.Attached(args.emu, log=lambda s: None) as at:
            pid = at.inst["pid"] if at.inst else "?"
            print(f"emulator: pid {pid}, RAM file {at.shm}")
            if args.dry_run:
                print(f"copy:    {args.package} -> /{name} (over the emulated USB port)\ndry run: nothing changed")
                return 0
            if not at.u32(usbhost.OFF_USB + usbhost.U_PULLUP):
                print("waiting for the device: on the emulator open the USB app -> Connect to PC")
            at.wait_device(args.emu_wait)
            h = at.host
            info = h.connect()
            print(f"drive:   {info['product']} (serial {info['serial']}, {info['speed']}), "
                  f"{info['blocks'] * info['block_size'] / 1048576:.0f} MiB")
            # older packages on the card would only be offered again: remove them
            old = [f"/{d}/{f}".replace("//", "/") for d in ("", "update") for f in h.pc_list("/" + d)
                   if f.lower().endswith(".czu") and not f.startswith(".") and f"/{d}/{f}".replace("//", "/") != "/" + name]
            for o in old:
                print(f"remove:  {o}")
            if old:
                h.pc_delete(old)
            print(f"copy:    {args.package} -> /{name}")
            h.pc_copy(args.package, "/" + name)
            with tempfile.TemporaryDirectory(prefix="usbupdate-") as tmp:     # read back + verify
                back = os.path.join(tmp, name)
                h.pc_read("/" + name, back)
                mkupdate.read_package(back)
            print("copied and verified")
            if args.no_eject:
                print("not ejecting (--no-eject): the drive stays connected")
                return 0
            h.eject()
            at.wait_released()
            h.disconnect()
            print("done: ejected; the emulated device mounts its card again and offers the update")
            return 0
    except (usbhost.UsbError, mkupdate.PackageError, OSError) as e:
        print(f"usbupdate: --emu: {e}", file=sys.stderr)
        return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("package", nargs="?", help="update package (.czu) from tools/mkupdate.py / make release")
    ap.add_argument("--volume", help="mount point of the CARDPUTER drive (default: search)")
    ap.add_argument("--no-eject", action="store_true", help="do not eject the drive afterwards")
    ap.add_argument("--dry-run", action="store_true", help="show what would be done, change nothing")
    ap.add_argument("--list", action="store_true", help="list CardputerOS drives and exit")
    ap.add_argument("--emu", nargs="?", const="auto", metavar="SHM",
                    help="copy into a running emulator over its emulated USB port instead of a real drive "
                         "(SHM: auto = newest emulator, a RAM file path or pid:N)")
    ap.add_argument("--emu-wait", type=float, default=60.0, help=argparse.SUPPRESS)
    args = ap.parse_args()
    if args.emu and not args.package and args.emu.lower().endswith(".czu"):
        args.package, args.emu = args.emu, "auto"           # `--emu x.czu`: x.czu is the package

    if args.list:
        vols = find_volumes()
        for v in vols:
            print(v)
        if not vols:
            print("no CardputerOS drive found (USB switch on Slave? USB app -> Connect to PC?)")
        return 0 if vols else 1
    if not args.package:
        ap.error("package required")

    try:
        p = mkupdate.read_package(args.package)
    except (OSError, mkupdate.PackageError) as e:
        print(f"usbupdate: {args.package}: {e}", file=sys.stderr)
        return 1
    print(f"package: {p['version_full']}, build {p['build']}, {p['image_size']} bytes")
    if args.emu:
        return emu_copy(args, p)

    if args.volume:
        vol = args.volume
        if not os.path.isdir(vol):
            print(f"usbupdate: {vol}: no such directory", file=sys.stderr)
            return 1
        if not is_cardputer(vol):
            print(f"usbupdate: warning: {vol} does not look like a CardputerOS card (config.txt/kernel8.img)")
    else:
        vols = find_volumes()
        if not vols:
            print("usbupdate: no CardputerOS drive found.\n  On the device: USB switch to Slave, right USB-C port "
                  "to this PC, USB app -> Connect to PC.\n  Or give the mount point with --volume.", file=sys.stderr)
            return 1
        if len(vols) > 1:
            print(f"usbupdate: several CardputerOS drives: {', '.join(vols)}; using {vols[0]} (see --volume)")
        vol = vols[0]
    print(f"drive:   {vol}")

    name = os.path.basename(args.package)
    if not name.lower().endswith(".czu"):
        name += ".czu"
    dest = os.path.join(vol, name)
    tmp = os.path.join(vol, "." + name + ".part")       # dot files are ignored by the device
    need = os.path.getsize(args.package)
    try:
        free = shutil.disk_usage(vol).free
    except OSError:
        free = None
    if free is not None and os.path.exists(dest):
        free += os.path.getsize(dest)
    if free is not None and free < need + 64 * 1024:
        print(f"usbupdate: not enough space on {vol} ({free} bytes free, {need} needed)", file=sys.stderr)
        return 1
    # older packages on the card would only be offered again: remove them
    old = [os.path.join(d, f) for d in (vol, os.path.join(vol, "update")) if os.path.isdir(d)
           for f in os.listdir(d) if f.lower().endswith(".czu") and not f.startswith(".")
           and os.path.join(d, f) != dest]
    for o in old:
        print(f"remove:  {o}")
    print(f"copy:    {args.package} -> {dest}")
    if not args.dry_run:
        try:
            for o in old:
                os.remove(o)
            with open(args.package, "rb") as src, open(tmp, "wb") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
                dst.flush()
                os.fsync(dst.fileno())
            os.replace(tmp, dest)
            flush(vol)
            mkupdate.read_package(dest)          # read back + verify
        except (OSError, mkupdate.PackageError) as e:
            print(f"usbupdate: copy failed: {e}", file=sys.stderr)
            try:
                os.remove(tmp)
            except OSError:
                pass
            return 1
        print("copied and verified")

    if args.no_eject:
        print("not ejecting (--no-eject): eject the drive before unplugging")
        return 0
    if not os.path.ismount(vol):
        print(f"{vol} is not a mount point: not ejecting")
        return 0
    if not eject(vol, args.dry_run):
        print("usbupdate: eject failed - eject the drive by hand before unplugging", file=sys.stderr)
        return 1
    print("done: the device now mounts its card again and offers the update" if not args.dry_run else
          "dry run: nothing changed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
