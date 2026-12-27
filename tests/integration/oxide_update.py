"""QEMU A/B test. Pass two distinct Oxide build dirs (B with CZ_TEST_PANIC_ON_BOOT)
and a scratch directory. See docs/modules/update.md.
"""
import signal
import subprocess
import sys
from pathlib import Path
from types import SimpleNamespace

from test_update import FwGuest, check, mkimage, mkupdate, state


def compiler(g, label):
    g.cmd("node -e 'console.log(123*321)'", timeout=35, expect="39483")
    print(label, "compiled JS")


def run(a, b, art):
    art.mkdir(parents=True, exist_ok=True)
    ctx = SimpleNamespace(kernel=str(a / "kernel8.img"), art=str(art))
    probes = [(d / "gen/lib_tamago/probe.bin").read_bytes() for d in (a, b)]
    check(probes[0] != probes[1], "choose different compiler builds")
    pkg = art / "pair.czu"
    bid = mkupdate.make_package(str(b / "kernel8.img"), str(pkg))["build"]
    bad = bytearray(pkg.read_bytes())
    bad[-1] ^= 1
    img = str(art / "pair.img")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "-B", str(a), "-o", img,
                    "--size", "256M", "--no-music", "--no-firmware", "--set", "update.commit_s=20"], check=True)
    mkimage.sd_write(img, "/bad.czu", bytes(bad))
    mkimage.sd_write(img, "/pair.czu", pkg.read_bytes())
    with FwGuest(ctx, "pair", img) as g:
        g.boot(25)
        compiler(g, "A")
        g.cmd("update apply /sd/bad.czu", timeout=50, expect="mismatched Oxide compiler")
        print("rejected corrupt package")
        m = g.mark()
        g.serial("update apply /sd/pair.czu\n")
        g.need(r"boot 2: tryboot\.txt -> kernel8b\.img", 60, m, "tryboot")
        g.need(f"update: trial boot of build {bid}", 25, m, "B trial")
        g.need("boot complete in", 25, m, "B ready")
        compiler(g, "B trial")
        check("committed build" not in g.log[m:], "compiler ran before commit")
        g.need(f"update: committed build {bid}", 45, m, "B commit")
        m = g.mark()
        g.serial("reboot\n")
        g.need(r"boot 3: config\.txt \+ os\.txt -> kernel8b\.img", 30, m, "committed B")
        g.need("boot complete in", 25, m, "B ready after reboot")
        compiler(g, "B after reboot")
        g.cmd("mv /sd/oxide/probe-a.bin /sd/save.bin")
        g.cmd("update rollback", timeout=25, expect="rollback kernel or compiler mismatch")
        print("rejected missing rollback compiler")
        g.cmd("mv /sd/save.bin /sd/oxide/probe-a.bin")
        m = g.mark()
        g.serial("update rollback\n")
        g.need(r"boot 4: config\.txt \+ os\.txt -> kernel8\.img", 40, m, "rollback")
        g.need("boot complete in", 25, m, "A ready")
        compiler(g, "A rolled back")
    check(state(img).get("state") == "rolledback", "rollback state")
    for slot, data in zip("ab", probes):
        check(mkimage.sd_read(img, f"/oxide/probe-{slot}.bin") == data, f"slot {slot} bytes")
    mkimage.sd_write(img, "/again.czu", pkg.read_bytes())
    mkimage.sd_write(img, "/system/update/test-panic", b"1\n")
    with FwGuest(ctx, "pair-crash", img) as g:
        g.boot(25)
        m = g.mark()
        g.serial("update apply /sd/again.czu\n")
        g.need("trial-boot crash", 65, m, "B panic")
        g.need(r"boot 3: config\.txt \+ os\.txt -> kernel8\.img", 30, m, "fallback")
        g.need("boot complete in", 25, m, "A ready")
        compiler(g, "A after B panic")
    check(state(img).get("state") == "failed", "failed trial")
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("A"), "slot A retained")
    print("PASS")


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(124))
    run(*(Path(d).resolve() for d in sys.argv[1:]))
