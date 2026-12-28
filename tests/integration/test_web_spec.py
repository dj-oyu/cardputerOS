"""The specs of the Web app (tests/host/web/specs) in QEMU: one test per area.  tests/host/web/spec.py runs the same
pages in a desktop browser."""
import os
import re
import sys
import time

from czlib import test, check
from test_ipv6 import _env
from test_net import _net_session, _wait_ip

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host", "web"))
import spec  # noqa: E402

KEYS = {"Enter": "ENTER", "Tab": "TAB", "Escape": "ESC", "Backspace": "BACKSPACE", "Delete": "DELETE", "ArrowLeft": "LEFT", "ArrowRight": "RIGHT",
        "ArrowUp": "UP", "ArrowDown": "DOWN", "Home": "HOME", "End": "END", "Space": "SPACE", "PageUp": "PAGEUP", "PageDown": "PAGEDOWN"}


def _bar():
    with open(os.path.join(os.path.dirname(__file__), "..", "..", "include", "cz", "ui.h")) as f:
        return int(re.search(r"define CZ_UI_STATUSBAR_H\s+(\d+)", f.read()).group(1))


def _user(g, what, bar):
    verb, _, rest = what.partition(" ")
    if verb == "click":
        x, y = map(int, rest.split())
        g.mouse(f"at {x} {y + bar}")
        g.mouse("click")
    elif verb == "type":
        g.type(rest)
    elif verb == "key":
        name = rest.split("+")[-1]
        # HOME without Fn leaves for the home screen; Fn+K, which is Home for the app, comes with it
        g.key(KEYS.get(name, name.lower()), "shift" if rest.startswith("Shift+") else "fn" if name == "Home" else "")
    else:
        raise AssertionError(f"act {what}")


def _run(g, url, bar, shot, limit=40):
    """The Tally of one spec, and why it ended early (or "")."""
    t, at, end = spec.Tally(), g.mark(), time.time() + limit
    g.mouse("at 1 1")                    # the display would go off after a minute without anybody, and with it the timers
    g.serial(f"web {url}\n")
    while time.time() < end:
        new = g.since(at)
        cut = new.rfind("\n") + 1
        at += cut
        for m in re.finditer(r"web: script: KIT ([^\r\n]*)|web: (not loaded: [^\r\n]*|trap [^\r\n]*|scripts end: stopped[^\r\n]*)", new[:cut]):
            if m.group(2):
                return t, m.group(2)
            what = t.line(m.group(1))
            if what:
                _user(g, what, bar)
        if t.done:
            time.sleep(0.4)
            g.shot(shot)
            return t, ""
        if g.faulted():
            return t, f"fault: {g.faulted()}"
        time.sleep(0.03)
    return t, "did not end"


def _area(area):
    def run(ctx):
        ctx.require_symbols("czweb_session", what="the Web app (build.py --web)")
        srv = spec.Server()
        failed, good, known = [], 0, 0
        with _env(CZEMU_DNS="cross.test=10.0.2.2"):         # a second site for the specs
            g = _net_session(ctx, f"web-spec-{area}", extra={"mouse": "tablet"})
        try:
            check(_wait_ip(ctx, g), "no DHCP lease")
            for name, flags in spec.pages([area]):
                if "only-browser" in flags:
                    continue
                t, why = _run(g, f"http://10.0.2.2:{srv.port}/{name}.html", _bar(), ctx.artifact(f"web-spec-{name.replace('/', '-')}.png"))
                fine = t.done and not t.bad and t.good and not why
                good += t.good
                if "known" in flags:
                    known += 1
                    if fine:
                        failed.append(f"{name}: works now, remove its \"known\"")
                elif not fine:
                    failed.append(f"{name}: {t.good} good, {t.bad} bad, {why} " + "; ".join(t.lines[:8]))
                if g.faulted():
                    break
        finally:
            g.stop()
            srv.close()
        check(not failed, " | ".join(failed))
        return f"{good} checks" + (f", {known} pages of what is not there yet" if known else "")
    run.__doc__ = f"The pages of tests/host/web/specs/{area}: what they check holds in the Web app as in a desktop browser."
    return run


for _a in sorted({n.split("/")[0] for n, _ in spec.pages()}):
    test(f"spec_{_a}", "web")(_area(_a))
