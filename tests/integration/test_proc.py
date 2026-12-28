"""Processes and background jobs: `cmd &`, jobs, kill, wait, logs, ps -p (docs/MULTITASKING.md)."""
import re
import time

from czlib import test, check, Skip, Fail
from test_shell import shell_session
from test_net import _net_session


def _need_jobs(ctx):
    ctx.require_symbols("cz_proc_spawn", "sh_job_run_bg", what="processes / shell jobs")


def _heap_used(g):
    """(KiB used, live allocations) from `free`."""
    out = g.cmd("free", timeout=5)
    m = re.search(r"(?m)^heap:\s+\d+\s+(\d+)", out)
    n = re.search(r"live: (\d+)", out)
    if not m or not n:
        raise Fail(f"`free` output not understood: {out[-200:]!r}")
    return int(m.group(1)), int(n.group(1))


def _proc_threads(g):
    """Threads that belong to a process (PID column of `ps` not 0)."""
    out = g.cmd("ps", timeout=5)
    return [m.group(0) for m in re.finditer(r"(?m)^\s*\d+ \S+\s+\w+\s+\d+\s+([1-9]\d*)\s", out)]


def _jobs(g):
    """{job id: (pid, state)} from `jobs -l`."""
    out = g.cmd("jobs -l", timeout=5)
    return {int(m.group(1)): (int(m.group(2)), m.group(3))
            for m in re.finditer(r"(?m)^\[(\d+)\][+\- ]? *(\d+) (\S+)", out)}


