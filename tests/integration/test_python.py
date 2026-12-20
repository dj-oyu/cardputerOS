"""Python (MicroPython port, lib/python): the `python` shell command, its REPL,
scripts, files, os/sys/time, the raw REPL used by tools (pyboard.py / mpremote).

The language itself is covered by MicroPython's own test suite:
`python3 tools/micropython.py test` runs it in QEMU against the pinned release."""
import re

from czlib import test, check, Fail, strip_ansi
from test_shell import shell_session

PROMPT = r"(?m)^>>> $"


def need_python(ctx):
    ctx.require_cmd("python")


def sh(g, line, timeout=15):
    """Run a shell command line; returns (output after the echo of the line, exit status)."""
    m0 = g.mark()
    g.serial(f"{line}; echo @@RC$?@@\n")
    mt = g.wait(r"@@RC(\d+)@@\n", timeout, start=m0)
    if not mt:
        raise Fail(f"`{line}` did not finish in {timeout} s: {strip_ansi(g.since(m0))[-600:]!r}"
                   + g._fault_note())
    text = strip_ansi(g.since(m0))
    # the line editor echoes the command (possibly redrawn): output starts after the last echo
    i = text.rfind("@@RC$?@@")
    body = text[i + len("@@RC$?@@"):] if i >= 0 else text
    body = body[:body.rfind("@@RC")]
    return body.strip("\n"), int(mt.group(1))


class Repl:
    """Interactive `python` session on the serial console."""

    def __init__(self, g, args=""):
        self.g = g
        m0 = g.mark()
        g.serial(f"python {args}\n".replace("  ", " "))
        if not g.wait(PROMPT, 15, start=m0):
            raise Fail(f"no >>> prompt: {strip_ansi(g.since(m0))[-400:]!r}" + g._fault_note())
        self.banner = strip_ansi(g.since(m0))

    def __call__(self, line, timeout=15, prompt=PROMPT):
        """Send one line (or a block ending with an empty line); return what it printed."""
        g = self.g
        m0 = g.mark()
        g.serial(line + "\n")
        if not g.wait(prompt, timeout, start=m0 + len(line)):
            raise Fail(f"REPL: `{line[:60]}` gave no prompt: {strip_ansi(g.since(m0))[-500:]!r}"
                       + g._fault_note())
        out = strip_ansi(g.since(m0))
        # drop the echoed input lines and the trailing prompt
        lines = out.split("\n")
        n_in = line.count("\n") + 1
        return "\n".join(lines[n_in:-1]).strip("\n")

    def block(self, code, timeout=15):
        """Run a multi-line block through paste mode (Ctrl+E ... Ctrl+D: no auto-indent)."""
        g = self.g
        m0 = g.mark()
        g.serial("\x05")
        if not g.wait(r"(?m)^=== $", 5, start=m0):
            raise Fail(f"no paste mode: {strip_ansi(g.since(m0))[-300:]!r}")
        m1 = g.mark()
        g.serial(code.rstrip("\n") + "\n\x04")
        if not g.wait(PROMPT, timeout, start=m1):
            raise Fail(f"paste block gave no prompt: {strip_ansi(g.since(m1))[-500:]!r}" + g._fault_note())
        # the first code line is echoed after the "=== " seen above, the others after their own
        lines = strip_ansi(g.since(m1)).split("\n")[1:-1]
        return "\n".join(x for x in lines if not x.startswith("===")).strip("\n")


