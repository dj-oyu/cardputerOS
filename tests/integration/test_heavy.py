"""Heavy CPU workloads (services/heavy) and the worker pool (kernel/core/pool.c, smp.c) they run on."""
import re
import time

from czlib import test, check
from test_shell import shell_session
from test_proc import _jobs


@test("digest", "heavy")
def heavy_digest(ctx):
    """`heavy` computes all five workloads correctly; two at once in the background do too."""
    ctx.require_symbols("cz_heavy_unit", what="heavy workloads")
    g = shell_session(ctx, "heavy-digest")
    try:
        out = g.cmd("heavy; echo H:$?", timeout=90, expect=r"H:\d+")
        check("H:0" in out and "WRONG" not in out, f"heavy failed: {out[-600:]!r}")
        times = dict(re.findall(r"(?m)^(\w+)\s+passes=1 wall=(\d+) us .* ok", out))
        check(set(times) == {"mandel", "hash", "mem", "wave", "compile"}, f"workloads reported: {times}")
        # the two that keep the most live state, interleaved unit by unit
        out = g.cmd("heavy mandel & heavy wave & wait %1; echo A:$?; wait %2; echo B:$?", timeout=90,
                    expect=r"B:\d+")
        check("A:0" in out and "B:0" in out, f"concurrent jobs: {out[-300:]!r}")
        out = g.cmd("heavy -s 99; echo U:$?", timeout=5, expect=r"U:\d+")
        check("U:2" in out and "usage" in out, f"bad argument: {out!r}")
    finally:
        g.stop()
    return ", ".join(f"{k} {int(v) / 1000:.0f} ms" for k, v in times.items())


def _cores(g):
    """{core: (state, units, wakes)} from `cores`."""
    out = g.cmd("cores", timeout=5, expect=r"jobs running: \d+")
    return {int(m[0]): (m[1], int(m[2]), int(m[3]))
            for m in re.findall(r"(?m)^\s*(\d)\s+(\w+)\s+(\d+)\s+\d+\s+\d+\s+(\d+)", out)}


