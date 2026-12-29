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
    cmd = [sys.executable, os.path.join(ROOT, "tools", "build.py"), "-B", bdir, "-j4", "-D", "CZ_SELFTEST", "-D", "CZ_POOL_RESIDENT"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
    check(os.path.exists(os.path.join(bdir, "kernel8.img")) and "OK " in r.stdout,
          "selftest build failed: " + r.stdout[-800:])
    # no apps: QEMU has no DMA for the card, so reading them keeps the CPU while the test times its sleeps
    sd = ctx.sd_image("selftest", no_apps=True)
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
    return (m2.group(0).strip() if m2 else "SELFTEST PASSED") + "; groups: " + _replay_groups(ctx, log) + "; queue: " + _replay_queue(ctx, log) + "; scheduler: " + _replay_sched(ctx, log)


def _replay_groups(ctx, log):
    """The cores that the self test lent to groups, step by step on the proved model (formal/side)."""
    steps = re.findall(r"groups: ((?:group|start|exit) [\d ]+)", log)
    check(len(steps) > 200, f"only {len(steps)} steps of groups in the log")
    rc, said = _replay(ctx, "groups", steps)
    check(rc in (0, 77), "groups: " + said[-1])
    return said[-1]


def _replay(ctx, what, steps):
    trace = ctx.artifact(what + ".txt")
    with open(trace, "w", newline="\n") as f:
        f.write("\n".join(steps) + "\n")
    r = subprocess.run(["sh", os.path.join(ROOT, "formal", "side", "check.sh"), what, trace], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return r.returncode, ["not replayed, no lean here"] if r.returncode == 77 else r.stdout.strip().splitlines()


# Three pages have the cores; a compile (task 3) and a Worker (task 4) come; then what the code did.
QUEUE = [f"{w} {i} {a}" for i in range(3) for w, a in (("submit", f"0 0 {i}"), ("start", f"{3 - i} {i}"))] + ["submit 3 2 400 10", "submit 4 1 100 20"]
QUEUES = {
    "in turn": (["exit 2 50", "start 4 2 50", "exit 3 60", "start 3 3 60", "exit 2 70"], None),
    "another core": (["exit 2 50", "start 4 2 50", "limit 0 55", "exit 1 60", "exit 3 60", "limit 3 80", "start 3 1 80"], None),
    "past the limit": (["limit 0 30", "exit 1 40", "exit 2 41", "start 3 1 410", "cancel 4 450", "exit 3 460"], None),
    "forgotten": (["exit 2 50", "exit 3 60"], "should have had a core"),
    "forgotten at the end": (["exit 2 50"], "at the end: task 4 should"),
    "overtaken": (["exit 2 50", "start 3 2 50"], "out of turn"),
    "past the limit too early": (["limit 0 30", "exit 1 40", "exit 2 41", "start 3 1 300"], "out of turn"),
    "asked for its core": (["want 0 25"], "nobody needs one"),
    "asked because of the limit": (["limit 2 30", "want 0 31", "exit 1 40"], None),
    "a page cuts in": (["exit 2 50", "submit 5 0 0 51"], "should have had a core"),
    "cancelled, yet begun": (["cancel 4 30", "exit 2 50", "start 3 2 50", "exit 3 60", "start 4 3 60"], "out of turn"),
}


def _replay_queue(ctx, log):
    """The same for the starts that wait (Wait.lean); in the same run, that the replay tells right from wrong."""
    steps = re.findall(r"queue: ((?:submit|start|exit|cancel|limit|want) [\d ]+)", log)
    parts = [QUEUE + s for s, _ in QUEUES.values()] + [steps]
    rc, said = _replay(ctx, "queue", "\n--\n".join("\n".join(p) for p in parts).split("\n"))
    if rc == 77:
        return said[-1]
    check(len(said) == len(parts), f"the replay says {said}")
    for (name, (_, wrong)), answer in zip(QUEUES.items(), said):
        check((wrong or "all allowed") in answer, f"the replay of '{name}': {answer}")
    check(len(steps) > 400, f"only {len(steps)} steps of the queue in the log")
    check(rc == 1 and "all allowed" in said[-1], "queue: " + said[-1])
    return said[-1]


def _replay_sched(ctx, log):
    """What the scheduler did since the boot, on its specification (Sched.lean)."""
    steps = [s for ln in re.findall(r"steps: ([^\r\n]+)", log) for s in ln.split(";")]
    check(len(steps) > 2000, f"only {len(steps)} steps of the scheduler in the log")
    rc, said = _replay(ctx, "sched", steps)
    check(rc in (0, 77), "scheduler: " + said[-1])
    return said[-1]


@test("sched-bench", "boot")
def sched_bench(ctx):
    """`sched bench` measures what switching costs and ends; its threads are gone."""
    with ctx.guest("sched-bench", sd=ctx.sd_image("bench")) as g:
        g.boot(15)
        g.wait_quiet(0.8, 6)
        out = g.cmd("sched bench", expect=r"late after sleeping[^\n]*\n", timeout=40)
        check(len(re.findall(r"^\S.* +\d+ +\d+ +\d+(?:\s*| .*workers)\s*$", out, re.M)) in (7, 8), out)
        check("schedbench" not in g.cmd("ps"), "a thread is left")
        return out.strip().splitlines()[-1]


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


def _cores(g):
    """`cores`: (limit, shared jobs, [(items, wakeups) per core])."""
    out = g.cmd("cores", expect=r"core 3 .*wakeups")
    m = re.search(r"limit (\d) of 4", out)
    j = re.search(r"jobs\s+(\d+) shared", out)
    per = re.findall(r"core \d\s+(\d+) items, \d+ ms busy, (\d+) wakeups", out)
    check(m and j and len(per) == 4, f"`cores`: {out!r}")
    return int(m.group(1)), int(j.group(1)), [(int(a), int(b)) for a, b in per]


@test("cores", "boot")
def cores(ctx):
    """Worker cores 1-3 (cz_parallel_for): not started by the boot, right results on 1-4 cores, asleep when
    idle; one core with the powersave policy and at a low battery."""
    ctx.require_symbols("cz_parallel_for", what="worker cores")
    with ctx.guest("cores", sd=ctx.sd_image("cores"), battery=80) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        check("smp: cores 1-3 started" not in g.log, "the boot started the worker cores")
        out = g.cmd("cores bench", timeout=30, expect=r"(?m)^4 .*(ok|WRONG)")
        rows = re.findall(r"(?m)^(\d)\s+(\d+) us.*?(ok|WRONG)", out)
        check([r[0] for r in rows] == list("1234") and all(r[2] == "ok" for r in rows), f"bench: {out!r}")
        lim, jobs, a = _cores(g)
        check(lim == 4 and jobs > 0 and all(i > 0 for i, _ in a), f"limit {lim}, {jobs} jobs, {a}")
        time.sleep(3)
        _, jobs2, b = _cores(g)
        check(jobs2 == jobs and [w for _, w in a] == [w for _, w in b], f"workers woke while idle: {a} -> {b}")
        g.cmd("power policy powersave")
        time.sleep(0.5)
        check(_cores(g)[0] == 1, "powersave does not limit the cores")
        g.cmd("power policy ondemand")
        time.sleep(0.5)
        check(_cores(g)[0] == 4, "the limit did not come back")
        g.battery(8)
        time.sleep(3)
        check(_cores(g)[0] == 1, "battery at 8 % does not limit the cores")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return f"results ok on 1-4 cores, items {[i for i, _ in a]}, no wakeups while idle"


def _core_panic(ctx, kind, rx, timeout):
    ctx.require_symbols("cz_parallel_for", what="worker cores")
    with ctx.guest("cores-" + kind, sd=ctx.sd_image("cores-" + kind)) as g:
        g.boot(15)
        g.wait_quiet(0.8, 6)
        m = g.mark()
        g.serial("panic reboot 2\n")
        check(g.wait(r"restart in 2 s", 5, start=m, allow_fault=True), "panic reboot 2")
        g.serial(f"cores test {kind}\n")
        check(g.wait("KERNEL PANIC: " + rx, timeout, start=m, allow_fault=True), f"{rx!r} not seen: {g.since(m)[-500:]!r}")
        check(g.wait(r"crash: previous boot", 20, start=m, allow_fault=True), "no restart with the record")


@test("cores-fault", "boot")
def cores_fault(ctx):
    """A CPU exception on a worker core: core 0 panics with it and restarts."""
    _core_panic(ctx, "fault", r"core [1-3]: CPU exception data abort at PC=\w+ FAR=1?[0-9a-f]", 8)


@test("cores-misuse", "boot")
def cores_misuse(ctx):
    """A kernel call on a worker core (cz_yield) panics with its name instead of corrupting the scheduler."""
    _core_panic(ctx, "yield", r"core [1-3]: cz_yield\(\) on a worker core", 8)


@test("cores-memory", "boot")
def cores_memory(ctx):
    """A worker core stops in the heap while it has the lock: core 0 does not wait for it."""
    _core_panic(ctx, "memory", r"core [1-3]: .*(free|heap)", 8)


@test("cores-hang", "boot")
def cores_hang(ctx):
    """An item that never ends on a worker core: panic after 10 s."""
    _core_panic(ctx, "hang", r"core [1-3] hung: item \d+", 20)
