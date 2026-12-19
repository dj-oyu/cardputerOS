"""Serial console shell."""
import os
import re

from czlib import test, check, Skip, Fail

ERR_RX = re.compile(r"unknown command|command not found|not found: |no such command", re.I)

# command line -> regex its output must match (only run when the command exists)
SAFE = [  # (command line, regex the output must match, symbol the command depends on)
    ("help", None, None),
    ("version", r"CardputerOS", None),
    ("uname", r"CardputerOS", None),
    ("uptime", r"\d", None),
    ("free", r"\d", None),
    ("mem", r"\d", None),
    ("ps", r"idle|ui|shell|timer", None),
    ("date", r"20\d\d|19\d\d", None),
    ("pwd", r"/", None),
    ("ls /sd", r"kernel8\.img", "cz_opendir"),
    ("df", r"\d", "cz_statfs"),
    ("dmesg", r"boot complete", None),
    ("cat /sd/system/version.txt", r"CardputerOS", "cz_open"),
    ("battery", r"\d+\s*%", None),
    ("cpu", r"\d", None),
]


def shell_session(ctx, name, sd=None, **kw):
    """Boot, wait until the serial shell answers. Returns the running Guest (caller stops it)."""
    ctx.require_symbols("cz_shell_run", what="shell")
    g = ctx.guest(name, sd=sd, **kw)
    g.start()
    try:
        g.boot(15)
        g.wait_quiet(0.8, 6)
        m0 = g.mark()
        g.serial("\n")
        g.wait(r"\S", 3, start=m0)
        g.wait_quiet(0.4, 3)
        prompt = g.since(m0).strip()
        if not prompt:
            raise Fail("serial console shell does not answer (no prompt after Enter)")
        ctx.cache["prompt"] = prompt.splitlines()[-1] if prompt else ""
        return g
    except BaseException:
        g.stop()
        raise


@test("serial", "shell")
def shell_serial(ctx):
    """Serial shell answers; `help` lists commands; safe commands run without error."""
    g = shell_session(ctx, "shell-serial", sd=ctx.sd_image("shell"))
    transcript = []
    bad, ran = [], []
    try:
        out = g.cmd("help", timeout=8)
        transcript.append(out)
        listed = [c for c in ctx.info.shell_cmds if re.search(r"\b" + re.escape(c) + r"\b", out)]
        check(len(listed) >= min(3, len(ctx.info.shell_cmds)),
              f"`help` output does not list the commands: {out[-300:]!r}")
        for line, rx, needs in SAFE[1:]:
            if line.split()[0] not in ctx.info.shell_cmds or (needs and needs not in ctx.info.defined):
                continue
            out = g.cmd(line, timeout=8)
            transcript.append(out)
            ran.append(line)
            body = out[len(line):]
            if ERR_RX.search(body) or (rx and not re.search(rx, body)):
                bad.append(f"`{line}` -> {body.strip()[:120]!r}")
        out = g.cmd("nosuchcommand42", timeout=5)
        transcript.append(out)
        if not ERR_RX.search(out) and "nosuchcommand42" not in out[len("nosuchcommand42"):]:
            bad.append("unknown command gives no error message")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
        with open(ctx.artifact("shell-transcript.txt"), "w") as f:
            f.write("\n".join(transcript))
    if bad:
        raise Fail("; ".join(bad))
    return f"{len(ctx.info.shell_cmds)} commands registered; ran OK: {', '.join(['help'] + ran)}"


@test("lineedit", "shell")
def shell_lineedit(ctx):
    """Line editor: backspace editing and Ctrl-C do not break the shell."""
    cmd = "version" if ctx.info.has_cmd("version") else ("help" if ctx.info.has_cmd("help") else None)
    if not cmd:
        raise Skip("no version/help command")
    g = shell_session(ctx, "shell-lineedit")
    try:
        g.serial("xx\x7f\x7f")         # typed then erased with DEL
        out = g.cmd(cmd, timeout=6)
        check(not re.search(r"unknown command|not found", out, re.I), f"backspace editing failed: {out[-200:]!r}")
        g.serial("garbage\x03")         # Ctrl-C discards the line
        out = g.cmd(cmd, timeout=6)
        check(not re.search(r"garbage" + cmd, out), f"Ctrl-C did not discard the line: {out[-200:]!r}")
    finally:
        g.stop()
    return "backspace + Ctrl-C OK"
