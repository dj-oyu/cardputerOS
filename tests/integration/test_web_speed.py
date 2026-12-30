"""How much work the Web app makes of a page's scripts (setting web.profile, lib/web/prof.c).
WEB_BENCH=N in the environment runs the benchmark page N times, for comparing two builds on the same machine;
WEB_BENCH_URL=ADDRESS watches that page for WEB_BENCH_SECONDS instead.  WEB_BENCH_ICOUNT=1 lets the guest's
clock count instructions (2 ns each), so that times are the same however busy the PC is.  WEB_BENCH_PC=1 looks where the CPU is every few
milliseconds and prints the functions seen most."""
import bisect
import collections
import os
import re
import subprocess
import threading
import time

from czlib import test, check
from test_ipv6 import _env
from test_net import _net_session, _wait_ip
from test_web_spec import _bar, _run, spec


class _Samples:
    """The program counter of core 0, over QMP."""
    def __init__(self, ctx, g):
        self.ctx, self.g, self.pcs, self.on = ctx, g, [], True
        ask, lock = g.emu.qmp_cmd, threading.Lock()          # the mouse uses it too

        def one(*a):
            with lock:
                return ask(*a)
        g.emu.qmp_cmd = one
        self.t = threading.Thread(target=self.run, daemon=True)
        self.t.start()

    def run(self):
        while self.on:
            r = self.g.emu.qmp_cmd("human-monitor-command", {"command-line": "info registers"})
            m = re.search(r"PC=([0-9a-f]+)", str(r))
            if m:
                self.pcs.append(int(m.group(1), 16))
            time.sleep(0.002)

    def end(self):
        self.on = False
        self.t.join()
        out = subprocess.run([os.environ.get("CROSS", "aarch64-elf-") + "nm", "-nC", self.ctx.info.elf], stdout=subprocess.PIPE, text=True).stdout
        syms = [(int(l[:16], 16), l[19:]) for l in out.splitlines() if l[17:18] in "tTwW"]
        where, end = [a for a, _ in syms], next(int(l[:16], 16) for l in out.splitlines() if l.endswith(" __text_end") or l.endswith(" _etext") or l.endswith(" __etext"))
        seen = collections.Counter("compiled code" if pc >= end else syms[max(0, bisect.bisect(where, pc) - 1)][1] for pc in self.pcs)
        return "\n".join(f"{100 * n / len(self.pcs):5.1f} %  {name}" for name, n in seen.most_common(45))


# The most operations of web_js_host() that a part of the benchmark may need (what each did before the page's scripts
# remembered anything is in docs/modules/web.md): a count is the same on every machine.
LIMITS = {"build": 3100, "walk": 1600, "layout": 260, "styles": 260, "events": 600, "query": 2900, "links": 800, "storage": 6100}


def _counts(log):
    return {m.group(1): int(m.group(2)) for m in re.finditer(r"web: speed (\w+): \d+ ms, (\d+) calls", log)}


def _times(log):
    m = re.search(r"script: TIMES ([^\r\n]*)", log)
    words = m.group(1).split() if m else []
    return dict(zip(words[::2], map(float, words[1::2])))


@test("speed", "web")
def web_speed(ctx):
    """The benchmark page (tests/host/web/specs/speed/bench.html): what each part takes."""
    ctx.require_symbols("czweb_session", what="the Web app (build.py --web)")
    address, runs, all_times = os.environ.get("WEB_BENCH_URL"), int(os.environ.get("WEB_BENCH", "1")), []
    srv = spec.Server()
    with _env(CZEMU_DNS="cross.test=10.0.2.2"):
        more = {"qemu_arg": ["-icount", "shift=1"]} if os.environ.get("WEB_BENCH_ICOUNT") else {}
        g = _net_session(ctx, "web-speed", extra={"mouse": "tablet", **more},
                         sd=ctx.sd_image("web-speed", no_music=True, settings=["web.profile=" + os.environ.get("WEB_PROFILE", "1")]))
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        pcs = _Samples(ctx, g) if os.environ.get("WEB_BENCH_PC") else None
        for _ in range(runs):
            at = g.mark()
            if address:
                g.serial(f"web {address}\n")
                time.sleep(float(os.environ.get("WEB_BENCH_SECONDS", "25")))
                g.shot(ctx.artifact("web-speed-site.png"))
                g.serial("web web:start\n")
                time.sleep(2)
                print(re.sub(r"https?://\S+", "ADDRESS", g.since(at)))
                continue
            t, why = _run(g, f"http://10.0.2.2:{srv.port}/speed/{os.environ.get('WEB_BENCH_PAGE') or 'bench'}.html", _bar(), ctx.artifact("web-speed-bench.png"), 60)
            check(t.done and not t.bad and not why, f"{why} {t.lines}")
            counts = _counts(g.since(at)) if os.environ.get("WEB_PROFILE", "1") == "1" and not os.environ.get("WEB_BENCH_PAGE") else {}
            many = [f"{k}: {counts.get(k)} operations, not {n} at most" for k, n in LIMITS.items() if counts and not 0 < counts.get(k, 0) <= n]
            check(not many, "; ".join(many))
            check(counts or "WEB_BENCH" in os.environ, "the log has no counts")
            all_times.append(_times(g.since(at)))
            if runs == 1:
                print("\n".join(re.findall(r"web: ((?:speed|script: M ) ?[^\r\n]*)", g.since(at))))
        if pcs:
            print(pcs.end())
    finally:
        g.stop()
        srv.close()
    names = all_times[0] if all_times else {}
    return " ".join(f"{k} {sorted(t[k] for t in all_times)[len(all_times) // 2]:.0f}" for k in names) + " ms"