@test("jobs", "proc")
def proc_jobs(ctx):
    """`cmd &` starts a job; jobs / ps -p / kill / wait / logs work; exit codes and kills are reported."""
    _need_jobs(ctx)
    g = shell_session(ctx, "proc-jobs")
    try:
        def bg(cmd, then):
            """Start cmd &, wait for `then` in its output or its status line, return its PID."""
            m0 = g.mark()
            g.serial(cmd + " &\n")
            m = g.wait(r"\[\d+\] (\d+)", 5, start=m0)
            check(m and g.wait(then, 5, start=m0), f"{cmd} &: {g.log[m0:]!r}")
            g.wait_quiet(0.3, 5)
            return int(m.group(1))

        pid = bg("sleep 30", r"\[1\] \d+")
        echo = bg("echo hello-from-job", r"\[2\]\S? +Done +echo")
        bg("false", r"\[\d+\]\S? +Exit 1 +false")
        bg("nosuchcmd42", r"command not found")
        check(_jobs(g) == {1: (pid, "Running")}, f"jobs: {_jobs(g)}")
        out = g.cmd("ps -p", timeout=5)
        check(re.search(rf"(?m)^\s*{pid}\s+0\s+run\s+1\s.*sleep$", out), f"ps -p does not list the job: {out!r}")
        out = g.cmd("ps", timeout=5)
        check(re.search(rf"(?m)^\s*\d+ sh:sleep\s+block\s+0\s+{pid}\s", out), f"ps has no PID column: {out!r}")
        out = g.cmd(f"logs {echo}", timeout=5)
        check("hello-from-job" in out, f"logs PID: {out!r}")
        m0 = g.mark()
        g.serial(f"kill {pid}\n")
        check(g.wait(r"\[1\]\S? +Terminated +sleep 30", 5, start=m0), f"sleep not killed: {g.log[m0:]!r}")
        g.wait_quiet(0.3, 5)
        out = g.cmd("sleep 1 & wait $!; echo W:$?", timeout=6, expect=r"W:\d+")
        check("W:0" in out, f"wait: {out!r}")
        out = g.cmd("false & wait $!; echo W:$?", timeout=6, expect=r"W:\d+")
        check("W:1" in out, f"wait status: {out!r}")
        out = g.cmd("kill 31999; kill -FOO 1; kill %99", timeout=5)
        check("no such process" in out and "unknown signal" in out and "no such job" in out, f"kill errors: {out!r}")
        out = g.cmd("ps -p", timeout=5)
        check(not re.search(r"(?m)^\s*\d+\s+\d+\s+(run|stop|exit|zombie|unresp)\b", out),
              f"processes left over: {out!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return "&, jobs, ps -p, ps PID column, logs, kill, wait"


@test("leak", "proc")
def proc_leak(ctx):
    """120 jobs started and killed: heap, threads and processes return to where they were."""
    _need_jobs(ctx)
    g = shell_session(ctx, "proc-leak")
    try:
        def batch(n):
            ids = list(range(1, n + 1))
            g.cmd(" ".join(["sleep 30 &"] * n), timeout=8, expect=rf"\[{ids[-1]}\] \d+")
            g.cmd("kill " + " ".join(f"%{i}" for i in ids[::2]) +
                  "; kill -KILL " + " ".join(f"%{i}" for i in ids[1::2]), timeout=5)
            g.cmd("wait", timeout=8)

        for _ in range(2):          # warm-up: the logs of ended jobs (8 kept, 16 KiB each) fill up
            batch(10)
        for k in range(12):         # and the shell history (50 distinct lines, one allocation each)
            g.serial("".join(f"true {k * 5 + i}\n" for i in range(5)))
            g.wait_quiet(0.3, 5)
        threads0 = len(_proc_threads(g))
        used0 = _heap_used(g)
        for _ in range(10):
            batch(10)
        time.sleep(0.5)
        used1 = _heap_used(g)
        threads1 = len(_proc_threads(g))
        out = g.cmd("ps -p", timeout=5)
        j = _jobs(g)
        check(not j, f"jobs not all killed: {j}")
        check(not re.search(r"(?m)^\s*\d+\s+\d+\s+\w+\s+\d", out), f"processes left over: {out!r}")
        check(threads0 == 0 and threads1 == 0, f"threads of processes left: {threads0} -> {threads1}")
        check(used1[0] - used0[0] < 8 and used1[1] - used0[1] < 20,
              f"heap grew over 100 jobs: {used0[0]} -> {used1[0]} KiB, live allocations {used0[1]} -> {used1[1]}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return (f"100 jobs: heap {used0[0]} -> {used1[0]} KiB, live allocations {used0[1]} -> {used1[1]}, "
            "no process threads left")


@test("idle", "proc")
def proc_idle(ctx):
    """A job blocked in `sleep` costs no wakeups: its own timer wakeups stay 0 and the system rate is unchanged."""
    _need_jobs(ctx)
    g = shell_session(ctx, "proc-idle")

    def rate(seconds):
        def sample():
            out = g.cmd("power", timeout=5)
            m = re.search(r"wakeups\s+(\d+) timer IRQs", out)
            if not m:
                raise Skip(f"`power` prints no wakeup count: {out[-200:]!r}")
            return int(m.group(1)), time.time()
        a, ta = sample()
        time.sleep(seconds)
        b, tb = sample()
        return (b - a) / (tb - ta)

    try:
        time.sleep(1.0)
        base = rate(3)
        out = g.cmd("sleep 1000 &", expect=r"\[1\] (\d+)")
        pid = int(re.search(r"\[1\] (\d+)", out).group(1))
        with_job = rate(3)
        out = g.cmd("ps -p", timeout=5)
        m = re.search(rf"(?m)^\s*{pid}\s+\d+\s+run\s+1\s+\d+\s+([\d.]+)\s", out)
        check(m, f"ps -p does not list the job: {out!r}")
        check(float(m.group(1)) == 0.0, f"blocked job has timer wakeups: {m.group(0)!r}")
        check(with_job <= base * 1.1 + 2, f"wakeups/s {base:.1f} -> {with_job:.1f} with an idle job")
    finally:
        g.stop()
    return f"timer wakeups/s {base:.1f} without, {with_job:.1f} with an idle job"


@test("ssh-detach", "proc", slow=True)
def proc_ssh_detach(ctx):
    """A job started with nohup from an SSH session keeps running after it closes; logs shows its output."""
    _need_jobs(ctx)
    ctx.require_symbols("cz_ssh_connect", "cz_sshd_start", what="ssh client/server")
    ssh = ctx.require_cmd("ssh")
    if not ctx.info.has_cmd("top"):
        raise Skip("no top command")
    g = _net_session(ctx, "proc-ssh", sd=ctx.sd_image("proc-ssh", settings=["ssh.enabled=1",
                                                                          "ssh.password=cardputer"]))
    try:
        time.sleep(1.0)
        m0 = g.mark()
        g.serial(f'{ssh} tester@127.0.0.1 "nohup top -b -n 8 -d 0.5 &"\n')
        for _ in range(3):
            m = g.wait(r"\(yes/no[^)]*\)\??|[Pp]assword:|refused|failed|error", 10, start=m0)
            check(m and m.group(0)[0] in "(Pp", f"no login over SSH: {g.log[-400:]!r}")
            m0 = m.end()
            g.serial("yes\n" if m.group(0)[0] == "(" else "cardputer\n")
            if m.group(0)[0] != "(":
                break
        time.sleep(2)                        # the ssh client has returned: the session is closed
        g.wait_quiet(1.0, 8)

        def top():
            m = re.search(r"(?m)^\s*(\d+)\s+\d+\s+run\s.*\bnohup\s*$", g.cmd("ps -p", timeout=5))
            return m and int(m.group(1))
        pid = top()
        check(pid, f"job did not survive the SSH session: {g.log[-400:]!r}")
        deadline = time.time() + 10
        while time.time() < deadline and top():
            time.sleep(0.5)
        check(not top(), "top did not end")
        out = g.cmd(f"logs {pid}", timeout=5)
        frames = len(re.findall(r"top - up", out))
        check(frames == 8, f"expected 8 top frames in the job's log, got {frames}: {out[-300:]!r}")
    finally:
        g.stop()
    return "job outlived its SSH session and logged 8 frames"
