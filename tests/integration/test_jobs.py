"""Job control of the shell (&, Ctrl+Z, jobs, fg, bg, kill, wait), sessions that end with jobs running,
and copy and paste in the Terminal app (keys, mouse on the HDMI desktop)."""
import os
import re
import shutil
import subprocess
import time

from czlib import test, check, Skip, image_diff, strip_ansi
from test_shell import shell_session

CTRL_C, CTRL_D, CTRL_Z = "\x03", "\x04", "\x1a"


def _need_jobs(ctx):
    ctx.require_symbols("cz_shell_suspend", what="job control")


def _threads(g):
    """Names of the shell job threads (without the `ps` that lists them)."""
    return [n for n in re.findall(r"(?m)^\s*\d+ (sh:\S+)", g.cmd("ps")) if n != "sh:ps"]


@test("control", "jobs")
def jobs_control(ctx):
    """&, $!, jobs, Ctrl+Z, bg, fg, Ctrl+C, kill, wait, disown; lists and pipelines are one job."""
    _need_jobs(ctx)
    g = shell_session(ctx, "jobs-control", sd=ctx.sd_image("jobs"))
    try:
        out = g.cmd("sleep 30 &", expect=r"\[1\] \d+")
        pid = re.search(r"\[1\] (\d+)", out).group(1)
        check(re.search(rf"(?m)^{pid}$", g.cmd("echo $!")), "$! is not the job's number")
        check(re.search(r"\[1\]\+ Running +sleep 30 &", g.cmd("jobs")), "jobs does not list it")
        # Ctrl+Z on a second one; the first keeps running
        g.serial("sleep 31\n")
        time.sleep(0.5)
        out = g.cmd(CTRL_Z, expect=r"\[2\]\+ Stopped +sleep 31")
        out = g.cmd("echo st $?; jobs")
        check("st 148" in out and re.search(r"\[1\]- Running", out) and re.search(r"\[2\]\+ Stopped", out),
              f"after Ctrl+Z: {out!r}")
        g.cmd("bg", expect=r"\[2\]\+ sleep 31 &")
        g.serial("fg %1\n")
        time.sleep(0.5)
        g.serial(CTRL_C)
        time.sleep(0.4)
        out = g.cmd("echo st $?; jobs")
        check("st 130" in out and "[1]" not in out and "[2]" in out, f"Ctrl+C after fg %1: {out!r}")
        g.cmd("kill %2", quiet_s=0.8)
        out = g.cmd("")
        check("Terminated sleep 31" in g.log, f"no completion message for the killed job: {out!r}")
        # a list and a pipeline are one job; its output comes above the line being edited
        m0 = g.mark()
        g.serial("sleep 1 && echo later | cat &\n")
        time.sleep(0.4)
        g.serial("echo typ")
        check(g.wait(r"later", 4, start=m0 + 30), "no output of the background list")
        time.sleep(0.4)
        g.serial("ed\n")
        check(g.wait(r"(?m)^typed$", 3, start=m0), f"the edited line was damaged: {g.since(m0)!r}")
        out = strip_ansi(g.since(m0))
        check(re.search(r"\$ echo typ\s*\n?later|later\n", out), f"output not on its own line: {out!r}")
        check(re.search(r"\[1\]\+ Done +sleep 1 && echo later \| cat", out), f"no Done message: {out!r}")
        # wait: all, one with its status, Ctrl+C
        out = g.cmd("sleep 1 & sleep 1 & wait; echo all $?", expect=r"(?m)^all 0")
        out = g.cmd("false & wait $!; echo one $?", expect=r"(?m)^one 1")
        g.serial("sleep 20 &\n")
        g.serial("wait\n")
        time.sleep(0.5)
        g.serial(CTRL_C)
        out = g.cmd("echo st $?")
        check("st 130" in out, f"Ctrl+C does not end wait: {out!r}")
        g.cmd("kill %1")
        # a job's variables and directory: kept from a foreground list, not from a background one
        out = g.cmd("cd /sd/music && X=7; sleep 0; pwd; echo x$X")
        check("/sd/music\n" in out and "x7" in out, f"a foreground command lost cd / X=: {out!r}")
        out = g.cmd("cd / & wait; pwd; cd /sd")
        check(re.search(r"(?m)^/sd/music$", out), f"cd in the background moved the session: {out!r}")
        # errors
        for line, want in (("fg %9", "no such job"), ("ls &> /sd/x", "&>"), ("&", "syntax error"),
                           ("kill 999", "no such")):
            out = g.cmd(line)
            check(want in out, f"`{line}`: {out!r}")
        check("a&b" in g.cmd("echo 'a&b'"), "quoted &")
        check(not _threads(g), f"threads left over: {_threads(g)}")
    finally:
        g.stop()
    return "&, $!, jobs, ^Z, bg, fg, ^C, kill, wait, output above the prompt"


