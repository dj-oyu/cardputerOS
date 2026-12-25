"""Message ports (kernel/core/port.c): a resident service and clients in other processes."""
import re
import time

from czlib import test, check
from test_shell import shell_session


@test("service", "port")
def port_service(ctx):
    """A job serves a port: calls are answered, a watcher in another job follows its state, kill closes it for both."""
    ctx.require_symbols("cz_port_create", what="message ports")
    g = shell_session(ctx, "port-service")
    try:
        out = g.cmd("port call demo hi; echo R:$?", expect=r"R:\d+")
        check("no such port" in out and "R:1" in out, f"call without a service: {out!r}")
        g.cmd("port demo &", expect=r"\[1\] \d+")
        g.cmd("port watch demo &", expect=r"\[2\] \d+")
        out = g.cmd("port call demo hello; echo R:$?", expect=r"R:\d+")
        check("HELLO" in out and "R:0" in out, f"call: {out!r}")
        out = g.cmd("port send demo quiet; port call demo again; echo R:$?", expect=r"R:\d+")
        check("AGAIN" in out, f"send, call: {out!r}")
        time.sleep(0.2)
        out = g.cmd("logs %2")
        check("1 hello" in out and "3 again" in out, f"watcher: {out!r}")
        out = g.cmd("port demo; echo R:$?", expect=r"R:\d+")
        check("in use" in out, f"second service with the name: {out!r}")
        out = g.cmd("port")
        check(re.search(r"(?m)^demo\s+[1-9]\d*\s+0/8\s+0\s+\d+\s+3\s*$", out), f"list: {out!r}")
        out = g.cmd("jobs -l")
        watcher = re.search(r"(?m)^\[2\]\S? *(\d+) Running", out)
        check(watcher, f"no watcher: {out!r}")
        m0 = g.mark()
        g.serial("kill %1\n")
        check(g.wait(r"\[2\]\S? +Exit 1 +port watch", 5, start=m0),
              f"the watcher did not end with the service: {g.log[m0:]!r}")
        g.wait_quiet(0.3, 5)
        out = g.cmd(f"logs {watcher.group(1)}; port call demo hi; echo R:$?", expect=r"R:\d+")
        check("has ended" in out and "no such port" in out, f"after kill: {out!r}")
        out = g.cmd("port bench", timeout=20, expect=r"4096 bytes there and back: [\d.]+ us")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return ", ".join(re.findall(r"\d+ bytes there and back: [\d.]+ us", out))