@test("command", "python")
def python_command(ctx):
    """`python -c`, exit status, uncaught exceptions, sys/os basics, help text."""
    need_python(ctx)
    g = shell_session(ctx, "python-command", sd=ctx.sd_image("python"))
    try:
        out, rc = sh(g, 'python -c "print(6*7, 2**100, 1/4)"')
        check(rc == 0 and "42 1267650600228229401496703205376 0.25" in out, f"python -c: rc={rc} {out!r}")
        out, rc = sh(g, 'python -c "import sys; sys.exit(3)"')
        check(rc == 3, f"sys.exit(3) -> exit status {rc} ({out!r})")
        out, rc = sh(g, "python -c \"raise ValueError('boom')\"")
        check(rc == 1 and "ValueError: boom" in out and "Traceback" in out,
              f"uncaught exception: rc={rc} {out!r}")
        out, rc = sh(g, 'python -c "import sys; print(sys.platform, sys.implementation.name, sys.version_info[0])"')
        check(rc == 0 and "cardputer micropython 3" in out, f"sys: {out!r}")
        out, rc = sh(g, "python -h")
        check(rc == 0 and re.search(r"-c CODE|-m MOD", out), f"python -h: {out!r}")
        out, rc = sh(g, "python /sd/no/such/file.py")
        check(rc != 0 and re.search(r"ENOENT|No such|can't open", out), f"missing script: rc={rc} {out!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
        return "python -c, exit status, tracebacks"
    finally:
        g.stop()


@test("repl", "python")
def python_repl(ctx):
    """Interactive REPL: expressions, blocks, Ctrl+C (KeyboardInterrupt), errors, Ctrl+D exits."""
    need_python(ctx)
    g = shell_session(ctx, "python-repl", sd=ctx.sd_image("python"))
    try:
        r = Repl(g)
        check("MicroPython" in r.banner and "Cardputer" in r.banner, f"banner: {r.banner!r}")
        check(r("1 + 2") == "3", "1 + 2")
        r.block("def fib(n):\n    return n if n < 2 else fib(n - 1) + fib(n - 2)\n")
        check(r("fib(20)") == "6765", "def / call")
        out = r("[x * x for x in range(5)]")
        check(out == "[0, 1, 4, 9, 16]", f"list comprehension: {out!r}")
        out = r("1/0")
        check("ZeroDivisionError" in out, f"exception in REPL: {out!r}")
        # Ctrl+C stops a busy loop
        m0 = g.mark()
        g.serial("while True: pass\n\n")
        g.wait_quiet(0.8, 3)
        g.serial("\x03")
        check(g.wait(r"KeyboardInterrupt", 10, start=m0) and g.wait(PROMPT, 5, start=m0),
              f"Ctrl+C did not interrupt: {strip_ansi(g.since(m0))[-300:]!r}")
        # Ctrl+C during time.sleep
        m0 = g.mark()
        g.serial("import time\n")
        g.wait(PROMPT, 5, start=m0)
        m0 = g.mark()
        g.serial("time.sleep(60)\n")
        g.wait_quiet(0.5, 2)
        g.serial("\x03")
        check(g.wait(r"KeyboardInterrupt", 5, start=m0), "Ctrl+C did not interrupt time.sleep()")
        g.wait(PROMPT, 5, start=m0)
        # ... also after other keys were typed during the sleep (they are read, not left waiting)
        m0 = g.mark()
        g.serial("time.sleep(60)\n")
        g.wait_quiet(0.5, 2)
        g.serial("abc")
        g.wait_quiet(0.5, 2)
        g.serial("\x03")
        check(g.wait(r"KeyboardInterrupt", 5, start=m0), "Ctrl+C after type-ahead did not interrupt time.sleep()")
        g.wait(PROMPT, 5, start=m0)
        # Ctrl+C while input() waits
        m0 = g.mark()
        g.serial("input('? ')\n")
        g.wait_quiet(0.5, 2)
        g.serial("\x03")
        check(g.wait(r"KeyboardInterrupt", 5, start=m0), "Ctrl+C did not interrupt input()")
        g.wait(PROMPT, 5, start=m0)
        # deep recursion is an exception, not a crash
        r.block("def deep(n):\n    return deep(n + 1)\n")
        out = r("deep(0)", timeout=30)
        check("RecursionError" in out or "maximum recursion depth" in out, f"recursion: {out!r}")
        # Ctrl+D at the prompt leaves python, back to the shell
        m0 = g.mark()
        g.serial("\x04")
        check(g.wait(r"\$ ", 5, start=m0), "Ctrl+D did not leave the REPL")
        out, rc = sh(g, "echo still-here")
        check("still-here" in out, "shell after python")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
        return "REPL, Ctrl+C (loop, sleep, sleep after type-ahead, input()), recursion limit, Ctrl+D"
    finally:
        g.stop()


SCRIPT = (
    "import sys, os\\n"
    "import helper\\n"
    "print('argv', sys.argv[1:])\\n"
    "print('helper', helper.twice(21))\\n"
    "print('name', __name__)\\n"
)


@test("files", "python")
def python_files(ctx):
    """Scripts with arguments, imports next to the script, -m, files on /sd and /tmp, os.*"""
    need_python(ctx)
    g = shell_session(ctx, "python-files", sd=ctx.sd_image("python"))
    try:
        r = Repl(g)
        r("import os")
        r("os.mkdir('/sd/pyt')")
        # MicroPython has no reference counting: a file is written out when closed
        r.block("def put(path, text):\n    with open(path, 'w') as f:\n        f.write(text)\n")
        r(f'put("/sd/pyt/main.py", "{SCRIPT}")')
        r("put('/sd/pyt/helper.py', 'def twice(x):\\n    return 2 * x\\n')")
        r("'lib' in os.listdir('/sd') or os.mkdir('/sd/lib')")
        r("put('/sd/lib/hello.py', 'print(\"hello from\", __name__)\\n')")
        out = r("sorted(os.listdir('/sd/pyt'))")
        check(out == "['helper.py', 'main.py']", f"listdir: {out!r}")
        out = r("os.stat('/sd/pyt/helper.py')[6]")
        check(out == str(len("def twice(x):\n    return 2 * x\n")), f"stat size: {out!r}")
        # binary + text I/O, seek, append, with
        r("f = open('/tmp/b.bin', 'wb'); f.write(bytes(range(256))); f.close()")
        r.block("with open('/tmp/b.bin', 'rb') as f:\n    f.seek(250)\n    d = f.read()\n")
        out = r("list(d)")
        check(out == "[250, 251, 252, 253, 254, 255]", f"seek/read: {out!r}")
        r.block("with open('/tmp/t.txt', 'w') as f:\n    f.write('one\\n')\n")
        r.block("with open('/tmp/t.txt', 'a') as f:\n    print('two', file=f)\n")
        out = r("open('/tmp/t.txt').readlines()")
        check(out == "['one\\n', 'two\\n']", f"append/readlines: {out!r}")
        out = r("os.rename('/tmp/t.txt', '/tmp/u.txt'); 'u.txt' in os.listdir('/tmp')")
        check(out == "True", f"rename: {out!r}")
        out = r("os.remove('/tmp/u.txt'); 'u.txt' in os.listdir('/tmp')")
        check(out == "False", f"remove: {out!r}")
        out = r.block("try:\n    open('/sd/nope.txt')\nexcept OSError as e:\n    print('errno', e.errno)\n")
        check(out == "errno 2", f"ENOENT: {out!r}")
        out = r("os.chdir('/sd/pyt'); os.getcwd()")
        check(out == "'/sd/pyt'", f"chdir/getcwd: {out!r}")
        out = r("open('helper.py').read().count('twice')")
        check(out == "1", f"relative open after chdir: {out!r}")
        out = r("os.system('echo from-shell')")
        check("from-shell" in out and out.rstrip().endswith("0"), f"os.system: {out!r}")
        m0 = g.mark()
        g.serial("\x04")
        g.wait(r"\$ ", 5, start=m0)
        # the shell sees the files Python wrote
        out, rc = sh(g, "cat /sd/pyt/helper.py")
        check(rc == 0 and "def twice" in out, f"cat: {out!r}")
        out, rc = sh(g, "python /sd/pyt/main.py a 'b c' 3")
        check(rc == 0, f"script rc={rc}: {out!r}")
        check("argv ['a', 'b c', '3']" in out and "helper 42" in out and "name __main__" in out,
              f"script output: {out!r}")
        out, rc = sh(g, "python -m hello")
        check(rc == 0 and "hello from __main__" in out, f"python -m: rc={rc} {out!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
        return "scripts + argv, imports, -m, /sd and /tmp file I/O, os.*"
    finally:
        g.stop()


@test("stdlib", "python")
def python_stdlib(ctx):
    """Built-in modules: json, re, hashlib, binascii, random, struct, collections, time, asyncio."""
    need_python(ctx)
    g = shell_session(ctx, "python-stdlib", sd=ctx.sd_image("python"))
    try:
        r = Repl(g)
        out = r("import json, re, hashlib, binascii, random, struct, collections, time, asyncio, math, io")
        check(out == "", f"imports: {out!r}")
        check(r("json.dumps({'a': [1, 2.5, None]})") == "'{\"a\": [1, 2.5, null]}'", "json")
        check(r("re.match(r'(\\d+)-(\\w+)', '12-ab').groups()") == "('12', 'ab')", "re")
        check(r("binascii.hexlify(hashlib.sha256(b'abc').digest())[:16]") == "b'ba7816bf8f01cfea'", "sha256")
        check(r("struct.pack('<HI', 1, 2)") == "b'\\x01\\x00\\x02\\x00\\x00\\x00'", "struct")
        check(r("collections.OrderedDict(a=1)['a']") == "1", "collections")
        out = r("random.seed(1); 0 <= random.random() < 1")
        check(out == "True", f"random: {out!r}")
        out = r("t0 = time.ticks_ms(); time.sleep_ms(50); 45 <= time.ticks_diff(time.ticks_ms(), t0) < 1000")
        check(out == "True", f"sleep_ms/ticks: {out!r}")
        out = r("time.localtime()[0] >= 2024")
        check(out == "True", f"localtime: {out!r}")
        r.block("async def job(n):\n    await asyncio.sleep_ms(10 * n)\n    return n * n\n")
        out = r("asyncio.run(asyncio.gather(job(1), job(2), job(3)))")
        check(out == "[1, 4, 9]", f"asyncio: {out!r}")
        out = r("math.sqrt(2) ** 2 - 2 < 1e-12, int('9' * 40) + 1")
        check(out == "(True, 10000000000000000000000000000000000000000)", f"math/bigint: {out!r}")
        out = r("s = io.StringIO(); print('x', file=s); s.getvalue()")
        check(out == "'x\\n'", f"io.StringIO: {out!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
        return "json re hashlib binascii random struct collections time asyncio math io"
    finally:
        g.stop()


@test("rawrepl", "python")
def python_rawrepl(ctx):
    """Raw REPL (pyboard.py / mpremote protocol): Ctrl+A, run code with Ctrl+D, soft reboot."""
    need_python(ctx)
    g = shell_session(ctx, "python-rawrepl", sd=ctx.sd_image("python"))
    try:
        Repl(g)
        m0 = g.mark()
        g.serial("\r\x03\x03\x01")
        check(g.wait(r"raw REPL; CTRL-B to exit\n>", 5, start=m0),
              f"no raw REPL banner: {g.since(m0)[-200:]!r}")
        m0 = g.mark()
        g.serial("x = 6 * 7\rprint('raw', x)\x04")
        mt = g.wait(r"OK(.*?)\x04(.*?)\x04>", 10, start=m0, flags=re.S)
        check(mt and mt.group(1).strip() == "raw 42" and mt.group(2) == "",
              f"raw exec: {g.since(m0)[-200:]!r}")
        m0 = g.mark()
        g.serial("1/0\x04")
        mt = g.wait(r"OK(.*?)\x04(.*?)\x04>", 10, start=m0, flags=re.S)
        check(mt and "ZeroDivisionError" in mt.group(2), f"raw exec error: {g.since(m0)[-200:]!r}")
        # soft reboot keeps the raw REPL; state is gone afterwards
        m0 = g.mark()
        g.serial("\x04")
        check(g.wait(r"MPY: soft reboot\n.*raw REPL; CTRL-B to exit\n>", 10, start=m0, flags=re.S),
              f"soft reboot: {g.since(m0)[-200:]!r}")
        m0 = g.mark()
        g.serial("print('x' in globals())\x04")
        mt = g.wait(r"OK(.*?)\x04(.*?)\x04>", 10, start=m0, flags=re.S)
        check(mt and mt.group(1).strip() == "False", f"state after soft reboot: {g.since(m0)[-200:]!r}")
        # Ctrl+B: back to the friendly REPL; Ctrl+D leaves python
        m0 = g.mark()
        g.serial("\x02")
        check(g.wait(PROMPT, 5, start=m0), "Ctrl+B did not return to the friendly REPL")
        m0 = g.mark()
        g.serial("\x04")
        check(g.wait(r"\$ ", 5, start=m0), "Ctrl+D did not leave python")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
        return "raw REPL exec, errors, soft reboot, Ctrl+B"
    finally:
        g.stop()


@test("app", "python")
def python_app(ctx):
    """Python launcher app: REPL on the screen, typed on the keyboard; Ctrl+D back to the launcher;
    HOME ends a running program and frees the interpreter (screenshot app-python.png)."""
    import time
    from czlib import Skip, image_diff
    if "python" not in ctx.info.apps:
        raise Skip("no python app")
    from test_ui import _boot_ui, _launcher_jump
    g = _boot_ui(ctx, "python-app", sd=ctx.sd_image("python-app"), net=False)
    try:
        app = _launcher_jump(g, "p")
        check(app == "python", f"typing 'p' + Enter in the launcher opened {app!r}, not python")
        time.sleep(1.5)
        before = ctx.artifact("app-python-start.png")
        g.shot(before)
        g.type("print('#' * 150)\n")        # output big enough to see in a screen diff
        time.sleep(0.8)
        after = ctx.artifact("app-python.png")
        g.shot(after)
        d = image_diff(before, after)
        check(d > 0.01, f"typing in the Python app did not change the screen (diff {d:.1%})")
        # the REPL waiting for a key must not poll: no timer wakeups of the Python thread
        sh(g, "wakeups")
        time.sleep(3.0)
        out, _ = sh(g, "wakeups")
        woken = re.search(r"(?m)^  python\s+(\d+)", out.split("software timer")[0])
        check(not woken or int(woken.group(1)) <= 1,
              f"the Python thread polls while the REPL waits: {woken.group(0) if woken else ''!r}")
        # a second interpreter is refused while the app holds it
        out, rc = sh(g, "python -c 'print(1)'")
        check(rc == 1 and "already running" in out, f"second python: rc={rc} {out!r}")
        m0 = g.mark()
        g.key("d", "ctrl")
        check(g.wait(r"ui: app python exited", 5, start=m0), "Ctrl+D did not close the Python app")
        # again; HOME while a loop runs
        check(_launcher_jump(g, "p") == "python", "Python app did not reopen")
        time.sleep(1.0)
        g.type("while True: pass\n\n")
        time.sleep(0.8)
        m0 = g.mark()
        g.key("ESC", "fn")
        check(g.wait(r"ui: app python exited", 5, start=m0), "HOME did not close the Python app")
        time.sleep(1.0)
        out, rc = sh(g, "python -c 'print(6 * 7)'")
        check(rc == 0 and "42" in out, f"interpreter not released after HOME: rc={rc} {out!r}")
        # HOME while input() waits (it blocks until input, without a timeout)
        check(_launcher_jump(g, "p") == "python", "Python app did not reopen")
        time.sleep(1.0)
        g.type("input('? ')\n")
        time.sleep(0.8)
        m0 = g.mark()
        g.key("ESC", "fn")
        check(g.wait(r"ui: app python exited", 5, start=m0), "HOME did not close the Python app in input()")
        time.sleep(1.0)
        out, rc = sh(g, "python -c 'print(6 * 7)'")
        check(rc == 0 and "42" in out, f"interpreter not released after HOME in input(): rc={rc} {out!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
        return (f"REPL on screen (diff {d:.0%}), idle REPL without polling, Ctrl+D, HOME during a loop "
                "and in input(), interpreter released")
    finally:
        g.stop()


@test("music", "python")
def python_music(ctx):
    """A CPU-bound Python program does not starve other threads: music keeps playing
    (the VM hook yields every ~5 ms)."""
    import time
    from czlib import wav_analysis
    need_python(ctx)
    ctx.require_symbols("cz_player_play_file", what="player")
    play = ctx.require_cmd("play")
    wav = ctx.artifact("audio-python-busy.wav")
    g = shell_session(ctx, "python-music", sd=ctx.sd_image("python-music"), audio=wav)
    try:
        g.cmd(f"{play} /sd/music/03-chiptune.mp3", timeout=8)
        time.sleep(1.0)
        n0, t0 = len(g.emu.audio_frames), time.time()
        out, rc = sh(g, 'python -c "import time; t = time.ticks_ms(); '
                        "exec('while time.ticks_diff(time.ticks_ms(), t) < 3000: sum(range(500))'); "
                        'print(\'busy done\')"', timeout=20)
        n1, t1 = len(g.emu.audio_frames), time.time()
        check(rc == 0 and "busy done" in out, f"busy python: rc={rc} {out!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    secs, wall = (n1 - n0) / 4 / 44100, t1 - t0
    check(secs > 0.85 * wall, f"audio starved while Python ran: {secs:.1f}s of audio in {wall:.1f}s")
    a = wav_analysis(wav)
    return f"{secs:.1f}s of audio in {wall:.1f}s while Python computed ({a['rms_dbfs']:.0f} dBFS)"
