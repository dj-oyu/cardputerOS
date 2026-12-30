"""Fail-safe OS updates (services/update) end to end, with the boot firmware
emulation (czrun --fw, tools/emu/czfw.py): A/B slots, tryboot trial boot,
commit, crash during the trial -> automatic return to the old slot, rollback,
firmware without tryboot, and the USB path (czrun `usb copy`) when available.

Kernel A = the build under test.  Kernel B = the same tree built again into
<artifacts>/update-kernel-b with -D CZ_TEST_PANIC_ON_BOOT (a different build
id; it panics in its trial boot only if /sd/system/update/test-panic exists).
B lives in the run's artifacts dir so concurrent suites don't share it.
"""
import os
import re
import subprocess
import sys
import time

import czlib
from czlib import Fail, Skip, check, strip_ansi, test

ROOT = czlib.ROOT
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tools", "emu"))
import mkimage   # noqa: E402
import mkupdate  # noqa: E402
import czfw      # noqa: E402

COMMIT_S = 3


class FwGuest(czlib.Guest):
    """A Guest booted through the firmware emulation: survives guest reboots."""

    def __init__(self, ctx, name, sd, ignore_tryboot=False):
        super().__init__(ctx.kernel, sd=sd, log_path=os.path.join(ctx.art, "logs", name + ".log"),
                         extra={"fw": True})
        self.fw = czfw.attach(self.emu, ignore_tryboot=ignore_tryboot, panic_reset_s=1.0)

    def alive(self):
        e = self.emu
        if self.fw.failed or e.stop or e.proc is None:
            return False
        rc = e.proc.poll()
        return rc is None or rc == 0 or self.fw.restarting

    def serial(self, text):
        for _ in range(100):                   # not while QEMU is being restarted
            if not self.fw.restarting and self.emu.proc.poll() is None:
                break
            time.sleep(0.05)
        super().serial(text)

    def need(self, regex, timeout, start, what):
        m = self.wait(regex, timeout, start=start)
        if not m:
            raise Fail(f"{what}: /{regex}/ not seen" + (f" (firmware: {self.fw.failed})" if self.fw.failed else "")
                       + f"; log tail: {strip_ansi(self.log[-900:])!r}" + self._fault_note())
        return m


def kernels(ctx):
    """(build id A, build id B, package B) - builds B once per run."""
    if "update" in ctx.cache:
        return ctx.cache["update"]
    ctx.require_cmd("update")
    try:
        a = mkupdate.image_info(open(ctx.kernel, "rb").read())["build"]
    except mkupdate.PackageError as e:
        raise Skip(f"kernel has no build id ({e})")
    for t in ("mtype", "mcopy"):
        if not czlib.which(t):
            raise Skip(f"{t} (mtools) not installed")
    b_dir = ctx.artifact("update-kernel-b")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "-B", b_dir, "-j8",
                        "-D", "CZ_TEST_PANIC_ON_BOOT"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, cwd=ROOT)
    if r.returncode != 0 or not re.search(r"^OK .*kernel8\.img", r.stdout, re.M):
        raise Fail("building kernel B failed: " + r.stdout[-800:])
    pkg = ctx.artifact("update-B.czu")
    info = mkupdate.make_package(os.path.join(b_dir, "kernel8.img"), pkg)
    check(info["build"] != a, "kernel B has its own build id")
    ctx.cache["update"] = (a, info["build"], pkg)
    return ctx.cache["update"]


