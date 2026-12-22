"""Build, boot and kernel self tests."""
import os
import re
import subprocess
import sys
import time

from czlib import test, check, Skip, Fail, ROOT, Guest


@test("modules", "build")
def build_modules(ctx):
    """Every module compiles (tools/build.py run by --build)."""
    b = ctx.build_result
    if b is None:
        raise Skip("run with --build to (re)build and check modules")
    check(b["ok"], "kernel did not link:\n" + b["output"][-1500:])
    if b["failed_modules"]:
        excerpts = []
        for m in b["failed_modules"]:
            i = b["output"].find(f"==== MODULE FAILED: {m} ====")
            err = [ln for ln in b["output"][i:i + 4000].splitlines()[1:] if "error" in ln][:2]
            excerpts.append(f"{m}: {' / '.join(e.strip()[:160] for e in err)}")
        raise Fail("failed modules: " + "; ".join(excerpts))
    return f"all modules OK ({b['seconds']:.0f}s)"


@test("unresolved", "build")
def build_unresolved(ctx):
    """No unresolved symbols (what --strict would complain about)."""
    und = sorted(ctx.info.undefined)
    if und:
        raise Fail(f"{len(und)} unresolved: " + " ".join(und[:60]) + (" …" if len(und) > 60 else ""))
    return "none"


@test("emu", "boot")
def boot_emu(ctx):
    """Boots in emulator (PV) mode; reports guest boot time and wall-clock time."""
    with ctx.guest("boot-emu") as g:
        ms = g.boot(15)
        wall = time.time() - g.t_start
        g.wait_quiet(1.0, 5)
        f = g.faulted()
        check(not f, f"fault after boot: {f}")
        check("platform: QEMU raspi3ap + CardputerZero emulator bridge" in g.log, "PV bridge not detected")
    check(ms < 3000, f"boot took {ms} ms (> 3 s)")
    return f"boot complete in {ms} ms (guest), {wall:.1f} s wall incl. QEMU start"


@test("headless", "boot")
def boot_headless(ctx):
    """Boots in plain QEMU (no PV bridge, serial only) without faulting."""
    with ctx.guest("boot-headless", no_pv=True) as g:
        ms = g.boot(15)
        g.wait_quiet(1.0, 5)
        check(not g.faulted(), f"fault: {g.faulted()}")
        check("QEMU raspi3ap (headless)" in g.log, "platform not detected as headless QEMU")
    return f"boot complete in {ms} ms"


@test("initcalls", "boot")
def boot_initcalls(ctx):
    """No init function reports an error in the emulator (hardware-only drivers must stay quiet)."""
    with ctx.guest("boot-initcalls", sd=ctx.sd_image("initcalls")) as g:
        g.boot(15)
        g.wait_quiet(1.5, 6)
        log = g.log
    failed = re.findall(r"init: (\S+) failed: (-?\d+)", log)
    errors = re.findall(r"\] E (\w+): (.*)", log)
    if failed:
        raise Fail("failed initcalls: " + ", ".join(f"{n} ({r})" for n, r in failed))
    if errors:
        return f"{len(ctx.info.initcalls)} initcalls OK; error logs: " + "; ".join(f"{t}: {m[:60]}" for t, m in errors[:5])
    return f"{len(ctx.info.initcalls)} initcalls, none failed"


@test("selftest", "boot", slow=True)
def selftest(ctx):
    """Kernel self test (-D CZ_SELFTEST: scheduler, timers, heap, printf, ...).
    Module self tests (CZ_SELFTEST_<MODULE>) need their own fixtures/environments (and some power
    off or panic on purpose); their owners run them via tests/host/<module>/run.sh (make hosttest)."""
    bdir = ctx.build_dir.rstrip("/") + "-selftest"
    cmd = [sys.executable, os.path.join(ROOT, "tools", "build.py"), "-B", bdir, "-j4", "-D", "CZ_SELFTEST"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
    check(os.path.exists(os.path.join(bdir, "kernel8.img")) and "OK " in r.stdout,
          "selftest build failed: " + r.stdout[-800:])
    sd = ctx.sd_image("selftest")
    g = Guest(os.path.join(bdir, "kernel8.img"), sd=sd, log_path=ctx.artifact("logs/selftest.log"))
    with g:
        m = g.wait(r"SELFTEST (PASSED|FAILED)", 90)
        g.wait_quiet(1.0, 20)
        log = g.log
    fails = [ln for ln in log.splitlines() if re.search(r"\bFAIL", ln) and "SELFTEST PASSED" not in ln]
    if not m:
        raise Fail("no SELFTEST PASSED/FAILED marker" + (f"; fault: {g.faulted()}" if g.faulted() else ""))
    if m.group(1) != "PASSED" or fails:
        raise Fail("; ".join(f.strip()[:160] for f in fails[:6]) or "SELFTEST FAILED")
    m2 = re.search(r"SELFTEST PASSED[^\n]*", log)
    return m2.group(0).strip() if m2 else "SELFTEST PASSED"


@test("panic-restart", "boot")
def panic_restart(ctx):
    """`panic reboot 2` then `panic test`: the panic screen counts down, the system restarts by
    itself, the next boot logs the record (message, thread, the log before it) and `panic` shows
    it again; `panic reboot 0` keeps the next panic on its screen.  (Serial + wait throughout: the
    harness's fault check would stop at the deliberate panics and at `panic`'s "after a panic:".)"""
    ctx.require_symbols("cz__panic_restart", what="panic restart")
    sd = ctx.sd_image("panic")
    with ctx.guest("panic-restart", sd=sd) as g:
        g.boot(15)
        g.wait_quiet(0.8, 6)

        def run(line, rx, timeout=5):
            m = g.mark()
            g.serial(line + "\n")
            check(g.wait(rx, timeout, start=m, allow_fault=True), f"`{line}`: {rx!r} not seen: {g.since(m)[-300:]!r}")
            return m

        run("panic reboot 2", r"restart in 2 s")
        m0 = run("panic test itest", r"KERNEL PANIC: panic test from the shell: itest")
        check(g.wait(r"restarting in 2 s", 5, start=m0, allow_fault=True), "no restart countdown")
        check(g.wait(r"crash: previous boot .* in thread 'sh:panic', restarted by itself", 20, start=m0, allow_fault=True),
              "the next boot did not report the panic")
        check(g.wait(r"boot complete", 15, start=m0, allow_fault=True), "no second boot")
        g.wait_quiet(0.8, 6)
        run("panic", r"panic test from the shell: itest")
        run("panic reboot 0", r"stay on the panic screen")
        m1 = run("panic test again", r"KERNEL PANIC: panic test from the shell: again")
        time.sleep(4)
        check(not re.search(r"restarting in|boot complete", g.since(m1)), "restarted although kernel.panic_reboot_s=0")
    return "panic -> countdown -> restart -> record shown; 0 = stays"