@test("input", "jobs")
def jobs_input(ctx):
    """Only the foreground job reads the keyboard: `edit` and `top` stop with Ctrl+Z and come back; a
    background job that wants input stops, with fg it gets it."""
    _need_jobs(ctx)
    g = shell_session(ctx, "jobs-input", sd=ctx.sd_image("jobs-input"))
    try:
        g.serial("edit /sd/note.txt\n")
        time.sleep(0.6)
        g.serial("first line\n")
        time.sleep(0.4)
        g.cmd(CTRL_Z, expect=r"Stopped +edit /sd/note.txt")
        check("alive" in g.cmd("echo alive"), "no prompt after stopping edit")
        g.serial("fg\n")
        time.sleep(0.6)
        g.serial("second")
        g.serial("\x13")                       # Ctrl+S
        time.sleep(0.5)
        g.serial("\x11")                       # Ctrl+Q
        time.sleep(0.5)
        out = g.cmd("cat /sd/note.txt")
        check("first line\nsecond" in out, f"the text of a stopped edit is gone: {out!r}")
        m0 = g.mark()
        g.serial("top &\n")
        check(g.wait(r"Stopped[^\n]*top", 4, start=m0), f"top & does not stop: {g.since(m0)[-300:]!r}")
        g.serial("fg\n")
        time.sleep(1.2)
        g.serial("q")
        time.sleep(0.5)
        out = g.cmd("jobs; echo ok")
        check("top" not in out.replace("jobs; echo ok", "") and "ok" in out, f"top after fg, q: {out!r}")
        # `exit` with jobs asks once; the console's next session has none
        g.cmd("sleep 40 &")
        out = g.cmd("exit")
        check("There are jobs" in out, f"exit with jobs: {out!r}")
        g.cmd("exit", quiet_s=1.0)
        out = g.cmd("jobs")
        check("sleep 40" not in out and not _threads(g), f"a job outlived its session: {out!r}")
    finally:
        g.stop()
    return "edit and top suspended and resumed, exit warns and ends the jobs"