def card(ctx, name, pkg=None, panic=False):
    img = ctx.sd_image(name, settings=[f"update.commit_s={COMMIT_S}"], no_music=True)
    if pkg:
        mkimage.sd_write(img, "/cardputeros-test-update.czu", open(pkg, "rb").read())
    if panic:
        subprocess.run(["mmd", "-i", mkimage._spec(img), "::/system/update"], env=mkimage.MT_ENV,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        mkimage.sd_write(img, "/system/update/test-panic", b"1\n")
    return img


def state(img):
    raw = mkimage.sd_read(img, "/system/update/state.ini") or b""
    return dict(ln.split("=", 1) for ln in raw.decode(errors="replace").splitlines() if "=" in ln)


def status(g):
    """`update status` hashes both slots: wait for its last line, not for a quiet console."""
    return g.cmd("update status", timeout=20, expect=r"\ntryboot: [^\n]+\n")


def apply_update(g, b):
    """update apply -> reboot for the trial boot of B; returns the log mark before the command."""
    m = g.mark()
    # "\nupdate: " is the command's own error line (other threads log "errors 0" and the like meanwhile)
    out = g.cmd("update apply", timeout=40, expect=r"installed\. Rebooting|\nupdate: [^\n]+\n")
    check("installed" in out, f"update apply: {out[-400:]!r}")
    return m


# `update status` and `update check` hash the kernels / packages for about a second before they print
# their last line: wait for it, not for a quiet console (a log line right after the command would end
# that wait too early)
CHECK_END = r"update available[^\n]*\n|no new update to offer|no update package"


@test("update_commit", "update", slow=True)
def t_commit(ctx):
    """update apply -> tryboot boot of slot B -> commit; os.txt -> B, package moved, reboot stays on B."""
    a, b, pkg = kernels(ctx)
    img = card(ctx, "update-commit", pkg)
    with FwGuest(ctx, "update-commit", img) as g:
        g.need(r"\[czfw\] boot 1: config\.txt \+ os\.txt -> kernel8\.img", 15, 0, "first boot (slot A)")
        g.boot(20)
        st = status(g)
        check(f"build {a}, slot A" in st, f"status before: {st!r}")
        check("tryboot: available" in st, f"tryboot available with --fw: {st!r}")
        chk = g.cmd("update check", expect=CHECK_END)
        check(b in chk, f"update check lists the package: {chk!r}")
        m = apply_update(g, b)
        g.need(r"\[czfw\] boot 2: tryboot\.txt -> kernel8b\.img \(tryboot\)", 20, m, "trial boot via tryboot.txt")
        g.need(rf"update: trial boot of build {b}", 20, m, "B sees its trial")
        g.need(rf"update: committed build {b}", 20 + COMMIT_S, m, "commit")
        st = status(g)
        check(f"build {b}, slot B" in st and "os.txt:  slot B" in st, f"status after commit: {st!r}")
        check("state:   committed" in st, f"state committed: {st!r}")
        m = g.mark()
        g.serial("reboot\n")
        g.need(r"\[czfw\] boot 3: config\.txt \+ os\.txt -> kernel8b\.img\n", 20, m, "normal boot stays on B")
        g.need(rf"update: build {b} .*os\.txt slot B, state committed", 20, m, "B after reboot")
        g.boot(20)
        boots = g.fw.boots
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("B"), "os.txt -> kernel8b.img (64 bytes)")
    check(mkimage.sd_read(img, "/tryboot.txt") is None, "tryboot.txt removed after the commit")
    check("cardputeros-test-update.czu" not in (mkimage.sd_list(img, "/") or []), "package removed from /")
    check("cardputeros-test-update.czu" in (mkimage.sd_list(img, "/update/applied") or []),
          "package kept in /update/applied")
    s = state(img)
    check(s.get("state") == "committed" and s.get("build") == b and s.get("prev_build") == a, f"state.ini: {s}")
    ctx.cache["update_committed_sd"] = img
    return f"A {a[:8]} -> B {b[:8]} committed, {boots} boots"


HOLD = """import os, time
f = open({path!r})
print('HOLD' + 'ING')
{until}
time.sleep({secs})
f.close()
print('RELEA' + 'SED')
"""
# do_commit deletes tryboot.txt between os.txt and state.ini
UNTIL_STATE = """while 'tryboot.txt' in os.listdir('/sd'):
    time.sleep(0.02)"""