@test("multicore", "heavy")
def heavy_multicore(ctx):
    """Cores 1-3 start on first use, all workloads are right on 2-4 cores, also when jobs compete; then the cores sleep."""
    ctx.require_symbols("cz_pool_run", what="worker pool")
    g = shell_session(ctx, "heavy-multicore")
    try:
        c = _cores(g)
        check([c[i][0] for i in range(4)] == ["kernel", "off", "off", "off"], f"cores before use: {c}")
        speed = {}
        for j in (2, 3, 4):
            out = g.cmd(f"heavy -j {j}; echo H:$?", timeout=90, expect=r"H:\d+")
            check("H:0" in out and "WRONG" not in out, f"heavy -j {j} failed: {out[-600:]!r}")
            speed[j] = re.findall(rf"{j} cores measured: \d+ us \(x([\d.]+)\)", out)
            check(len(speed[j]) == 5, f"heavy -j {j}: {out[-600:]!r}")
        c = _cores(g)
        check(all(c[i][0] == "worker" and c[i][1] > 100 for i in (1, 2, 3)), f"workers did not work: {c}")
        # a job at its core limit does not keep waking the other cores
        g.cmd("heavy -j 2 -t 2 wave", timeout=20, expect="cores measured")
        d = _cores(g)
        units, wakes = (sum(d[i][k] - c[i][k] for i in (1, 2, 3)) for k in (1, 2))
        check(wakes < units / 4, f"{wakes} wake-ups for {units} units: {c} -> {d}")
        # three jobs with different core limits share the pool
        out = g.cmd("heavy -j 4 -t 3 mandel & heavy -j 3 -t 3 wave & heavy -j 2 -t 3 compile & "
                    "wait %1; echo A:$?; wait %2; echo B:$?; wait %3; echo C:$?", timeout=90, expect=r"C:\d+")
        check(all(s in out for s in ("A:0", "B:0", "C:0")), f"competing jobs: {out[-300:]!r}")
        # idle: no unit, no wake-up
        c0 = _cores(g)
        time.sleep(2)
        c1 = _cores(g)
        check(c0 == c1, f"workers active without work: {c0} -> {c1}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return "mandel/hash/mem/wave/compile " + ", ".join(f"-j {j}: x" + "/".join(v) for j, v in speed.items())


@test("quiet", "heavy")
def heavy_quiet(ctx):
    """A quiet job leaves core 0 idle, gives way to a normal job, and can be killed."""
    ctx.require_symbols("cz_pool_run", what="worker pool")
    g = shell_session(ctx, "heavy-quiet")
    try:
        out = g.cmd("heavy -q; echo H:$?", timeout=60, expect=r"H:\d+")
        rows = re.findall(r"(?m)^(\w+)\s+quiet, 3 workers: \d+ us, 1 passes ok, core 0 busy ([\d.]+)%, units per core (\d+)/", out)
        check("H:0" in out and len(rows) == 5, f"heavy -q failed: {out[-600:]!r}")
        check(all(r[2] == "0" for r in rows), f"core 0 ran units of a quiet job: {rows}")
        g.cmd("heavy -q -t 60 mandel &", expect=r"\[1\] \d+")
        time.sleep(0.5)
        out = g.cmd("heavy -j 4 wave; echo H:$?", timeout=20, expect=r"H:\d+")
        check("H:0" in out and "WRONG" not in out, f"normal job next to a quiet one: {out[-300:]!r}")
        speed = re.findall(r"4 cores measured: \d+ us \(x([\d.]+)\)", out)
        g.cmd("kill %1; wait %1", timeout=5)
        out = g.cmd("cores", timeout=5, expect=r"jobs running: \d+")
        check("jobs running: 0" in out, f"quiet job left: {out!r}")
    finally:
        g.stop()
    return "core 0 busy " + "/".join(r[1] for r in rows) + f" %; -j 4 wave next to a quiet job on 3 workers: x{speed[0]}"


@test("kill", "heavy")
def heavy_kill(ctx):
    """Killing a job that uses all cores leaves the pool empty and usable, 15 times in a row."""
    ctx.require_symbols("cz_pool_run", what="worker pool")
    g = shell_session(ctx, "heavy-kill")
    try:
        g.cmd("heavy -j 4 hash", timeout=20, expect="cores measured")
        for i in range(1, 16):
            g.cmd(f"heavy -j 4 {('mandel', 'wave', 'compile')[i % 3]} -t 60 &", expect=rf"\[{i}\] \d+")
            time.sleep(0.25 if i % 3 else 0.6)          # also into the multicore pass
            g.cmd(f"kill %{i}; wait %{i}", timeout=5)
        out = g.cmd("cores", timeout=5, expect=r"jobs running: \d+")
        check("jobs running: 0" in out, f"jobs left: {out!r}")
        out = g.cmd("heavy -j 4 wave; echo H:$?", timeout=20, expect=r"H:\d+")
        check("H:0" in out, f"pool unusable after kills: {out!r}")
    finally:
        g.stop()
    return "15 kills, no job left"


@test("soak", "heavy")
def heavy_soak(ctx):
    """The shell answers while `heavy -t` runs in the background, and `kill` stops it at once."""
    ctx.require_symbols("cz_heavy_unit", what="heavy workloads")
    g = shell_session(ctx, "heavy-soak")
    try:
        g.cmd("heavy -j 4 -t 60 mandel &", expect=r"\[1\] \d+")
        time.sleep(4.0)                           # past the pass on one core
        t0 = time.time()
        g.cmd("echo alive-$?", timeout=5, expect=r"alive-0")
        dt = time.time() - t0
        g.cmd("kill %1; wait %1", timeout=5)      # (a status of 130 ends the command line)
        time.sleep(0.3)
        check(_jobs(g).get(1, (0, ""))[1] == "killed(130)", f"job not killed: {_jobs(g)}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return f"echo answered in {dt * 1000:.0f} ms under load"