@test("ssh-close", "jobs", slow=True)
def jobs_ssh_close(ctx):
    """SSH sessions closed with jobs running (exit, a killed client): the jobs end, nothing faults, a
    nohup job goes on."""
    import test_net
    _need_jobs(ctx)
    test_net._need_net(ctx)
    if not shutil.which("ssh") or not shutil.which("ssh-keygen"):
        raise Skip("host has no OpenSSH client")
    kdir = ctx.artifact("ssh-jobs")
    os.makedirs(kdir, exist_ok=True)
    key = os.path.join(kdir, "id_ed25519")
    if not os.path.exists(key):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "cz-itest", "-f", key], check=True)
    sd = ctx.sd_image("ssh-jobs", authorized_keys=key + ".pub", settings=["ssh.enabled=1"])
    g = test_net._net_session(ctx, "jobs-ssh", sd=sd)
    port = test_net._ssh_port(ctx, g)
    args = ["ssh", "-tt", "-p", str(port), "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
            "-o", "LogLevel=ERROR", "-i", key, "-o", "BatchMode=yes", "cardputer@127.0.0.1"]

    def session(lines, how):
        p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        time.sleep(2.0)
        for x in lines:
            p.stdin.write(x.encode())
            p.stdin.flush()
            time.sleep(0.5)
        if how == "kill":
            p.kill()
        try:
            out, _ = p.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            p.kill()
            out, _ = p.communicate()
            raise AssertionError(f"the session did not close: {out[-400:]!r}")
        return strip_ansi(out.decode("utf-8", "replace")).replace("\r", "")

    try:
        check(test_net._wait_ip(ctx, g), "no DHCP lease")
        t0 = time.time()
        while time.time() - t0 < 10 and not test_net._port_open(port):
            time.sleep(0.5)
        out = session(["sleep 50 &\r", "sleep 51\r", CTRL_Z, "jobs\r", "exit\r", "exit\r"], "exit")
        check(re.search(r"\[1\]- Running +sleep 50", out) and re.search(r"\[2\]\+ Stopped +sleep 51", out),
              f"jobs over ssh: {out!r}")
        time.sleep(1.0)
        check(not _threads(g), f"jobs left after exit: {_threads(g)}")
        # a client that disappears: one job prints all the time, one is stopped, one in the foreground
        session(["nohup sleep 6 && echo gone && echo x > /sd/nohup.txt &\r", "yes &\r" if ctx.info.has_cmd("yes") else "top &\r",
                 "sleep 52\r", CTRL_Z, "sleep 53\r"], "kill")
        time.sleep(2.0)
        left = _threads(g)
        check(len(left) <= 1, f"jobs left after the connection was lost: {left}")
        check(not g.faulted(), f"fault: {g.faulted()}")
        # a remote command waits for its jobs, as before there is no prompt
        r = subprocess.run([a for a in args if a != "-tt"] + ["sleep 1 && echo bg & echo fg; wait"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
        check("fg" in r.stdout and "bg" in r.stdout, f"ssh host 'cmd & cmd': {r.stdout!r}")
        time.sleep(4)
        check(not _threads(g), f"threads at the end: {_threads(g)}")
        check("x" in g.cmd("cat /sd/nohup.txt").splitlines(), "the nohup job did not go on")
    finally:
        g.stop()
    return "exit and a killed client end the jobs; exec runs them to the end"


@test("terminal-close", "jobs")
def jobs_terminal_close(ctx):
    """The Terminal app closed (exit, and the app stopped) with jobs that run and print."""
    _need_jobs(ctx)
    g = shell_session(ctx, "jobs-terminal", sd=ctx.sd_image("jobs-term"))
    try:
        for how in ("exit", "quit"):
            m0 = g.mark()
            g.cmd("app terminal", expect=r"ui: app terminal started")
            time.sleep(1.0)
            for line in ("sleep 60 &", "sleep 61"):
                g.type(line)
                g.key("ENTER")
                time.sleep(0.6)
            g.key("z", "ctrl")
            time.sleep(0.5)
            g.type("jobs")
            g.key("ENTER")
            time.sleep(0.5)
            shot = ctx.artifact("jobs-terminal.png")
            g.shot(shot)
            check(len(_threads(g)) == 2, f"expected two jobs: {_threads(g)}")
            if how == "exit":
                for _ in range(2):
                    g.type("exit")
                    g.key("ENTER")
                    time.sleep(0.5)
            else:
                g.cmd("app quit terminal")
            check(g.wait(r"ui: app terminal exited", 5, start=m0), f"the Terminal app does not end ({how})")
            time.sleep(1.0)
            check(not _threads(g), f"jobs left after the app ended ({how}): {_threads(g)}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "both jobs end with the app"


def _chord(g, *keys):
    """Raw key matrix positions pressed together (through the real keymap and layers)."""
    for r, c in keys:
        g.emu.push_event(1, 1, row=r, col=c)
        time.sleep(0.05)
    for r, c in reversed(keys):
        g.emu.push_event(1, 0, row=r, col=c)
        time.sleep(0.05)


CTRL, SHIFT, FN = (3, 0), (4, 1), (4, 2)
KEY_Y, KEY_C, KEY_V, KEY_F, KEY_L, KEY_ENTER = (1, 5), (3, 4), (3, 5), (2, 3), (2, 8), (2, 9)


def _clip(g):
    out = g.cmd("clip")
    return out[out.index("clip\n") + 5:].rsplit("\n", 1)[0]


@test("copy-keys", "jobs")
def term_copy_keys(ctx):
    """Copy mode and paste in the Terminal app with the keyboard."""
    _need_jobs(ctx)
    g = shell_session(ctx, "term-copy", sd=ctx.sd_image("term-copy"))
    try:
        g.cmd("echo -n /sd/music/one.mp3 > /sd/word.txt")
        g.cmd("app terminal", expect=r"ui: app terminal started")
        time.sleep(1.0)
        g.type("echo /sd/music/one.mp3 two")
        g.key("ENTER")
        time.sleep(0.6)
        g.shot(ctx.artifact("term-plain.png"))
        g.key("c", "ctrl+shift")
        time.sleep(0.3)
        g.shot(ctx.artifact("term-copy-start.png"))
        # up to the output line, its first word
        g.key("f")
        g.key("HOME", "fn")
        g.key("w")
        time.sleep(0.3)
        sel = ctx.artifact("term-copy-word.png")
        g.shot(sel)
        g.key("ENTER")
        time.sleep(0.3)
        g.shot(ctx.artifact("term-copied.png"))
        got = _clip(g)
        check(got == "/sd/music/one.mp3", f"copied {got!r}")
        check(image_diff(ctx.artifact("term-plain.png"), sel) > 0.01, "copy mode is not visible")
        # Shift + arrows: from the cursor, no copy mode to start first
        g.type("echo abc")
        for _ in range(3):
            g.key("LEFT", "shift+fn")
        time.sleep(0.3)
        g.shot(ctx.artifact("term-shift-select.png"))
        g.key("ENTER")
        time.sleep(0.3)
        got = _clip(g)
        check(got == "abc", f"Shift + Left copied {got!r}")
        g.key("c", "ctrl")
        time.sleep(0.3)
        g.cmd("clip < /sd/word.txt")
        # paste on the command line (one line: no question)
        g.type("echo > ")
        g.key("v", "fn")
        g.type(".txt")
        time.sleep(0.4)
        g.shot(ctx.artifact("term-pasted.png"))
        g.key("ENTER")
        time.sleep(0.5)
        check("one.mp3.txt" in g.cmd("ls /sd/music"), "the pasted command did not run")
        # several lines: a question first
        g.cmd("echo echo A1 > /sd/p; echo echo B2 >> /sd/p; clip < /sd/p")
        g.key("v", "ctrl+shift")
        time.sleep(0.6)
        g.shot(ctx.artifact("term-paste-question.png"))
        g.key("ESC")
        time.sleep(0.4)
        g.key("v", "ctrl+shift")
        time.sleep(0.5)
        g.key("ENTER")
        time.sleep(1.5)
        g.shot(ctx.artifact("term-paste-lines.png"))
        g.key("y", "fn")
        g.key("a")
        g.key("ENTER")
        time.sleep(0.3)
        got = _clip(g)
        check(len(re.findall(r"(?m)^A1$", got)) == 1 and len(re.findall(r"(?m)^B2$", got)) == 1,
              f"pasted lines ran not exactly once: {got!r}")
        # the same with raw key positions of the built-in keyboard
        g.type("clear; echo raw keys")
        g.key("ENTER")
        time.sleep(0.5)
        for start in ((FN, KEY_Y), (CTRL, SHIFT, KEY_C)):
            g.cmd("clip -c")
            _chord(g, *start)
            for k in (KEY_F, KEY_L, KEY_ENTER):          # F = up, whole line, copy
                _chord(g, k)
            time.sleep(0.3)
            check(_clip(g) == "raw keys", f"raw keys: copied {_clip(g)!r}")
        g.type("echo > /sd/raw-")
        g.cmd("echo -n v1 | clip")
        _chord(g, FN, KEY_V)
        _chord(g, CTRL, SHIFT, KEY_V)
        g.key("ENTER")
        time.sleep(0.5)
        check("raw-v1v1" in g.cmd("ls /sd"), "pasting with Fn+V, Ctrl+Shift+V (raw keys)")
        # `edit`: cut with Ctrl+K, paste with Ctrl+V
        g.serial("clip < /sd/p; edit /sd/q\n")
        time.sleep(0.6)
        g.serial("\x16")
        time.sleep(0.3)
        g.serial("\x13")
        time.sleep(0.4)
        g.serial("\x11")
        time.sleep(0.4)
        out = g.cmd("cat /sd/q")
        check("echo A1\necho B2" in out, f"Ctrl+V in edit: {out!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "word copied, pasted; several lines ask first; edit"


@test("copy-ssh", "jobs", slow=True)
def term_copy_ssh(ctx):
    """The SSH client app (into the guest's own server): copy mode, a long paste, OSC 52 only when the
    setting allows it, Ctrl+Z reaches the remote shell."""
    import test_net
    _need_jobs(ctx)
    test_net._need_net(ctx)
    long = "".join(f"{i:05d} the quick brown fox jumps\n" for i in range(700))
    files = []
    for name, data in (("long.src", long), ("osc52.bin", "\x1b]52;c;cGxhbnRlZA==\x07")):      # "planted"
        files.append((ctx.artifact(name), name))
        with open(files[-1][0], "w") as f:
            f.write(data)
    g = test_net._net_session(ctx, "term-ssh", sd=ctx.sd_image("term-ssh", extra=files, settings=[
        "ssh.enabled=1", "ssh.password=cardputer", "ssh.client.0.host=127.0.0.1", "ssh.client.0.user=tester"]))
    try:
        for allowed in (0, 1):
            g.cmd(f"cfg set term.osc52 {allowed}; clip -c")
            g.cmd("app ssh", expect=r"ui: app ssh started")
            time.sleep(1.0)
            g.key("DOWN")
            g.key("ENTER")                     # the saved host
            time.sleep(0.5)
            g.key("ENTER")                     # Connect
            time.sleep(1.5)
            if not allowed:
                g.shot(ctx.artifact("ssh-hostkey.png"))
                g.key("ENTER")                 # the new host key
                time.sleep(1.0)
            g.type("cardputer")
            g.key("ENTER")
            time.sleep(2.0)
            g.type("echo remote.txt")
            g.key("ENTER")
            time.sleep(0.5)
            if not allowed:
                g.type("sleep 70")
                g.key("ENTER")
                time.sleep(0.5)
                g.key("z", "ctrl")
                time.sleep(0.5)
                g.shot(ctx.artifact("ssh-stopped.png"))
                check(any("sleep" in t for t in _threads(g)), "no job on the remote side")
                g.type("clear; echo remote.txt")
                g.key("ENTER")
                time.sleep(0.5)
                g.key("y", "fn")
                g.key("f")
                g.key("HOME", "fn")
                g.key("w")
                g.shot(ctx.artifact("ssh-copy.png"))
                g.key("ENTER")
                time.sleep(0.3)
                check(_clip(g) == "remote.txt", f"copied {_clip(g)!r}")
                # 22 KB into `edit` on the remote side: nothing may be lost
                g.cmd("clip < /sd/long.src")
                g.type("edit /sd/long.txt")
                g.key("ENTER")
                time.sleep(0.8)
                g.key("v", "fn")
                time.sleep(0.5)
                g.key("ENTER")                 # "Paste?"
                time.sleep(6)
                g.shot(ctx.artifact("ssh-long-paste.png"))
                g.key("s", "ctrl")
                time.sleep(0.5)
                g.key("q", "ctrl")
                time.sleep(0.5)
                got = g.cmd("cat /sd/long.txt", timeout=20)
                check(long in got, f"a long paste arrived damaged ({len(got)} of {len(long)} bytes): {got[-200:]!r}")
                g.cmd("clip -c")
            g.type("cat /sd/osc52.bin")
            g.key("ENTER")
            time.sleep(0.6)
            got = _clip(g)
            check(("planted" in got) == bool(allowed), f"term.osc52={allowed}: clipboard {got!r}")
            check(not g.faulted(), f"fault: {g.faulted()}")
            g.cmd("app quit ssh")
            time.sleep(1.5)
            check(not _threads(g), f"jobs left after the app ended: {_threads(g)}")
    finally:
        g.stop()
    return "copy mode, OSC 52 off by default"


@test("copy-mouse", "jobs")
def term_copy_mouse(ctx):
    """On the HDMI desktop: drag, double click and middle click in the Terminal window."""
    _need_jobs(ctx)
    ctx.require_symbols("wm_start", what="HDMI desktop")
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    g = shell_session(ctx, "term-mouse", sd=ctx.sd_image("term-mouse"),
                      extra={"hdmi": "1920x1080", "mouse": "tablet"})
    try:
        g.cmd("app terminal", expect=r"ui: app terminal started")
        time.sleep(1.5)
        g.type("clear")
        g.key("ENTER")
        time.sleep(0.5)
        g.type("echo alpha /tmp/beta.txt gamma")
        g.key("ENTER")
        time.sleep(0.6)
        m = re.search(r"(?m)^\* terminal\s.* client (\d+),(\d+)", g.cmd("wm"))
        check(m, f"no terminal window: {g.cmd('wm')!r}")

        # 6x8 cells, or 7x16 in kernels with Japanese input (CZ_IME_SKK); the grid is centred in 320x158
        cw, ch = (7, 16) if ctx.info.has("cz_term_create_text") else (6, 8)
        x0, y0 = 320 % cw // 2, (170 - 12) % ch // 2

        def at(col, row):                    # the middle of a cell at scale 2, in HDMI pixels
            g.mouse(f"at {int(m.group(1)) + 2 * (x0 + col * cw) + cw} {int(m.group(2)) + 2 * (y0 + row * ch) + ch}")
            time.sleep(0.1)

        def expect(want, what):
            time.sleep(0.3)
            got = _clip(g)
            check(got == want, f"{what}: copied {got!r}, not {want!r}")

        at(0, 1)
        g.mouse("down")
        at(3, 1)
        at(8, 1)
        g.hshot(ctx.artifact("desktop-term-drag.png"), 1.0)
        g.mouse("up")
        expect("alpha /tm", "drag")
        time.sleep(0.5)
        at(10, 1)
        g.mouse("dclick")
        g.hshot(ctx.artifact("desktop-term-word.png"), 1.0)
        expect("/tmp/beta.txt", "double click")
        g.type("echo x")
        g.mouse("click middle")
        time.sleep(0.3)
        g.key("ENTER")
        time.sleep(0.4)
        at(0, 3)
        g.mouse("dclick")
        expect("x/tmp/beta.txt", "middle click")
        g.type("seq 100" if ctx.info.has_cmd("seq") else "help")
        g.key("ENTER")
        time.sleep(0.8)
        g.mouse("wheel 3")
        time.sleep(0.4)
        g.hshot(ctx.artifact("desktop-term-wheel.png"), 1.0)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "drag, double click, middle click, wheel"