def commit_while_held(ctx, name, path, until, secs):
    """Trial boot of B in which another program holds `path` open across the commit (FAT then refuses
    to open it for writing: -CZ_EBUSY).  Returns the trial boot's log from HOLDING on."""
    a, b, pkg = kernels(ctx)
    img = card(ctx, name, pkg)
    mkimage.sd_write(img, "/hold.py", HOLD.format(path=path, until=until, secs=secs).encode())
    with FwGuest(ctx, name, img) as g:
        g.boot(20)
        g.need(r"update package .* found", 10, 0, "package seen")
        m = apply_update(g, b)
        g.need(r"\[czfw\] boot 2: tryboot\.txt", 20, m, "trial boot")
        g.need(rf"update: trial boot of build {b}", 20, m, "B sees its trial")
        g.need(r"boot complete in", 20, g.log.index("trial boot of build", m), "B is up")
        time.sleep(0.3)
        h = g.mark()
        g.serial("python /sd/hold.py\n")
        g.need(r"HOLDING", COMMIT_S, h, f"{path} held open before the commit")
        g.need(r"RELEASED", 20, h, f"{path} released")
        g.need(rf"update: committed build {b}", 15, h, "commit")
        time.sleep(1.0)
        log = strip_ansi(g.log[h:])
        st = status(g)
        check("state:   committed" in st and "(TRIAL" not in st and "os.txt:  slot B" in st,
              f"status after the commit: {st!r}")
    s = state(img)
    check(s.get("state") == "committed" and s.get("build") == b, f"state.ini: {s}")
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("B"), "os.txt -> slot B")
    check(log.count("committed build") == 1, "committed once")
    return log


@test("update_commit_state_busy", "update", slow=True)
def t_commit_state_busy(ctx):
    """state.ini is open in another program for a moment during the commit: the commit waits for it."""
    log = commit_while_held(ctx, "update-state-busy", "/sd/system/update/state.ini", UNTIL_STATE, 1)
    check(log.index("RELEASED") < log.index("committed build"), "committed after the reader closed the file")
    check("cannot write" not in log, f"no failed write: {log[-600:]!r}")
    return "waited for the reader, committed"


@test("update_commit_state_held", "update", slow=True)
def t_commit_state_held(ctx):
    """state.ini stays open longer than one commit attempt waits: no success is reported meanwhile and
    the commit is repeated until it is on the card."""
    log = commit_while_held(ctx, "update-state-held", "/sd/system/update/state.ini", UNTIL_STATE, 4)
    check("cannot write /sd/system/update/state.ini: -16" in log, f"the first attempt fails: {log[-600:]!r}")
    check(log.index("RELEASED") < log.index("committed build"), "not reported as committed while it was not")
    return "failed attempt repeated, committed"


@test("update_commit_ostxt_busy", "update", slow=True)
def t_commit_ostxt_busy(ctx):
    """os.txt is open during the commit: the healthy trial is not given up."""
    until = f"while time.ticks_ms() < {COMMIT_S * 1000 + 1000}:\n    time.sleep(0.02)"
    log = commit_while_held(ctx, "update-ostxt-busy", "/sd/os.txt", until, 0.2)
    check(log.index("RELEASED") < log.index("os.txt -> slot B"), "os.txt written after the reader closed it")
    return "waited for the reader, committed"


@test("update_rollback_unfinished", "update", slow=True)
def t_rollback_unfinished(ctx):
    """Rollback while the commit has switched os.txt but cannot write state.ini: os.txt goes back to A."""
    a, b, pkg = kernels(ctx)
    img = card(ctx, "update-rb-unfinished", pkg)
    mkimage.sd_write(img, "/hold.py",
                     HOLD.format(path="/sd/system/update/state.ini", until=UNTIL_STATE, secs=60).encode())
    with FwGuest(ctx, "update-rb-unfinished", img) as g:
        g.boot(20)
        g.need(r"update package .* found", 10, 0, "package seen")
        m = apply_update(g, b)
        g.need(r"boot complete in", 20, g.need(rf"update: trial boot of build {b}", 30, m, "trial").end(), "B is up")
        time.sleep(0.3)
        g.serial("python /sd/hold.py &\n")
        g.need(r"cannot write /sd/system/update/state\.ini: -16", 15, m, "the commit cannot finish")
        check(f"committed build {b}" not in g.log[m:], "no success reported")
        m = g.mark()
        out = g.cmd("update rollback", timeout=20, expect=r"rolled back|cannot roll back")
        check("rolled back" in out, f"rollback: {out!r}")
        g.need(r"\[czfw\] boot 3: config\.txt \+ os\.txt -> kernel8\.img\n", 20, m, "boots A again")
        g.need(r"boot complete in", 20, m, "A is up")
        st = status(g)
        check(f"build {a}, slot A" in st and "state:   failed" in st, f"status: {st!r}")
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("A"), "os.txt -> slot A")
    return "unfinished commit -> back on A"


@test("update_rollback", "update", slow=True)
def t_rollback(ctx):
    """update rollback after a commit -> back to slot A (os.txt), state rolledback."""
    a, b, _ = kernels(ctx)
    img = ctx.cache.get("update_committed_sd")
    if not img:
        raise Skip("needs update.update_commit")
    with FwGuest(ctx, "update-rollback", img) as g:
        g.need(r"\[czfw\] boot 1: config\.txt \+ os\.txt -> kernel8b\.img", 15, 0, "boots B")
        g.boot(20)
        st = status(g)
        check(f"other:   slot A = CardputerOS" in st and a in st, f"other slot A listed: {st!r}")
        m = g.mark()
        # hashes three kernels and a compiler: over 20 s with all features
        out = g.cmd("update rollback", timeout=60, expect=r"rolled back|rollback:|cannot|error")
        check("rolled back" in out, f"rollback: {out!r}")
        g.need(r"\[czfw\] boot 2: config\.txt \+ os\.txt -> kernel8\.img\n", 20, m, "boots A again")
        g.need(rf"update: build {a} .*os\.txt slot A, state rolledback", 20, m, "A after rollback")
        g.boot(20)
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("A"), "os.txt -> kernel8.img")
    check(state(img).get("state") == "rolledback", f"state.ini: {state(img)}")
    return "B -> A"


@test("update_trial_crash", "update", slow=True)
def t_crash(ctx):
    """New kernel panics in its trial boot -> (emulated) watchdog reset -> firmware boots config.txt
    = old slot A -> state failed, os.txt untouched, package not offered again."""
    a, b, pkg = kernels(ctx)
    img = card(ctx, "update-crash", pkg, panic=True)
    with FwGuest(ctx, "update-crash", img) as g:
        g.boot(20)
        m = apply_update(g, b)
        g.need(r"\[czfw\] boot 2: tryboot\.txt -> kernel8b\.img \(tryboot\)", 20, m, "trial boot")
        g.need(r"trial-boot crash", 20, m, "B panics in its trial")
        g.need(r"\[czfw\] boot 3: config\.txt \+ os\.txt -> kernel8\.img\n", 20, m, "watchdog -> old slot")
        g.need(rf"update: update to build {b} failed: the new kernel failed during its trial boot", 20, m,
               "A reports the failed update")
        g.boot(20)
        st = status(g)
        check(f"build {a}, slot A" in st and "state:   failed" in st, f"status: {st!r}")
        chk = g.cmd("update check", expect=CHECK_END)
        check("not offered again" in chk and "update available" not in chk, f"failed build not offered: {chk!r}")
        time.sleep(1.0)
        check(g.fw.boots == 3, f"no boot loop ({g.fw.boots} boots)")
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("A"), "os.txt still slot A")
    s = state(img)
    check(s.get("state") == "failed" and s.get("build") == b, f"state.ini: {s}")
    return "trial crash -> back on A, state failed"


@test("update_no_tryboot_fw", "update", slow=True)
def t_no_tryboot(ctx):
    """Firmware ignoring the tryboot flag: the old kernel comes back, the update is marked failed cleanly."""
    a, b, pkg = kernels(ctx)
    img = card(ctx, "update-notryboot", pkg)
    with FwGuest(ctx, "update-notryboot", img, ignore_tryboot=True) as g:
        g.boot(20)
        m = apply_update(g, b)
        g.need(r"\[czfw\] tryboot flag set but ignored", 20, m, "firmware ignores tryboot")
        g.need(r"\[czfw\] boot 2: config\.txt \+ os\.txt -> kernel8\.img\n", 20, m, "boots A")
        g.need(rf"update: update to build {b} failed: the new kernel did not start", 20, m, "failure noticed")
        g.boot(20)
        st = status(g)
        check("state:   failed" in st and f"build {a}" in st, f"status: {st!r}")
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("A"), "os.txt still slot A")
    return "tryboot ignored -> A, failed"


@test("update_usb_copy", "update", slow=True)
def t_usb_copy(ctx):
    """The real path: USB drive (PV UDC) -> host copies the package (czrun `usb copy`) -> eject ->
    remount -> update apply -> commit."""
    a, b, pkg = kernels(ctx)
    src = open(os.path.join(ROOT, "tools", "emu", "czrun.py")).read()
    if "usb copy" not in src or "usb connect" not in src:
        raise Skip("czrun has no `usb connect/copy/eject` verbs yet")
    img = card(ctx, "update-usb")
    script = ("wait boot complete; sleep 1; serial usb drive\\n; waitnew SD card exported; usb connect; "
              f"usb copy {pkg} /cardputeros-usb-update.czu; usb eject; waitnew mounted at /sd again; sleep 1; "
              "serial update apply\\n; waitnew boot 2: tryboot.txt; "
              f"waitnew update: committed build {b}; sleep 1")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "emu", "czrun.py"), "--fw", "--sd", img,
                        "--timeout", "40", "--run", script], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, cwd=ROOT, timeout=240)
    with open(os.path.join(ctx.art, "logs", "update-usb.log"), "w") as f:
        f.write(r.stdout)
    if r.returncode != 0:
        raise Fail(f"czrun rc {r.returncode}: {strip_ansi(r.stdout[-1200:])!r}")
    check(mkimage.sd_read(img, "/os.txt") == mkimage.os_txt("B"), "os.txt -> slot B")
    return "usb copy -> committed"


@test("update_app", "update")
def t_app(ctx):
    """The USB app opens (usb app) and draws; `usb` reports the device port.  It closes at once, also while it still
    reads the kernels of both slots."""
    ctx.require_cmd("usb")
    img = ctx.sd_image("update-app", no_music=True)
    mkimage.sd_write(img, "/kernel8b.img", open(ctx.kernel, "rb").read())
    with ctx.guest("update-app", sd=img) as g:
        g.boot(20)
        out = g.cmd("usb")
        check("USB device port:" in out and "USB drive:" in out, f"usb: {out!r}")
        p0 = ctx.artifact("update-app-0.png")
        g.shot(p0)
        g.cmd("usb app")
        time.sleep(1.5)
        p1 = ctx.artifact("update-app-1.png")
        g.shot(p1)
        check(czlib.image_diff(p0, p1) > 0.05, "USB app drawn")
        g.key("HOME")
        time.sleep(1.0)
        m = g.mark()
        g.cmd("usb app")
        check(g.wait(r"ui: app usb started", 5, start=m), "the USB app opens again")
        m = g.mark()
        g.key("HOME")
        check(g.wait(r"ui: app usb exited", 2, start=m), "the USB app does not close while it reads the slots")
    return "ok"
